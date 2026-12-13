/*
 * archiver - the Archive Manager (ZIP, RAR, 7z, tar.gz).
 *
 * A small Engrampa/File Roller for this shell: open an archive, browse its
 * contents in the same details list Cabinet uses, and extract everything, the
 * selection, or a single file that should just be looked at.  The formats are
 * read and unpacked by libarchive (BSD licence), the library behind bsdtar:
 * it speaks ZIP, RAR (4 and 5), 7z and tar.gz, so no external 7z.exe or
 * unrar.exe is needed.  Creating archives is not part of this program.
 *
 * The window deliberately mirrors cabinet.cpp: a menu bar, a toolbar, a
 * scrolled GtkTreeView with the same Name/Size/Type/Modified columns and a
 * status bar at the bottom.
 */
#include "winutil.h"
#include "icons.h"
#include "gtkui.h"
#include "pngdll.h"

#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <windows.h>

#include <archive.h>
#include <archive_entry.h>

#include <string>
#include <vector>
#include <ctime>
#include <cstring>
#include <cstdio>
#include <cstdarg>

/* Model columns, laid out like Cabinet's details view. */
enum {
    COL_PIXBUF,
    COL_NAME,          /* full path inside the archive, as the tree shows it */
    COL_PATH,          /* the entry's own pathname, used for extracting      */
    COL_SIZE_STR,
    COL_SIZE_BYTES,
    COL_TYPE_STR,
    COL_MODIFIED_STR,
    COL_MODIFIED,
    COL_IS_DIR,
    NUM_COLS
};

static GtkWidget *window = NULL;
static GtkWidget *tree_view = NULL;
static GtkListStore *store = NULL;
static GtkWidget *status_count = NULL;
static GtkWidget *status_selected = NULL;

/* The archive that is open, absolute UTF-8 path, or NULL. */
static gchar *archive_path = NULL;
static gchar *archive_name = NULL;   /* base name, for the title bar */

static GdkPixbuf *icon_folder = NULL;
static GdkPixbuf *icon_file = NULL;

/* ------------------------------------------------------------------ */
/* small helpers                                                       */
/* ------------------------------------------------------------------ */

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

/* libarchive hands out names with '/'; the Win32 side wants '\'. */
static void
to_backslashes (gchar *text)
{
    for (gchar *p = text; *p; p++)
        if (*p == '/')
            *p = '\\';
}

/* Reject absolute paths, drive letters and "..": an archive must never be
 * able to write outside the folder the user picked. */
static gboolean
is_safe_entry_name (const char *name)
{
    if (!name || !*name)
        return FALSE;

    if (name[0] == '/' || name[0] == '\\')
        return FALSE;

    if (g_str_has_prefix (name, "../") || g_str_has_prefix (name, "..\\"))
        return FALSE;

    if (strstr (name, "/../") || strstr (name, "\\..\\"))
        return FALSE;

    if (g_str_has_suffix (name, "/..") || g_str_has_suffix (name, "\\.."))
        return FALSE;

    if (name[1] == ':')  /* C:... */
        return FALSE;

    return TRUE;
}

/* Create every parent folder of `path` (the path itself is left to the
 * caller), so an archive entry with deep paths can be written even when the
 * archive carries no folder entries of its own. */
static void
ensure_parent_dirs (const wchar_t *wide_path)
{
    std::wstring path (wide_path);

    for (size_t i = 1; i < path.size (); i++)
    {
        if (path[i] != L'\\' && path[i] != L'/')
            continue;

        wchar_t saved = path[i];
        path[i] = 0;
        CreateDirectoryW (path.c_str (), NULL);
        path[i] = saved;
    }
}

/* Same for a folder entry: create the folder and its parents. */
static void
ensure_directory (const wchar_t *wide_path)
{
    std::wstring path (wide_path);

    while (!path.empty () && (path[path.size () - 1] == L'\\' || path[path.size () - 1] == L'/'))
        path.erase (path.size () - 1);

    for (size_t i = 1; i <= path.size (); i++)
    {
        if (i != path.size () && path[i] != L'\\' && path[i] != L'/')
            continue;

        wchar_t saved = i < path.size () ? path[i] : 0;
        if (i < path.size ())
            path[i] = 0;
        CreateDirectoryW (path.c_str (), NULL);
        if (i < path.size ())
            path[i] = saved;
    }
}

/* ------------------------------------------------------------------ */
/* status bar                                                          */
/* ------------------------------------------------------------------ */

static void
status_refresh (void)
{
    if (!status_count || !status_selected)
        return;

    if (!store)
    {
        gtk_label_set_text (GTK_LABEL (status_count), "No archive open");
        gtk_label_set_text (GTK_LABEL (status_selected), "");
        return;
    }

    guint items = 0;
    guint64 total = 0;
    GtkTreeIter iter;
    gboolean valid = gtk_tree_model_get_iter_first (GTK_TREE_MODEL (store), &iter);

    while (valid)
    {
        guint64 size = 0;
        gtk_tree_model_get (GTK_TREE_MODEL (store), &iter, COL_SIZE_BYTES, &size, -1);
        total += size;
        items++;
        valid = gtk_tree_model_iter_next (GTK_TREE_MODEL (store), &iter);
    }

    gchar *human = win_format_size (total);
    gchar *text = g_strdup_printf ("%u item%s, %s uncompressed",
                                   items, items == 1 ? "" : "s", human);
    gtk_label_set_text (GTK_LABEL (status_count), text);
    g_free (text);
    g_free (human);

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    gint rows = gtk_tree_selection_count_selected_rows (selection);

    if (rows > 0)
    {
        gchar *sel = g_strdup_printf ("%d selected", rows);
        gtk_label_set_text (GTK_LABEL (status_selected), sel);
        g_free (sel);
    }
    else
    {
        gtk_label_set_text (GTK_LABEL (status_selected), "");
    }
}

static void
on_selection_changed (GtkTreeSelection *selection, gpointer user_data)
{
    (void) selection;
    (void) user_data;
    status_refresh ();
}

/* ------------------------------------------------------------------ */
/* reading an archive                                                  */
/* ------------------------------------------------------------------ */

/* Close whatever is open and empty the list. */
static void
close_archive (void)
{
    gtk_list_store_clear (store);
    g_free (archive_path);
    archive_path = NULL;
    g_free (archive_name);
    archive_name = NULL;

    gtk_window_set_title (GTK_WINDOW (window), "Archive Manager");
    status_refresh ();
}

/* Read the table of contents.  Returns FALSE (and fills `error`) when the
 * file is not an archive libarchive understands. */
static gboolean
load_archive (const char *path, GError **error)
{
    wchar_t *wide = win_utf8_to_wide (path);
    if (!wide)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_INVAL,
                     "Cannot read the file name.");
        return FALSE;
    }

    struct archive *a = archive_read_new ();
    archive_read_support_filter_all (a);
    archive_read_support_format_all (a);

    if (archive_read_open_filename_w (a, wide, 65536) != ARCHIVE_OK)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                     "%s", archive_error_string (a) ? archive_error_string (a)
                                                    : "Not an archive this program can read.");
        archive_read_free (a);
        g_free (wide);
        return FALSE;
    }
    g_free (wide);

    gtk_list_store_clear (store);

    struct archive_entry *entry;
    int r;
    gboolean any = FALSE;

    while ((r = archive_read_next_header (a, &entry)) == ARCHIVE_OK ||
           r == ARCHIVE_WARN)
    {
        const char *name = archive_entry_pathname_utf8 (entry);
        if (!name)
            name = archive_entry_pathname (entry);

        if (!name || !*name)
        {
            archive_read_data_skip (a);
            continue;
        }

        gboolean is_dir = archive_entry_filetype (entry) == AE_IFDIR;
        gchar *display = g_strdup (name);
        if (g_str_has_suffix (display, "/"))
            display[strlen (display) - 1] = '\0';

        guint64 size = is_dir ? 0 : (guint64) archive_entry_size (entry);
        time_t modified = (time_t) archive_entry_mtime (entry);

        gchar when[64] = "";
        if (modified > 0)
        {
            struct tm tm_buf;
            if (localtime_s (&tm_buf, &modified) == 0)
                strftime (when, sizeof (when), "%Y-%m-%d %H:%M", &tm_buf);
        }
        else
        {
            g_strlcpy (when, "-", sizeof (when));
        }

        gchar *size_text = is_dir ? g_strdup ("") : win_format_size (size);
        const char *type_text = is_dir ? "Folder" : "File";

        GtkTreeIter iter;
        gtk_list_store_append (store, &iter);
        gtk_list_store_set (store, &iter,
                            COL_PIXBUF, is_dir ? icon_folder : icon_file,
                            COL_NAME, display,
                            COL_PATH, name,
                            COL_SIZE_STR, size_text,
                            COL_SIZE_BYTES, size,
                            COL_TYPE_STR, type_text,
                            COL_MODIFIED_STR, when,
                            COL_MODIFIED, (glong) modified,
                            COL_IS_DIR, is_dir,
                            -1);

        g_free (size_text);
        g_free (display);
        archive_read_data_skip (a);
        any = TRUE;
    }

    gboolean ok = TRUE;
    if (!any && r != ARCHIVE_EOF)
    {
        g_set_error (error, G_FILE_ERROR, G_FILE_ERROR_FAILED,
                     "%s", archive_error_string (a) ? archive_error_string (a)
                                                    : "The archive is empty or damaged.");
        ok = FALSE;
    }

    archive_read_close (a);
    archive_read_free (a);

    if (ok)
    {
        g_free (archive_path);
        archive_path = g_strdup (path);
        g_free (archive_name);
        archive_name = g_path_get_basename (path);

        gchar *title = g_strdup_printf ("Archive Manager - %s", archive_name);
        gtk_window_set_title (GTK_WINDOW (window), title);
        g_free (title);
    }

    status_refresh ();
    return ok;
}

/* ------------------------------------------------------------------ */
/* extracting                                                          */
/* ------------------------------------------------------------------ */

/* Copy the wanted entries of `arc` into `dest_dir`.  `wanted` holds the
 * entry pathnames the user selected; when `all` is TRUE every entry is
 * written.  Returns the number of entries written, or -1 on failure. */
static gint
extract_entries (const char *arc, const char *dest_dir,
                 GHashTable *wanted, gboolean all, gchar **error_text)
{
    wchar_t *wide_arc = win_utf8_to_wide (arc);
    if (!wide_arc)
        return -1;

    struct archive *a = archive_read_new ();
    archive_read_support_filter_all (a);
    archive_read_support_format_all (a);

    if (archive_read_open_filename_w (a, wide_arc, 65536) != ARCHIVE_OK)
    {
        *error_text = g_strdup (archive_error_string (a));
        archive_read_free (a);
        g_free (wide_arc);
        return -1;
    }
    g_free (wide_arc);

    struct archive *disk = archive_write_disk_new ();
    archive_write_disk_set_options (disk,
                                    ARCHIVE_EXTRACT_TIME |
                                    ARCHIVE_EXTRACT_UNLINK |
                                    ARCHIVE_EXTRACT_SECURE_NODOTDOT |
                                    ARCHIVE_EXTRACT_SECURE_SYMLINKS);
    archive_write_disk_set_standard_lookup (disk);

    struct archive_entry *entry;
    gint written = 0;
    gboolean failed = FALSE;

    for (;;)
    {
        int r = archive_read_next_header (a, &entry);
        if (r == ARCHIVE_EOF)
            break;
        if (r < ARCHIVE_WARN)
        {
            *error_text = g_strdup (archive_error_string (a));
            failed = TRUE;
            break;
        }

        const char *name = archive_entry_pathname_utf8 (entry);
        if (!name)
            name = archive_entry_pathname (entry);

        if (!name || !*name || !is_safe_entry_name (name))
        {
            archive_read_data_skip (a);
            continue;
        }

        if (!all && !(wanted && g_hash_table_contains (wanted, name)))
        {
            archive_read_data_skip (a);
            continue;
        }

        gchar *relative = g_strdup (name);
        to_backslashes (relative);
        gchar *full = g_build_filename (dest_dir, relative, NULL);
        wchar_t *wide_full = win_utf8_to_wide (full);

        if (!wide_full)
        {
            g_free (full);
            g_free (relative);
            archive_read_data_skip (a);
            continue;
        }

        if (archive_entry_filetype (entry) == AE_IFDIR)
        {
            ensure_directory (wide_full);
            g_free (wide_full);
            g_free (full);
            g_free (relative);
            archive_read_data_skip (a);
            written++;
            continue;
        }

        ensure_parent_dirs (wide_full);
        archive_entry_copy_pathname_w (entry, wide_full);

        int wr = archive_write_header (disk, entry);
        if (wr < ARCHIVE_WARN)
        {
            *error_text = g_strdup (archive_error_string (disk));
            failed = TRUE;
            g_free (wide_full);
            g_free (full);
            g_free (relative);
            break;
        }

        if (wr == ARCHIVE_OK && archive_entry_size (entry) > 0)
        {
            const void *buffer = NULL;
            size_t block_size = 0;
            la_int64_t offset = 0;

            while ((r = archive_read_data_block (a, &buffer, &block_size, &offset)) == ARCHIVE_OK)
            {
                if (archive_write_data_block (disk, buffer, block_size, offset) < ARCHIVE_WARN)
                {
                    *error_text = g_strdup (archive_error_string (disk));
                    failed = TRUE;
                    break;
                }
            }

            if (r != ARCHIVE_EOF && r < ARCHIVE_WARN && !failed)
            {
                *error_text = g_strdup (archive_error_string (a));
                failed = TRUE;
            }
        }

        archive_write_finish_entry (disk);
        g_free (wide_full);
        g_free (full);
        g_free (relative);

        if (failed)
            break;

        written++;
    }

    archive_read_close (a);
    archive_read_free (a);
    archive_write_close (disk);
    archive_write_free (disk);

    if (failed)
    {
        if (!*error_text)
            *error_text = g_strdup ("Extraction failed.");
        return -1;
    }

    return written;
}

/* Collect the pathnames of the selected rows; NULL when nothing is selected. */
static GHashTable *
selected_entry_paths (void)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    GtkTreeModel *model = GTK_TREE_MODEL (store);
    GList *rows = gtk_tree_selection_get_selected_rows (selection, &model);

    if (!rows)
        return NULL;

    GHashTable *paths = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);

    for (GList *item = rows; item; item = item->next)
    {
        GtkTreeIter iter;
        if (!gtk_tree_model_get_iter (model, &iter, (GtkTreePath *) item->data))
            continue;

        gchar *path = NULL;
        gtk_tree_model_get (model, &iter, COL_PATH, &path, -1);
        if (path)
            g_hash_table_add (paths, path);
    }

    g_list_free_full (rows, (GDestroyNotify) gtk_tree_path_free);
    return paths;
}

/* Extract the selection (or everything), then report where it went. */
static void
extract_to (const char *destination, gboolean selection_only)
{
    if (!archive_path)
        return;

    gchar *dest = g_strdup (destination);
    if (!g_file_test (dest, G_FILE_TEST_EXISTS))
        g_mkdir_with_parents (dest, 0755);

    GHashTable *wanted = selection_only ? selected_entry_paths () : NULL;
    gboolean all = (wanted == NULL);

    gchar *error_text = NULL;
    GdkWindow *gdk_window = gtk_widget_get_window (window);
    GdkCursor *cursor = gdk_cursor_new_for_display (gdk_display_get_default (), GDK_WATCH);
    if (gdk_window)
        gdk_window_set_cursor (gdk_window, cursor);

    while (gtk_events_pending ())
        gtk_main_iteration ();

    gint written = extract_entries (archive_path, dest, wanted, all, &error_text);

    if (gdk_window)
        gdk_window_set_cursor (gdk_window, NULL);
    g_object_unref (cursor);

    if (wanted)
        g_hash_table_destroy (wanted);

    if (written < 0)
    {
        show_error ("Extraction failed", "%s", error_text ? error_text : "Unknown error.");
    }
    else
    {
        gchar *text = g_strdup_printf ("%d item%s extracted to\n%s",
                                       written, written == 1 ? "" : "s", dest);
        GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
                                                    GTK_DIALOG_MODAL,
                                                    GTK_MESSAGE_INFO,
                                                    GTK_BUTTONS_OK,
                                                    "%s", text);
        gtk_window_set_title (GTK_WINDOW (dialog), "Extract");
        gtk_dialog_run (GTK_DIALOG (dialog));
        gtk_widget_destroy (dialog);
        g_free (text);
    }

    g_free (error_text);
    g_free (dest);
}

/* The folder next to the archive, named like it: "photos.zip" -> "photos". */
static gchar *
suggested_destination (void)
{
    gchar *folder = g_path_get_dirname (archive_path);
    gchar *stem = g_strdup (archive_name);

    const char *two_part[] = { ".tar.gz", ".tar.bz2", ".tar.xz", ".tgz", ".tbz2", ".txz" };
    gboolean stripped = FALSE;

    for (guint i = 0; i < G_N_ELEMENTS (two_part); i++)
    {
        gsize len = strlen (two_part[i]);
        if (strlen (stem) > len && g_ascii_strcasecmp (stem + strlen (stem) - len, two_part[i]) == 0)
        {
            stem[strlen (stem) - len] = '\0';
            stripped = TRUE;
            break;
        }
    }

    if (!stripped)
    {
        gchar *dot = g_strrstr (stem, ".");
        if (dot && dot != stem)
            *dot = '\0';
    }

    gchar *dest = g_build_filename (folder, stem, NULL);
    g_free (stem);
    g_free (folder);
    return dest;
}

static void
on_extract_clicked (GtkButton *button, gpointer user_data)
{
    (void) button;
    (void) user_data;

    if (!archive_path)
        return;

    gchar *dest = suggested_destination ();
    extract_to (dest, TRUE);
    g_free (dest);
}

static void
on_extract_here (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;

    if (!archive_path)
        return;

    gchar *folder = g_path_get_dirname (archive_path);
    extract_to (folder, TRUE);
    g_free (folder);
}

static void
on_extract_to_clicked (GtkButton *button, gpointer user_data)
{
    (void) button;
    (void) user_data;

    if (!archive_path)
        return;

    /* The native Windows folder dialog, the same one the Image Viewer uses. */
    gchar *suggested = suggested_destination ();
    gchar *start_dir = g_path_get_dirname (suggested);
    gchar *dest = win_file_dialog_select_folder ("Extract To", start_dir);

    g_free (start_dir);
    g_free (suggested);

    if (dest)
    {
        extract_to (dest, TRUE);
        g_free (dest);
    }
}

/* Double click: a folder does nothing (the list is flat), a file is
 * extracted into a scratch folder and handed to its usual program. */
static void
on_row_activated (GtkTreeView *view, GtkTreePath *path, GtkTreeViewColumn *column, gpointer user_data)
{
    (void) view;
    (void) column;
    (void) user_data;

    if (!archive_path)
        return;

    GtkTreeIter iter;
    if (!gtk_tree_model_get_iter (GTK_TREE_MODEL (store), &iter, path))
        return;

    gboolean is_dir = FALSE;
    gchar *entry_path = NULL;
    gchar *display = NULL;
    gtk_tree_model_get (GTK_TREE_MODEL (store), &iter,
                        COL_IS_DIR, &is_dir,
                        COL_PATH, &entry_path,
                        COL_NAME, &display,
                        -1);

    if (is_dir || !entry_path)
    {
        g_free (entry_path);
        g_free (display);
        return;
    }

    GError *error = NULL;
    gchar *temp_dir = g_dir_make_tmp ("archiver-XXXXXX", &error);

    if (!temp_dir)
    {
        show_error ("Extract", "Cannot create a temporary folder: %s",
                    error ? error->message : "unknown error");
        g_clear_error (&error);
        g_free (entry_path);
        g_free (display);
        return;
    }

    GHashTable *wanted = g_hash_table_new_full (g_str_hash, g_str_equal, g_free, NULL);
    g_hash_table_add (wanted, g_strdup (entry_path));

    gchar *error_text = NULL;
    gint written = extract_entries (archive_path, temp_dir, wanted, FALSE, &error_text);
    g_hash_table_destroy (wanted);

    if (written < 0)
    {
        show_error ("Extract", "%s", error_text ? error_text : "Unknown error.");
    }
    else
    {
        gchar *relative = g_strdup (entry_path);
        to_backslashes (relative);
        gchar *full = g_build_filename (temp_dir, relative, NULL);
        win_open_path (full);
        g_free (full);
        g_free (relative);
    }

    g_free (error_text);
    g_free (temp_dir);
    g_free (entry_path);
    g_free (display);
}

/* ------------------------------------------------------------------ */
/* opening                                                             */
/* ------------------------------------------------------------------ */

static void open_archive_dialog (void);

static gboolean
open_archive (const char *path)
{
    GError *error = NULL;

    if (!load_archive (path, &error))
    {
        show_error ("Archive Manager", "Cannot open %s:\n%s",
                    path, error ? error->message : "unknown error");
        g_clear_error (&error);
        return FALSE;
    }

    return TRUE;
}

static void
on_open_clicked (GtkButton *button, gpointer user_data)
{
    (void) button;
    (void) user_data;
    open_archive_dialog ();
}

static void
open_archive_dialog (void)
{
    /* The native Windows open dialog, the same one the Image Viewer uses. */
    gchar *path = win_file_dialog_open (
        "Open Archive",
        "Archives (zip, rar, 7z, tar.gz)|"
        "*.zip;*.rar;*.7z;*.tar.gz;*.tgz;*.tar\n"
        "All files|*.*",
        NULL);

    if (path)
    {
        open_archive (path);
        g_free (path);
    }
}

static void
on_select_all (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    gtk_tree_selection_select_all (selection);
}

static void
on_select_none (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    gtk_tree_selection_unselect_all (selection);
}

static void
on_close_archive (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;
    close_archive ();
}

static void
on_quit (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;
    gtk_main_quit ();
}

static void
on_about (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;

    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_window_set_title (GTK_WINDOW (dialog), "About Archive Manager");
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog), "Archive Manager");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "1.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
                                   "Views and extracts ZIP, RAR, 7z and tar.gz archives.\n"
                                   "Uses libarchive (BSD licence).");
    if (icon_folder)
        gtk_about_dialog_set_logo (GTK_ABOUT_DIALOG (dialog), icon_folder);
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
}

static gboolean
on_key_press (GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
    (void) widget;
    (void) user_data;

    if ((event->state & GDK_CONTROL_MASK) == 0)
        return FALSE;

    switch (event->keyval)
    {
    case GDK_KEY_o:
        open_archive_dialog ();
        return TRUE;
    case GDK_KEY_e:
        on_extract_clicked (NULL, NULL);
        return TRUE;
    case GDK_KEY_a:
        on_select_all (NULL, NULL);
        return TRUE;
    default:
        return FALSE;
    }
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

    GtkWidget *open_item = gtk_menu_item_new_with_mnemonic ("_Open...");
    g_signal_connect (open_item, "activate", G_CALLBACK (on_open_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), open_item);

    GtkWidget *close_item = gtk_menu_item_new_with_mnemonic ("_Close Archive");
    g_signal_connect (close_item, "activate", G_CALLBACK (on_close_archive), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), close_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());

    GtkWidget *extract_item = gtk_menu_item_new_with_mnemonic ("_Extract");
    g_signal_connect (extract_item, "activate", G_CALLBACK (on_extract_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), extract_item);

    GtkWidget *extract_here_item = gtk_menu_item_new_with_mnemonic ("Extract _Here");
    g_signal_connect (extract_here_item, "activate", G_CALLBACK (on_extract_here), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), extract_here_item);

    GtkWidget *extract_to_item = gtk_menu_item_new_with_mnemonic ("Extract _To...");
    g_signal_connect (extract_to_item, "activate", G_CALLBACK (on_extract_to_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), extract_to_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());

    GtkWidget *quit_item = gtk_menu_item_new_with_mnemonic ("E_xit");
    g_signal_connect (quit_item, "activate", G_CALLBACK (on_quit), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), quit_item);

    gtk_menu_item_set_submenu (GTK_MENU_ITEM (file_item), file_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), file_item);

    GtkWidget *edit_item = gtk_menu_item_new_with_mnemonic ("_Edit");
    GtkWidget *edit_menu = gtk_menu_new ();

    GtkWidget *select_all_item = gtk_menu_item_new_with_mnemonic ("Select _All");
    g_signal_connect (select_all_item, "activate", G_CALLBACK (on_select_all), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (edit_menu), select_all_item);

    GtkWidget *select_none_item = gtk_menu_item_new_with_mnemonic ("Select _None");
    g_signal_connect (select_none_item, "activate", G_CALLBACK (on_select_none), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (edit_menu), select_none_item);

    gtk_menu_item_set_submenu (GTK_MENU_ITEM (edit_item), edit_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), edit_item);

    GtkWidget *help_item = gtk_menu_item_new_with_mnemonic ("_Help");
    GtkWidget *help_menu = gtk_menu_new ();

    GtkWidget *about_item = gtk_menu_item_new_with_mnemonic ("_About Archive Manager");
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

    GtkToolItem *open_item = gtk_tool_button_new (NULL, "Open");
    g_signal_connect (open_item, "clicked", G_CALLBACK (on_open_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), open_item, -1);

    GtkToolItem *extract_item = gtk_tool_button_new (NULL, "Extract");
    gtk_widget_set_tooltip_text (GTK_WIDGET (extract_item),
                                 "Extract the selection, or the whole archive");
    g_signal_connect (extract_item, "clicked", G_CALLBACK (on_extract_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), extract_item, -1);

    GtkToolItem *to_item = gtk_tool_button_new (NULL, "Extract To...");
    g_signal_connect (to_item, "clicked", G_CALLBACK (on_extract_to_clicked), NULL);
    gtk_toolbar_insert (GTK_TOOLBAR (toolbar), to_item, -1);

    return toolbar;
}

static GtkWidget *
build_tree_view (void)
{
    GtkWidget *view = gtk_tree_view_new_with_model (GTK_TREE_MODEL (store));

    GtkCellRenderer *pix_renderer = gtk_cell_renderer_pixbuf_new ();
    GtkCellRenderer *text_renderer = gtk_cell_renderer_text_new ();
    GtkCellRenderer *size_renderer = gtk_cell_renderer_text_new ();
    GtkCellRenderer *type_renderer = gtk_cell_renderer_text_new ();
    GtkCellRenderer *modified_renderer = gtk_cell_renderer_text_new ();

    GtkTreeViewColumn *icon_column = gtk_tree_view_column_new_with_attributes (
        "Icon", pix_renderer, "pixbuf", COL_PIXBUF, NULL);

    GtkTreeViewColumn *name_column = gtk_tree_view_column_new_with_attributes (
        "Name", text_renderer, "text", COL_NAME, NULL);
    gtk_tree_view_column_set_sort_column_id (name_column, COL_NAME);
    gtk_tree_view_column_set_sort_indicator (name_column, TRUE);
    gtk_tree_view_column_set_sort_order (name_column, GTK_SORT_ASCENDING);
    gtk_tree_view_column_set_resizable (name_column, TRUE);
    gtk_tree_view_column_set_min_width (name_column, 220);

    GtkTreeViewColumn *size_column = gtk_tree_view_column_new_with_attributes (
        "Size", size_renderer, "text", COL_SIZE_STR, NULL);
    gtk_tree_view_column_set_alignment (size_column, 1.0f);
    gtk_tree_view_column_set_sort_column_id (size_column, COL_SIZE_BYTES);
    gtk_tree_view_column_set_resizable (size_column, TRUE);
    gtk_tree_view_column_set_min_width (size_column, 80);

    GtkTreeViewColumn *type_column = gtk_tree_view_column_new_with_attributes (
        "Type", type_renderer, "text", COL_TYPE_STR, NULL);
    gtk_tree_view_column_set_sort_column_id (type_column, COL_TYPE_STR);
    gtk_tree_view_column_set_resizable (type_column, TRUE);
    gtk_tree_view_column_set_min_width (type_column, 90);

    GtkTreeViewColumn *modified_column = gtk_tree_view_column_new_with_attributes (
        "Modified", modified_renderer, "text", COL_MODIFIED_STR, NULL);
    gtk_tree_view_column_set_sort_column_id (modified_column, COL_MODIFIED);
    gtk_tree_view_column_set_resizable (modified_column, TRUE);
    gtk_tree_view_column_set_min_width (modified_column, 130);

    gtk_tree_view_append_column (GTK_TREE_VIEW (view), icon_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), name_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), size_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), type_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), modified_column);

    gtk_tree_view_set_headers_clickable (GTK_TREE_VIEW (view), TRUE);
    gtk_tree_view_set_enable_search (GTK_TREE_VIEW (view), TRUE);
    gtk_tree_view_set_search_column (GTK_TREE_VIEW (view), COL_NAME);

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (view));
    gtk_tree_selection_set_mode (selection, GTK_SELECTION_MULTIPLE);
    g_signal_connect (selection, "changed", G_CALLBACK (on_selection_changed), NULL);
    g_signal_connect (view, "row-activated", G_CALLBACK (on_row_activated), NULL);

    /* Name, ascending, the way a fresh Cabinet lists a folder. */
    gtk_tree_sortable_set_sort_column_id (GTK_TREE_SORTABLE (store), COL_NAME, GTK_SORT_ASCENDING);

    return view;
}

static GtkWidget *
build_window (void)
{
    GtkWidget *main_window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (main_window), "Archive Manager");
    gtk_window_set_default_size (GTK_WINDOW (main_window), 760, 480);
    if (icon_folder)
        gtk_window_set_icon (GTK_WINDOW (main_window), icon_folder);

    g_signal_connect (main_window, "destroy", G_CALLBACK (gtk_main_quit), NULL);
    g_signal_connect (main_window, "key-press-event", G_CALLBACK (on_key_press), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add (GTK_CONTAINER (main_window), vbox);

    gtk_box_pack_start (GTK_BOX (vbox), build_menubar (), FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), build_toolbar (), FALSE, FALSE, 0);

    GtkWidget *scroller = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroller), GTK_SHADOW_ETCHED_IN);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroller),
                                    GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand (scroller, TRUE);

    tree_view = build_tree_view ();
    gtk_container_add (GTK_CONTAINER (scroller), tree_view);
    gtk_box_pack_start (GTK_BOX (vbox), scroller, TRUE, TRUE, 0);

    /* Status bar: how much is in the archive, and how much is selected. */
    GtkWidget *statusbar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width (GTK_CONTAINER (statusbar), 4);

    status_count = gtk_label_new ("No archive open");
    gtk_label_set_xalign (GTK_LABEL (status_count), 0.0f);
    gtk_box_pack_start (GTK_BOX (statusbar), status_count, TRUE, TRUE, 0);

    status_selected = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (status_selected), 1.0f);
    gtk_box_pack_end (GTK_BOX (statusbar), status_selected, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (vbox), statusbar, FALSE, FALSE, 0);

    return main_window;
}

int
main (int argc, char *argv[])
{
    /* A file named on the command line is resolved before the working
     * directory moves to the folder archiver.exe lives in. */
    gchar *start_archive = (argc > 1 && argv[1] && *argv[1])
                           ? g_canonicalize_filename (argv[1], NULL) : NULL;
    win_use_executable_dir ();

    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    /* Same folder/file bitmaps Cabinet's list uses, out of cab-res.dll. */
    icon_folder = pngdll_load_pixbuf (RES_FOLDER, 16, 16);
    icon_file = shell_icon_by_index (0, 16);

    store = gtk_list_store_new (NUM_COLS,
                                GDK_TYPE_PIXBUF,   /* COL_PIXBUF */
                                G_TYPE_STRING,     /* COL_NAME */
                                G_TYPE_STRING,     /* COL_PATH */
                                G_TYPE_STRING,     /* COL_SIZE_STR */
                                G_TYPE_UINT64,     /* COL_SIZE_BYTES */
                                G_TYPE_STRING,     /* COL_TYPE_STR */
                                G_TYPE_STRING,     /* COL_MODIFIED_STR */
                                G_TYPE_LONG,       /* COL_MODIFIED */
                                G_TYPE_BOOLEAN);   /* COL_IS_DIR */

    window = build_window ();
    status_refresh ();

    gtk_widget_show_all (window);

    /* "Open with" and a dropped file both arrive as the first argument. */
    if (start_archive)
    {
        open_archive (start_archive);
        g_free (start_archive);
    }

    gtk_main ();

    close_archive ();
    if (icon_folder)
        g_object_unref (icon_folder);
    if (icon_file)
        g_object_unref (icon_file);
    g_object_unref (store);

    return 0;
}
