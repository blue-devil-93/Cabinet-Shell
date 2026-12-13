/*
 * lint - a duplicate and clutter finder in the spirit of FSlint.
 *
 * FSlint scans a folder for things that should not be there.  This is the
 * part of it that makes sense on Windows and in this shell: duplicate files
 * (same size, then the same SHA-256), empty folders, zero-byte files and
 * temporary junk (.tmp, .bak, ~$..., thumbs.db ...).  The results appear in
 * the same details list Cabinet uses, sorted by problem, and a selection can
 * be sent to the Recycle Bin.
 *
 * The scan runs on a worker thread so the folder chooser and the Stop button
 * stay usable while a big drive is walked; rows are appended on the main
 * thread in small batches.
 */
#include "winutil.h"
#include "icons.h"
#include "gtkui.h"
#include "pngdll.h"

#include <gtk/gtk.h>
#include <gdk/gdkwin32.h>
#include <glib/gstdio.h>
#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>
#include <map>
#include <functional>
#include <algorithm>
#include <cstdio>
#include <cstring>

enum {
    COL_PIXBUF,
    COL_NAME,
    COL_FOLDER,
    COL_SIZE_STR,
    COL_SIZE,
    COL_PROBLEM,
    COL_PATH,
    COL_IS_DIR,
    NUM_COLS
};

struct Row
{
    std::string path;
    std::string folder;
    guint64 size;
    std::string problem;
    gboolean is_dir;
};

static GtkWidget *window = NULL;
static GtkWidget *tree_view = NULL;
static GtkListStore *store = NULL;
static GtkWidget *status_label = NULL;
static GtkWidget *status_summary = NULL;

static GtkWidget *check_duplicates = NULL;
static GtkWidget *check_empty = NULL;
static GtkWidget *check_zero = NULL;
static GtkWidget *check_temp = NULL;

static gchar *scan_root = NULL;

/* --- state shared with the worker thread -------------------------------- */
static GMutex state_mutex;
static std::vector<Row> pending_rows;
static gboolean scan_running = FALSE;
static gboolean scan_done = FALSE;
static gint cancel_flag = 0;
static guint64 scanned_files = 0;
static guint64 scanned_folders = 0;
static guint64 reclaimable = 0;
static guint64 duplicate_groups = 0;

/* Snapshot of the "Look for" boxes, taken on the main thread before the
 * worker starts: GTK must not be touched from another thread. */
static gboolean filter_duplicates = TRUE;
static gboolean filter_empty = TRUE;
static gboolean filter_zero = TRUE;
static gboolean filter_temp = TRUE;

static guint drain_timer = 0;
static guint64 shown_rows = 0;

static GdkPixbuf *icon_file = NULL;
static GdkPixbuf *icon_folder = NULL;

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static void
set_status (const char *text)
{
    gtk_label_set_text (GTK_LABEL (status_label), text);
}

static void
set_summary (const char *text)
{
    gtk_label_set_text (GTK_LABEL (status_summary), text);
}

static void
show_error (const char *title, const char *format, ...)
{
    va_list args;
    va_start (args, format);
    gchar *text = g_strdup_vprintf (format, args);
    va_end (args);

    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
                                                GTK_DIALOG_MODAL,
                                                GTK_MESSAGE_ERROR,
                                                GTK_BUTTONS_OK,
                                                "%s", text);
    gtk_window_set_title (GTK_WINDOW (dialog), title);
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
    g_free (text);
}

static gboolean
is_temp_name (const char *path)
{
    static const char *suffixes[] = {
        ".tmp", ".temp", ".bak", ".old", ".dmp", ".chk", ".gid",
        ".wbk", ".xlk", ".$$$", NULL
    };

    gchar *base = g_path_get_basename (path);
    gchar *lower = g_ascii_strdown (base, -1);
    gboolean junk = FALSE;

    for (int i = 0; suffixes[i]; i++)
        if (g_str_has_suffix (lower, suffixes[i]))
            junk = TRUE;

    if (g_str_has_prefix (lower, "~$") || g_str_has_prefix (lower, "~wrd"))
        junk = TRUE;
    if (g_strcmp0 (lower, "thumbs.db") == 0 || g_strcmp0 (lower, "core") == 0)
        junk = TRUE;

    g_free (lower);
    g_free (base);
    return junk;
}

static gboolean
hash_file (const char *path, std::string &digest)
{
    FILE *file = g_fopen (path, "rb");
    if (!file)
        return FALSE;

    GChecksum *checksum = g_checksum_new (G_CHECKSUM_SHA256);
    guchar buffer[65536];
    size_t got;

    while ((got = fread (buffer, 1, sizeof buffer, file)) > 0)
    {
        if (g_atomic_int_get (&cancel_flag))
        {
            fclose (file);
            g_checksum_free (checksum);
            return FALSE;
        }
        g_checksum_update (checksum, buffer, (gssize) got);
    }

    fclose (file);
    digest = g_checksum_get_string (checksum);
    g_checksum_free (checksum);
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* scanner (worker thread)                                             */
/* ------------------------------------------------------------------ */

struct Found
{
    std::string path;
    guint64 size;
    gboolean is_dir;
};

static void
queue_row (const Row &row)
{
    g_mutex_lock (&state_mutex);
    pending_rows.push_back (row);
    g_mutex_unlock (&state_mutex);
}

/* Walk one folder with the wide API: it gives the real attributes (reparse
 * points, junctions) and does not choke on names outside the ANSI codepage. */
static void
walk_folder (const std::wstring &wide_dir, const std::string &utf8_dir,
             std::vector<Found> &files, std::vector<Found> &dirs)
{
    WIN32_FIND_DATAW data;
    std::wstring pattern = wide_dir + L"\\*";
    HANDLE handle = FindFirstFileW (pattern.c_str (), &data);

    if (handle == INVALID_HANDLE_VALUE)
        return;

    gboolean any = FALSE;

    do
    {
        if (g_atomic_int_get (&cancel_flag))
            break;

        if (wcscmp (data.cFileName, L".") == 0 || wcscmp (data.cFileName, L"..") == 0)
            continue;

        any = TRUE;

        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            continue;

        gchar *name = win_wide_to_utf8 (data.cFileName);
        if (!name)
            continue;

        gchar *child_utf8 = g_build_filename (utf8_dir.c_str (), name, NULL);
        std::wstring child_wide = wide_dir + L"\\" + data.cFileName;

        if (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)
        {
            Found dir;
            dir.path = child_utf8;
            dir.size = 0;
            dir.is_dir = TRUE;
            dirs.push_back (dir);

            g_mutex_lock (&state_mutex);
            scanned_folders++;
            g_mutex_unlock (&state_mutex);

            walk_folder (child_wide, child_utf8, files, dirs);
        }
        else
        {
            Found file;
            file.path = child_utf8;
            file.size = ((guint64) data.nFileSizeHigh << 32) | data.nFileSizeLow;
            file.is_dir = FALSE;
            files.push_back (file);

            g_mutex_lock (&state_mutex);
            scanned_files++;
            g_mutex_unlock (&state_mutex);
        }

        g_free (child_utf8);
        g_free (name);
    }
    while (FindNextFileW (handle, &data));

    FindClose (handle);

    /* An empty folder is one with nothing in it at all. */
    if (!any && filter_empty && !g_atomic_int_get (&cancel_flag))
    {
        Row row;
        row.path = utf8_dir;
        gchar *parent = g_path_get_dirname (utf8_dir.c_str ());
        row.folder = parent;
        g_free (parent);
        row.size = 0;
        row.problem = "Empty folder";
        row.is_dir = TRUE;
        queue_row (row);
    }
}

/* Everything after the walk: zero-byte files, temporary junk, then the
 * duplicate groups.  Returns early when the user pressed Stop. */
static void
analyse_files (std::vector<Found> &files)
{
    for (const Found &file : files)
    {
        if (g_atomic_int_get (&cancel_flag))
            return;

        Row row;
        row.path = file.path;
        gchar *parent = g_path_get_dirname (file.path.c_str ());
        row.folder = parent;
        g_free (parent);
        row.size = file.size;
        row.is_dir = FALSE;

        if (file.size == 0 && filter_zero)
        {
            row.problem = "Zero-byte file";
            queue_row (row);
            continue;
        }

        if (filter_temp && is_temp_name (file.path.c_str ()))
        {
            row.problem = "Temporary file";
            queue_row (row);
            g_mutex_lock (&state_mutex);
            reclaimable += file.size;
            g_mutex_unlock (&state_mutex);
        }
    }

    if (!filter_duplicates || g_atomic_int_get (&cancel_flag))
        return;

    /* Same size first: only those groups are worth checksumming. */
    std::map<guint64, std::vector<const Found *>, std::greater<guint64> > by_size;
    for (const Found &file : files)
        if (file.size > 0)
            by_size[file.size].push_back (&file);

    for (const auto &size_group : by_size)
    {
        if (size_group.second.size () < 2)
            continue;

        std::map<std::string, std::vector<const Found *> > by_digest;

        for (const Found *file : size_group.second)
        {
            if (g_atomic_int_get (&cancel_flag))
                return;

            std::string digest;
            if (!hash_file (file->path.c_str (), digest))
                continue;
            by_digest[digest].push_back (file);
        }

        for (const auto &digest_group : by_digest)
        {
            if (digest_group.second.size () < 2)
                continue;

            guint64 count = digest_group.second.size ();
            guint64 size = size_group.first;

            g_mutex_lock (&state_mutex);
            duplicate_groups++;
            reclaimable += size * (count - 1);
            g_mutex_unlock (&state_mutex);

            for (guint64 i = 0; i < count; i++)
            {
                const Found *file = digest_group.second[i];
                Row row;
                row.path = file->path;
                gchar *parent = g_path_get_dirname (file->path.c_str ());
                row.folder = parent;
                g_free (parent);
                row.size = size;
                row.is_dir = FALSE;
                row.problem = "Duplicate " + std::to_string (i + 1) +
                              " of " + std::to_string (count);
                queue_row (row);
            }
        }
    }
}

static gpointer
scan_thread (gpointer data)
{
    (void) data;

    std::vector<Found> files;
    std::vector<Found> dirs;

    wchar_t *wide_root = win_utf8_to_wide (scan_root);
    if (wide_root)
    {
        walk_folder (wide_root, scan_root, files, dirs);
        g_free (wide_root);
    }

    std::sort (dirs.begin (), dirs.end (),
               [] (const Found &a, const Found &b) { return a.path < b.path; });
    std::sort (files.begin (), files.end (),
               [] (const Found &a, const Found &b) { return a.path < b.path; });

    analyse_files (files);

    g_mutex_lock (&state_mutex);
    scan_done = TRUE;
    g_mutex_unlock (&state_mutex);

    return NULL;
}

/* ------------------------------------------------------------------ */
/* main-thread drain                                                   */
/* ------------------------------------------------------------------ */

static gboolean
drain_results (gpointer data)
{
    (void) data;

    std::vector<Row> batch;
    gboolean done;
    guint64 files, folders, freeable, groups;

    g_mutex_lock (&state_mutex);
    batch.swap (pending_rows);
    done = scan_done;
    files = scanned_files;
    folders = scanned_folders;
    freeable = reclaimable;
    groups = duplicate_groups;
    g_mutex_unlock (&state_mutex);

    for (const Row &row : batch)
    {
        GtkTreeIter iter;
        gchar *size_text = row.size ? win_format_size (row.size) : g_strdup ("");
        gchar *base = g_path_get_basename (row.path.c_str ());
        GdkPixbuf *icon = row.is_dir ? icon_folder : icon_file;

        if (row.is_dir)
        {
            GdkPixbuf *shell_icon = shell_icon_cached (row.path.c_str (), TRUE, 16);
            if (shell_icon)
                icon = shell_icon;
        }
        else
        {
            GdkPixbuf *shell_icon = shell_icon_cached (row.path.c_str (), FALSE, 16);
            if (shell_icon)
                icon = shell_icon;
        }

        gtk_list_store_append (store, &iter);
        gtk_list_store_set (store, &iter,
                            COL_PIXBUF, icon,
                            COL_NAME, base,
                            COL_FOLDER, row.folder.c_str (),
                            COL_SIZE_STR, size_text,
                            COL_SIZE, row.size,
                            COL_PROBLEM, row.problem.c_str (),
                            COL_PATH, row.path.c_str (),
                            COL_IS_DIR, row.is_dir,
                            -1);

        if (icon != icon_file && icon != icon_folder)
            g_object_unref (icon);

        g_free (size_text);
        g_free (base);
        shown_rows++;
    }

    gchar *status = g_strdup_printf ("Scanning... %" G_GUINT64_FORMAT " files in %"
                                     G_GUINT64_FORMAT " folders",
                                     files, folders);
    set_status (status);
    g_free (status);

    gchar *freeable_text = win_format_size (freeable);
    gchar *summary = g_strdup_printf ("%" G_GUINT64_FORMAT " rows, %"
                                      G_GUINT64_FORMAT " groups, %s reclaimable",
                                      shown_rows, groups, freeable_text);
    set_summary (summary);
    g_free (summary);
    g_free (freeable_text);

    if (done)
    {
        drain_timer = 0;
        g_mutex_lock (&state_mutex);
        scan_running = FALSE;
        scan_done = FALSE;
        g_mutex_unlock (&state_mutex);

        gchar *final = g_strdup_printf (
            "Done: %" G_GUINT64_FORMAT " files in %" G_GUINT64_FORMAT
            " folders, %" G_GUINT64_FORMAT " rows shown",
            files, folders, shown_rows);
        set_status (final);
        g_free (final);

        return G_SOURCE_REMOVE;
    }

    return G_SOURCE_CONTINUE;
}

/* ------------------------------------------------------------------ */
/* actions                                                             */
/* ------------------------------------------------------------------ */

static void
start_scan (const char *path)
{
    if (scan_running)
        return;

    g_free (scan_root);
    scan_root = g_strdup (path);

    gtk_list_store_clear (store);
    shown_rows = 0;

    filter_duplicates = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (check_duplicates));
    filter_empty = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (check_empty));
    filter_zero = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (check_zero));
    filter_temp = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (check_temp));

    g_mutex_lock (&state_mutex);
    pending_rows.clear ();
    scanned_files = 0;
    scanned_folders = 0;
    reclaimable = 0;
    duplicate_groups = 0;
    scan_running = TRUE;
    scan_done = FALSE;
    g_mutex_unlock (&state_mutex);

    g_atomic_int_set (&cancel_flag, 0);

    gchar *title = g_strdup_printf ("Lint - %s", path);
    gtk_window_set_title (GTK_WINDOW (window), title);
    g_free (title);

    set_status ("Scanning...");
    set_summary (" ");

    g_thread_unref (g_thread_new ("lint-scan", scan_thread, NULL));

    if (!drain_timer)
        drain_timer = g_timeout_add (120, drain_results, NULL);
}

static void
on_scan_clicked (GtkToolButton *button, gpointer data)
{
    (void) button;
    (void) data;

    /* The native Windows folder dialog, the same one the Image Viewer uses. */
    gchar *folder = win_file_dialog_select_folder ("Scan Folder", scan_root);

    if (folder)
    {
        start_scan (folder);
        g_free (folder);
    }
}

static void
on_rescan_clicked (GtkToolButton *button, gpointer data)
{
    (void) button;
    (void) data;

    if (scan_root)
        start_scan (scan_root);
}

static void
on_stop_clicked (GtkToolButton *button, gpointer data)
{
    (void) button;
    (void) data;

    if (!scan_running)
        return;

    g_atomic_int_set (&cancel_flag, 1);
    set_status ("Stopping...");
}

static void
on_delete_clicked (GtkToolButton *button, gpointer data)
{
    (void) button;
    (void) data;

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    GtkTreeModel *model = GTK_TREE_MODEL (store);
    GList *rows = gtk_tree_selection_get_selected_rows (selection, &model);

    if (!rows)
    {
        GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
                                                    GTK_DIALOG_MODAL,
                                                    GTK_MESSAGE_INFO,
                                                    GTK_BUTTONS_OK,
                                                    "Select the rows to remove first.");
        gtk_dialog_run (GTK_DIALOG (dialog));
        gtk_widget_destroy (dialog);
        return;
    }

    guint count = g_list_length (rows);
    GtkWidget *ask = gtk_message_dialog_new (
        GTK_WINDOW (window), GTK_DIALOG_MODAL, GTK_MESSAGE_QUESTION,
        GTK_BUTTONS_YES_NO,
        "Move %u item%s to the Recycle Bin?", count, count == 1 ? "" : "s");
    gtk_window_set_title (GTK_WINDOW (ask), "Confirm");
    gint answer = gtk_dialog_run (GTK_DIALOG (ask));
    gtk_widget_destroy (ask);

    if (answer != GTK_RESPONSE_YES)
    {
        g_list_free_full (rows, (GDestroyNotify) gtk_tree_path_free);
        return;
    }

    /* One SHFileOperationW for the whole selection: it shows one progress
     * window and one "cannot delete" box, like Explorer. */
    std::wstring list;
    std::vector<GtkTreeRowReference *> refs;

    for (GList *l = rows; l; l = l->next)
    {
        GtkTreePath *path = (GtkTreePath *) l->data;
        GtkTreeIter iter;
        gchar *file_path = NULL;

        refs.push_back (gtk_tree_row_reference_new (model, path));

        if (gtk_tree_model_get_iter (model, &iter, path))
            gtk_tree_model_get (model, &iter, COL_PATH, &file_path, -1);

        if (file_path)
        {
            wchar_t *wide = win_utf8_to_wide (file_path);
            if (wide)
            {
                list.append (wide);
                list.push_back (L'\0');
                g_free (wide);
            }
            g_free (file_path);
        }
    }
    list.push_back (L'\0');

    g_list_free_full (rows, (GDestroyNotify) gtk_tree_path_free);

    if (list.size () <= 1)
    {
        for (GtkTreeRowReference *ref : refs)
            gtk_tree_row_reference_free (ref);
        return;
    }

    SHFILEOPSTRUCTW op;
    memset (&op, 0, sizeof op);
    op.hwnd = (HWND) GDK_WINDOW_HWND (gtk_widget_get_window (window));
    op.wFunc = FO_DELETE;
    op.pFrom = list.c_str ();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION;

    int result = SHFileOperationW (&op);

    if (result != 0 || op.fAnyOperationsAborted)
        show_error ("Delete", "Some of the selected items could not be removed.");

    /* Drop the rows that are gone; keep the ones the shell refused. */
    for (GtkTreeRowReference *ref : refs)
    {
        if (!gtk_tree_row_reference_valid (ref))
            continue;

        GtkTreePath *path = gtk_tree_row_reference_get_path (ref);
        GtkTreeIter iter;
        if (gtk_tree_model_get_iter (model, &iter, path))
        {
            gchar *file_path = NULL;
            gtk_tree_model_get (model, &iter, COL_PATH, &file_path, -1);
            if (file_path && !g_file_test (file_path, G_FILE_TEST_EXISTS))
                gtk_list_store_remove (store, &iter);
            g_free (file_path);
        }
        gtk_tree_path_free (path);
    }

    for (GtkTreeRowReference *ref : refs)
        gtk_tree_row_reference_free (ref);

    set_status ("Selection removed.");
}

static void
on_select_all (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;
    gtk_tree_selection_select_all (
        gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view)));
}

static void
on_select_none (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;
    gtk_tree_selection_unselect_all (
        gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view)));
}

static void
on_row_activated (GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *column,
                  gpointer data)
{
    (void) view;
    (void) column;
    (void) data;

    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter (GTK_TREE_MODEL (store), &iter, path))
        return;

    gchar *file_path = NULL;
    gboolean is_dir = FALSE;
    gtk_tree_model_get (GTK_TREE_MODEL (store), &iter,
                        COL_PATH, &file_path, COL_IS_DIR, &is_dir, -1);

    if (!file_path)
        return;

    if (is_dir)
        win_open_path (file_path);
    else
    {
        gchar *folder = g_path_get_dirname (file_path);
        win_open_path (folder);
        g_free (folder);
    }

    g_free (file_path);
}

static void
on_about (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;

    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog), "Lint");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "1.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
        "Finds duplicate files, empty folders, zero-byte files and temporary "
        "junk, in the spirit of FSlint.");
    gtk_window_set_transient_for (GTK_WINDOW (dialog), GTK_WINDOW (window));
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
}

static void
on_quit (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;
    g_atomic_int_set (&cancel_flag, 1);
    gtk_main_quit ();
}

static void
on_destroy (GtkWidget *widget, gpointer data)
{
    (void) widget;
    (void) data;
    g_atomic_int_set (&cancel_flag, 1);
    gtk_main_quit ();
}

/* ------------------------------------------------------------------ */
/* window                                                              */
/* ------------------------------------------------------------------ */

static GtkWidget *
build_menubar (void)
{
    GtkWidget *menubar = gtk_menu_bar_new ();

    GtkWidget *file_item = gtk_menu_item_new_with_mnemonic ("_File");
    GtkWidget *file_menu = gtk_menu_new ();

    GtkWidget *scan_item = gtk_menu_item_new_with_mnemonic ("_Scan Folder...");
    g_signal_connect (scan_item, "activate", G_CALLBACK (on_scan_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), scan_item);

    GtkWidget *rescan_item = gtk_menu_item_new_with_mnemonic ("_Rescan");
    g_signal_connect (rescan_item, "activate", G_CALLBACK (on_rescan_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), rescan_item);

    GtkWidget *stop_item = gtk_menu_item_new_with_mnemonic ("S_top");
    g_signal_connect (stop_item, "activate", G_CALLBACK (on_stop_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), stop_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());

    GtkWidget *delete_item = gtk_menu_item_new_with_mnemonic ("_Delete Selected");
    g_signal_connect (delete_item, "activate", G_CALLBACK (on_delete_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), delete_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());

    GtkWidget *quit_item = gtk_menu_item_new_with_mnemonic ("E_xit");
    g_signal_connect (quit_item, "activate", G_CALLBACK (on_quit), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), quit_item);

    gtk_menu_item_set_submenu (GTK_MENU_ITEM (file_item), file_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), file_item);

    GtkWidget *edit_item = gtk_menu_item_new_with_mnemonic ("_Edit");
    GtkWidget *edit_menu = gtk_menu_new ();

    GtkWidget *all_item = gtk_menu_item_new_with_mnemonic ("Select _All");
    g_signal_connect (all_item, "activate", G_CALLBACK (on_select_all), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (edit_menu), all_item);

    GtkWidget *none_item = gtk_menu_item_new_with_mnemonic ("Select _None");
    g_signal_connect (none_item, "activate", G_CALLBACK (on_select_none), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (edit_menu), none_item);

    gtk_menu_item_set_submenu (GTK_MENU_ITEM (edit_item), edit_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), edit_item);

    GtkWidget *help_item = gtk_menu_item_new_with_mnemonic ("_Help");
    GtkWidget *help_menu = gtk_menu_new ();
    GtkWidget *about_item = gtk_menu_item_new_with_mnemonic ("_About Lint");
    g_signal_connect (about_item, "activate", G_CALLBACK (on_about), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (help_menu), about_item);
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (help_item), help_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), help_item);

    return menubar;
}

static GtkWidget *
build_toolbar (void)
{
    GtkWidget *toolbar = gtk_toolbar_new ();
    gtk_toolbar_set_style (GTK_TOOLBAR (toolbar), GTK_TOOLBAR_BOTH);
    gtk_style_context_add_class (gtk_widget_get_style_context (toolbar), "inline-toolbar");

    GtkToolItem *scan_item = gtk_tool_button_new (NULL, "Scan Folder...");
    g_signal_connect (scan_item, "clicked", G_CALLBACK (on_scan_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), scan_item, -1);

    GtkToolItem *rescan_item = gtk_tool_button_new (NULL, "Rescan");
    g_signal_connect (rescan_item, "clicked", G_CALLBACK (on_rescan_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), rescan_item, -1);

    GtkToolItem *stop_item = gtk_tool_button_new (NULL, "Stop");
    g_signal_connect (stop_item, "clicked", G_CALLBACK (on_stop_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), stop_item, -1);

    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), gtk_separator_tool_item_new (), -1);

    GtkToolItem *delete_item = gtk_tool_button_new (NULL, "Delete");
    g_signal_connect (delete_item, "clicked", G_CALLBACK (on_delete_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), delete_item, -1);

    return toolbar;
}

static GtkWidget *
build_filters (void)
{
    GtkWidget *frame = gtk_frame_new ("Look for");
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
    gtk_container_set_border_width (GTK_CONTAINER (box), 4);
    gtk_container_add (GTK_CONTAINER (frame), box);

    check_duplicates = gtk_check_button_new_with_mnemonic ("_Duplicate files");
    check_empty = gtk_check_button_new_with_mnemonic ("_Empty folders");
    check_zero = gtk_check_button_new_with_mnemonic ("Zero-byte _files");
    check_temp = gtk_check_button_new_with_mnemonic ("_Temporary files");

    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (check_duplicates), TRUE);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (check_empty), TRUE);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (check_zero), TRUE);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (check_temp), TRUE);

    gtk_box_pack_start (GTK_BOX (box), check_duplicates, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (box), check_empty, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (box), check_zero, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (box), check_temp, FALSE, FALSE, 0);

    return frame;
}

static GtkWidget *
build_tree_view (void)
{
    GtkWidget *view = gtk_tree_view_new_with_model (GTK_TREE_MODEL (store));

    GtkCellRenderer *pix_renderer = gtk_cell_renderer_pixbuf_new ();
    GtkCellRenderer *text_renderer = gtk_cell_renderer_text_new ();
    GtkCellRenderer *folder_renderer = gtk_cell_renderer_text_new ();
    GtkCellRenderer *size_renderer = gtk_cell_renderer_text_new ();
    GtkCellRenderer *problem_renderer = gtk_cell_renderer_text_new ();

    GtkTreeViewColumn *icon_column = gtk_tree_view_column_new_with_attributes (
        "", pix_renderer, "pixbuf", COL_PIXBUF, NULL);

    GtkTreeViewColumn *name_column = gtk_tree_view_column_new_with_attributes (
        "Name", text_renderer, "text", COL_NAME, NULL);
    gtk_tree_view_column_set_sort_column_id (name_column, COL_NAME);
    gtk_tree_view_column_set_resizable (name_column, TRUE);
    gtk_tree_view_column_set_min_width (name_column, 200);

    GtkTreeViewColumn *folder_column = gtk_tree_view_column_new_with_attributes (
        "Folder", folder_renderer, "text", COL_FOLDER, NULL);
    gtk_tree_view_column_set_sort_column_id (folder_column, COL_FOLDER);
    gtk_tree_view_column_set_resizable (folder_column, TRUE);
    gtk_tree_view_column_set_min_width (folder_column, 220);

    GtkTreeViewColumn *size_column = gtk_tree_view_column_new_with_attributes (
        "Size", size_renderer, "text", COL_SIZE_STR, NULL);
    gtk_tree_view_column_set_alignment (size_column, 1.0f);
    gtk_tree_view_column_set_sort_column_id (size_column, COL_SIZE);
    gtk_tree_view_column_set_resizable (size_column, TRUE);
    gtk_tree_view_column_set_min_width (size_column, 80);

    GtkTreeViewColumn *problem_column = gtk_tree_view_column_new_with_attributes (
        "Problem", problem_renderer, "text", COL_PROBLEM, NULL);
    gtk_tree_view_column_set_sort_column_id (problem_column, COL_PROBLEM);
    gtk_tree_view_column_set_resizable (problem_column, TRUE);
    gtk_tree_view_column_set_min_width (problem_column, 120);

    gtk_tree_view_append_column (GTK_TREE_VIEW (view), icon_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), name_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), folder_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), size_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), problem_column);

    gtk_tree_view_set_headers_clickable (GTK_TREE_VIEW (view), TRUE);
    gtk_tree_view_set_enable_search (GTK_TREE_VIEW (view), TRUE);
    gtk_tree_view_set_search_column (GTK_TREE_VIEW (view), COL_NAME);

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (view));
    gtk_tree_selection_set_mode (selection, GTK_SELECTION_MULTIPLE);
    g_signal_connect (view, "row-activated", G_CALLBACK (on_row_activated), NULL);

    gtk_tree_sortable_set_sort_column_id (GTK_TREE_SORTABLE (store), COL_PROBLEM,
                                          GTK_SORT_ASCENDING);

    return view;
}

int
main (int argc, char **argv)
{
    /* A folder named on the command line is resolved before the working
     * directory moves to the folder lint.exe lives in. */
    gchar *start_folder = (argc > 1 && argv[1] && argv[1][0])
                          ? g_canonicalize_filename (argv[1], NULL) : NULL;
    win_use_executable_dir ();

    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    g_mutex_init (&state_mutex);

    icon_file = pngdll_load_pixbuf (RES_NEWFILE, 16, 16);
    icon_folder = pngdll_load_pixbuf (RES_FOLDER, 16, 16);

    store = gtk_list_store_new (NUM_COLS,
                                GDK_TYPE_PIXBUF,
                                G_TYPE_STRING,
                                G_TYPE_STRING,
                                G_TYPE_STRING,
                                G_TYPE_UINT64,
                                G_TYPE_STRING,
                                G_TYPE_STRING,
                                G_TYPE_BOOLEAN);

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Lint");
    gtk_window_set_default_size (GTK_WINDOW (window), 900, 520);
    if (icon_folder)
        gtk_window_set_icon (GTK_WINDOW (window), icon_folder);

    g_signal_connect (window, "destroy", G_CALLBACK (on_destroy), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add (GTK_CONTAINER (window), vbox);

    gtk_box_pack_start (GTK_BOX (vbox), build_menubar (), FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), build_toolbar (), FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), build_filters (), FALSE, FALSE, 2);

    GtkWidget *scroller = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroller), GTK_SHADOW_ETCHED_IN);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroller),
                                    GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand (scroller, TRUE);

    tree_view = build_tree_view ();
    gtk_container_add (GTK_CONTAINER (scroller), tree_view);
    gtk_box_pack_start (GTK_BOX (vbox), scroller, TRUE, TRUE, 0);

    GtkWidget *statusbar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width (GTK_CONTAINER (statusbar), 4);

    status_label = gtk_label_new ("Pick a folder with Scan Folder...");
    gtk_label_set_xalign (GTK_LABEL (status_label), 0.0f);
    gtk_box_pack_start (GTK_BOX (statusbar), status_label, TRUE, TRUE, 0);

    status_summary = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (status_summary), 1.0f);
    gtk_box_pack_end (GTK_BOX (statusbar), status_summary, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (vbox), statusbar, FALSE, FALSE, 0);

    /* A folder on the command line is scanned straight away, the way
     * archiver.exe takes an archive. */
    if (start_folder)
    {
        start_scan (start_folder);
        g_free (start_folder);
    }

    gtk_widget_show_all (window);
    gtk_main ();

    /* Let the worker see the cancel flag before the process goes away. */
    g_atomic_int_set (&cancel_flag, 1);
    g_usleep (100000);

    return 0;
}
