/*
 * find - a fast file and folder search for Cabinet Shell.
 *
 * It is the Find: Files and Folders box of Windows 95, built on the same
 * worker-thread pattern as Lint: the walk runs off the main thread, rows come
 * back in small batches, and Stop stays usable on a big drive.  The name box
 * takes the DOS wildcards * and ? and is not case sensitive.
 */
#include "winutil.h"
#include "icons.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <gdk/gdkwin32.h>
#include <glib/gstdio.h>
#include <windows.h>
#include <shellapi.h>

#include <string>
#include <vector>
#include <algorithm>
#include <cstring>

enum {
    COL_PIXBUF,
    COL_NAME,
    COL_FOLDER,
    COL_SIZE_STR,
    COL_SIZE,
    COL_TYPE,
    COL_PATH,
    COL_IS_DIR,
    NUM_COLS
};

struct Row
{
    std::string path;
    std::string folder;
    std::string name;
    std::string type;
    guint64 size;
    gboolean is_dir;
};

static GtkWidget *window = NULL;
static GtkWidget *tree_view = NULL;
static GtkListStore *store = NULL;
static GtkWidget *status_label = NULL;
static GtkWidget *summary_label = NULL;
static GtkWidget *name_entry = NULL;
static GtkWidget *folder_entry = NULL;
static GtkWidget *recursive_check = NULL;

static gchar *search_root = NULL;
static gchar *search_pattern = NULL;
/* The pattern lowercased once per search.  Compiling it for every file was the
 * slow part of the walk. */
static gchar *lower_pattern = NULL;

/* --- state shared with the worker thread -------------------------------- */
static GMutex state_mutex;
static std::vector<Row> pending_rows;
static gboolean search_running = FALSE;
static gboolean search_done = FALSE;
static gint cancel_flag = 0;
static guint64 scanned_files = 0;
static guint64 scanned_folders = 0;
static guint64 found_rows = 0;
static gboolean search_subfolders = TRUE;

static guint drain_timer = 0;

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
    gtk_label_set_text (GTK_LABEL (summary_label), text);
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

/* The DOS wildcard match, on the lowercased name so "*.TXT" finds "a.txt". */
static gboolean
name_matches (const char *name)
{
    if (!lower_pattern || !*lower_pattern || strcmp (lower_pattern, "*") == 0)
        return TRUE;

    gchar *lower_name = g_ascii_strdown (name, -1);
    gboolean match = g_pattern_match_simple (lower_pattern, lower_name);
    g_free (lower_name);
    return match;
}

static void
queue_row (const Row &row)
{
    g_mutex_lock (&state_mutex);
    pending_rows.push_back (row);
    g_mutex_unlock (&state_mutex);
}

/* Walk one folder with the wide API: real attributes, no ANSI codepage
 * trouble, and reparse points are skipped so a junction cannot loop. */
static void
walk_folder (const std::wstring &wide_dir, const std::string &utf8_dir,
             gboolean recurse)
{
    WIN32_FIND_DATAW data;

    /* Keep exactly one separator, so a root like "C:\" does not become
     * "C:\\*" and child paths do not carry a double slash. */
    std::wstring base = wide_dir;
    while (!base.empty () && (base.back () == L'\\' || base.back () == L'/'))
        base.pop_back ();
    if (base.empty ())
        base = wide_dir.substr (0, 1); /* a bare drive, "C" */
    base += L'\\';

    std::wstring pattern = base + L"*";
    HANDLE handle = FindFirstFileW (pattern.c_str (), &data);

    if (handle == INVALID_HANDLE_VALUE)
        return;

    do
    {
        if (g_atomic_int_get (&cancel_flag))
            break;

        if (wcscmp (data.cFileName, L".") == 0 || wcscmp (data.cFileName, L"..") == 0)
            continue;

        if (data.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)
            continue;

        gchar *name = win_wide_to_utf8 (data.cFileName);
        if (!name)
            continue;

        gchar *child_utf8 = g_build_filename (utf8_dir.c_str (), name, NULL);
        std::wstring child_wide = base + data.cFileName;
        gboolean is_dir = (data.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

        if (is_dir)
        {
            g_mutex_lock (&state_mutex);
            scanned_folders++;
            g_mutex_unlock (&state_mutex);
        }
        else
        {
            g_mutex_lock (&state_mutex);
            scanned_files++;
            g_mutex_unlock (&state_mutex);
        }

        if (name_matches (name))
        {
            Row row;
            row.path = child_utf8;
            gchar *parent = g_path_get_dirname (child_utf8);
            row.folder = parent;
            g_free (parent);
            row.name = name;
            row.size = is_dir ? 0
                              : (((guint64) data.nFileSizeHigh << 32) | data.nFileSizeLow);
            row.is_dir = is_dir;
            row.type = is_dir ? "Folder" : "File";
            queue_row (row);
        }

        if (is_dir && recurse)
            walk_folder (child_wide, child_utf8, recurse);

        g_free (child_utf8);
        g_free (name);
    }
    while (FindNextFileW (handle, &data));

    FindClose (handle);
}

static gpointer
search_thread (gpointer data)
{
    (void) data;

    /* Snapshot the checkbox state: the worker must not read a widget. */
    gboolean recurse;
    {
        g_mutex_lock (&state_mutex);
        recurse = search_subfolders;
        g_mutex_unlock (&state_mutex);
    }

    wchar_t *wide_root = win_utf8_to_wide (search_root);
    if (wide_root)
    {
        walk_folder (wide_root, search_root, recurse);
        g_free (wide_root);
    }

    g_mutex_lock (&state_mutex);
    search_done = TRUE;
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
    guint64 files, folders, rows;

    g_mutex_lock (&state_mutex);
    batch.swap (pending_rows);
    done = search_done;
    files = scanned_files;
    folders = scanned_folders;
    rows = found_rows;
    g_mutex_unlock (&state_mutex);

    for (const Row &row : batch)
    {
        GtkTreeIter iter;
        gchar *size_text = row.size ? win_format_size (row.size) : g_strdup ("");
        GdkPixbuf *icon = row.is_dir ? icon_folder : icon_file;

        GdkPixbuf *shell_icon = shell_icon_cached (row.path.c_str (), row.is_dir, 16);
        if (shell_icon)
            icon = shell_icon;

        gtk_list_store_append (store, &iter);
        gtk_list_store_set (store, &iter,
                            COL_PIXBUF, icon,
                            COL_NAME, row.name.c_str (),
                            COL_FOLDER, row.folder.c_str (),
                            COL_SIZE_STR, size_text,
                            COL_SIZE, row.size,
                            COL_TYPE, row.type.c_str (),
                            COL_PATH, row.path.c_str (),
                            COL_IS_DIR, row.is_dir,
                            -1);

        if (shell_icon)
            g_object_unref (shell_icon);

        g_free (size_text);
        rows++;
    }

    g_mutex_lock (&state_mutex);
    found_rows = rows;
    g_mutex_unlock (&state_mutex);

    gchar *status = g_strdup_printf ("Searching... %" G_GUINT64_FORMAT
                                     " files in %" G_GUINT64_FORMAT " folders",
                                     files, folders);
    set_status (status);
    g_free (status);

    gchar *summary = g_strdup_printf ("%" G_GUINT64_FORMAT " found", rows);
    set_summary (summary);
    g_free (summary);

    if (done)
    {
        drain_timer = 0;
        g_mutex_lock (&state_mutex);
        search_running = FALSE;
        search_done = FALSE;
        g_mutex_unlock (&state_mutex);

        gchar *final = g_strdup_printf (
            "Done: %" G_GUINT64_FORMAT " files in %" G_GUINT64_FORMAT
            " folders, %" G_GUINT64_FORMAT " matches",
            files, folders, rows);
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
start_search (const char *folder, const char *pattern)
{
    if (search_running)
        return;

    if (!folder || !*folder)
    {
        show_error ("Find", "Pick a folder to search first.");
        return;
    }

    if (!g_file_test (folder, G_FILE_TEST_IS_DIR))
    {
        show_error ("Find", "\"%s\" is not a folder.", folder);
        return;
    }

    g_free (search_root);
    search_root = g_strdup (folder);
    g_free (search_pattern);
    search_pattern = g_strdup (pattern && *pattern ? pattern : "*");
    g_free (lower_pattern);
    lower_pattern = g_ascii_strdown (search_pattern, -1);

    search_subfolders = gtk_toggle_button_get_active (
        GTK_TOGGLE_BUTTON (recursive_check));

    gtk_list_store_clear (store);

    g_mutex_lock (&state_mutex);
    pending_rows.clear ();
    scanned_files = 0;
    scanned_folders = 0;
    found_rows = 0;
    search_running = TRUE;
    search_done = FALSE;
    g_mutex_unlock (&state_mutex);

    g_atomic_int_set (&cancel_flag, 0);

    gchar *title = g_strdup_printf ("Find - %s", search_root);
    gtk_window_set_title (GTK_WINDOW (window), title);
    g_free (title);

    set_status ("Searching...");
    set_summary (" ");

    g_thread_unref (g_thread_new ("find-scan", search_thread, NULL));

    if (!drain_timer)
        drain_timer = g_timeout_add (120, drain_results, NULL);
}

static void
on_browse_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    const gchar *current = gtk_entry_get_text (GTK_ENTRY (folder_entry));
    gchar *folder = win_file_dialog_select_folder ("Look in", current);

    if (folder)
    {
        gtk_entry_set_text (GTK_ENTRY (folder_entry), folder);
        g_free (folder);
    }
}

static void
on_search_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    start_search (gtk_entry_get_text (GTK_ENTRY (folder_entry)),
                  gtk_entry_get_text (GTK_ENTRY (name_entry)));
}

static void
on_stop_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    if (!search_running)
        return;

    g_atomic_int_set (&cancel_flag, 1);
    set_status ("Stopping...");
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
    gtk_tree_model_get (GTK_TREE_MODEL (store), &iter, COL_PATH, &file_path, -1);

    if (file_path)
    {
        win_open_path (file_path);
        g_free (file_path);
    }
}

static void
open_containing_folder (void)
{
    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    GtkTreeModel *model = GTK_TREE_MODEL (store);
    GtkTreeIter iter;
    gchar *file_path = NULL;
    gboolean is_dir = FALSE;

    if (!gtk_tree_selection_get_selected (selection, &model, &iter))
        return;

    gtk_tree_model_get (model, &iter,
                        COL_PATH, &file_path, COL_IS_DIR, &is_dir, -1);
    if (!file_path)
        return;

    if (is_dir)
    {
        win_open_path (file_path);
    }
    else
    {
        gchar *folder = g_path_get_dirname (file_path);
        win_open_path (folder);
        g_free (folder);
    }

    g_free (file_path);
}

static void
on_open_item (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;

    GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree_view));
    GtkTreeModel *model = GTK_TREE_MODEL (store);
    GtkTreeIter iter;
    gchar *file_path = NULL;

    if (!gtk_tree_selection_get_selected (selection, &model, &iter))
        return;

    gtk_tree_model_get (model, &iter, COL_PATH, &file_path, -1);
    if (file_path)
    {
        win_open_path (file_path);
        g_free (file_path);
    }
}

static void
on_open_folder (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;
    open_containing_folder ();
}

static void
on_context_menu (GtkWidget *view, GdkEventButton *event, gpointer data)
{
    (void) data;

    if (event->type != GDK_BUTTON_PRESS || event->button != 3)
        return;

    GtkTreePath *path = NULL;
    if (!gtk_tree_view_get_path_at_pos (GTK_TREE_VIEW (view), (gint) event->x,
                                        (gint) event->y, &path, NULL, NULL, NULL))
        return;

    gtk_tree_selection_select_path (
        gtk_tree_view_get_selection (GTK_TREE_VIEW (view)), path);
    gtk_tree_path_free (path);

    GtkWidget *menu = gtk_menu_new ();
    GtkWidget *open_item = gtk_menu_item_new_with_label ("Open");
    GtkWidget *folder_item = gtk_menu_item_new_with_label ("Open Containing Folder");

    g_signal_connect (open_item, "activate", G_CALLBACK (on_open_item), NULL);
    g_signal_connect (folder_item, "activate", G_CALLBACK (on_open_folder), NULL);

    gtk_menu_shell_append (GTK_MENU_SHELL (menu), open_item);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu), folder_item);
    g_signal_connect (menu, "selection-done", G_CALLBACK (gtk_widget_destroy), NULL);

    gtk_widget_show_all (menu);
    gtk_menu_popup_at_pointer (GTK_MENU (menu), (GdkEvent *) event);
}

static void
on_about (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;

    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog), "Find");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "1.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
        "Finds files and folders by name, with the DOS wildcards * and ?.");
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

    GtkWidget *search_item = gtk_menu_item_new_with_mnemonic ("_Search");
    g_signal_connect (search_item, "activate", G_CALLBACK (on_search_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), search_item);

    GtkWidget *stop_item = gtk_menu_item_new_with_mnemonic ("S_top");
    g_signal_connect (stop_item, "activate", G_CALLBACK (on_stop_clicked), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), stop_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());

    GtkWidget *quit_item = gtk_menu_item_new_with_mnemonic ("E_xit");
    g_signal_connect (quit_item, "activate", G_CALLBACK (on_quit), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), quit_item);

    gtk_menu_item_set_submenu (GTK_MENU_ITEM (file_item), file_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), file_item);

    GtkWidget *help_item = gtk_menu_item_new_with_mnemonic ("_Help");
    GtkWidget *help_menu = gtk_menu_new ();
    GtkWidget *about_item = gtk_menu_item_new_with_mnemonic ("_About Find");
    g_signal_connect (about_item, "activate", G_CALLBACK (on_about), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (help_menu), about_item);
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (help_item), help_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), help_item);

    return menubar;
}

static GtkWidget *
build_search_box (void)
{
    GtkWidget *frame = gtk_frame_new ("Search for");
    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 6);
    gtk_container_set_border_width (GTK_CONTAINER (grid), 6);
    gtk_container_add (GTK_CONTAINER (frame), grid);

    GtkWidget *name_label = gtk_label_new_with_mnemonic ("_Named:");
    gtk_label_set_xalign (GTK_LABEL (name_label), 0.0f);
    name_entry = gtk_entry_new ();
    gtk_entry_set_text (GTK_ENTRY (name_entry), "*");
    gtk_entry_set_activates_default (GTK_ENTRY (name_entry), TRUE);
    gtk_label_set_mnemonic_widget (GTK_LABEL (name_label), name_entry);

    GtkWidget *folder_label = gtk_label_new_with_mnemonic ("Look _in:");
    gtk_label_set_xalign (GTK_LABEL (folder_label), 0.0f);
    folder_entry = gtk_entry_new ();
    gtk_label_set_mnemonic_widget (GTK_LABEL (folder_label), folder_entry);
    GtkWidget *browse = gtk_button_new_with_label ("Browse...");

    recursive_check = gtk_check_button_new_with_mnemonic ("Include _subfolders");
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (recursive_check), TRUE);

    GtkWidget *search = gtk_button_new_with_label ("Search");
    GtkWidget *stop = gtk_button_new_with_label ("Stop");

    gtk_grid_attach (GTK_GRID (grid), name_label, 0, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), name_entry, 1, 0, 2, 1);
    gtk_grid_attach (GTK_GRID (grid), folder_label, 0, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), folder_entry, 1, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), browse, 2, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), recursive_check, 1, 2, 1, 1);

    GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_box_pack_end (GTK_BOX (buttons), stop, FALSE, FALSE, 0);
    gtk_box_pack_end (GTK_BOX (buttons), search, FALSE, FALSE, 0);
    gtk_grid_attach (GTK_GRID (grid), buttons, 2, 2, 1, 1);

    g_signal_connect (browse, "clicked", G_CALLBACK (on_browse_clicked), NULL);
    g_signal_connect (search, "clicked", G_CALLBACK (on_search_clicked), NULL);
    g_signal_connect (stop, "clicked", G_CALLBACK (on_stop_clicked), NULL);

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
    GtkCellRenderer *type_renderer = gtk_cell_renderer_text_new ();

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
    gtk_tree_view_column_set_min_width (folder_column, 240);

    GtkTreeViewColumn *size_column = gtk_tree_view_column_new_with_attributes (
        "Size", size_renderer, "text", COL_SIZE_STR, NULL);
    gtk_tree_view_column_set_alignment (size_column, 1.0f);
    gtk_tree_view_column_set_sort_column_id (size_column, COL_SIZE);
    gtk_tree_view_column_set_resizable (size_column, TRUE);
    gtk_tree_view_column_set_min_width (size_column, 80);

    GtkTreeViewColumn *type_column = gtk_tree_view_column_new_with_attributes (
        "Type", type_renderer, "text", COL_TYPE, NULL);
    gtk_tree_view_column_set_sort_column_id (type_column, COL_TYPE);
    gtk_tree_view_column_set_resizable (type_column, TRUE);
    gtk_tree_view_column_set_min_width (type_column, 70);

    gtk_tree_view_append_column (GTK_TREE_VIEW (view), icon_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), name_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), folder_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), size_column);
    gtk_tree_view_append_column (GTK_TREE_VIEW (view), type_column);

    gtk_tree_view_set_headers_clickable (GTK_TREE_VIEW (view), TRUE);
    gtk_tree_view_set_enable_search (GTK_TREE_VIEW (view), TRUE);
    gtk_tree_view_set_search_column (GTK_TREE_VIEW (view), COL_NAME);

    g_signal_connect (view, "row-activated", G_CALLBACK (on_row_activated), NULL);
    g_signal_connect (view, "button-press-event", G_CALLBACK (on_context_menu), NULL);

    gtk_tree_sortable_set_sort_column_id (GTK_TREE_SORTABLE (store), COL_NAME,
                                          GTK_SORT_ASCENDING);

    return view;
}

int
main (int argc, char **argv)
{
    /* A folder on the command line is the start folder, the way lint.exe
     * takes one.  A second word is the name pattern. */
    gchar *start_folder = (argc > 1 && argv[1] && argv[1][0])
                          ? g_canonicalize_filename (argv[1], NULL) : NULL;
    gchar *start_pattern = (argc > 2 && argv[2] && argv[2][0])
                           ? g_strdup (argv[2]) : NULL;

    win_use_executable_dir ();
    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    g_mutex_init (&state_mutex);

    icon_file = shell_icon_cached ("C:\\Windows\\notepad.exe", FALSE, 16);
    icon_folder = shell_icon_cached ("C:\\Windows", TRUE, 16);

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
    gtk_window_set_title (GTK_WINDOW (window), "Find");
    gtk_window_set_default_size (GTK_WINDOW (window), 900, 540);
    if (icon_folder)
        gtk_window_set_icon (GTK_WINDOW (window), icon_folder);
    g_signal_connect (window, "destroy", G_CALLBACK (on_destroy), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add (GTK_CONTAINER (window), vbox);

    gtk_box_pack_start (GTK_BOX (vbox), build_menubar (), FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), build_search_box (), FALSE, FALSE, 2);

    GtkWidget *scroller = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroller),
                                         GTK_SHADOW_ETCHED_IN);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroller),
                                    GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_vexpand (scroller, TRUE);

    tree_view = build_tree_view ();
    gtk_container_add (GTK_CONTAINER (scroller), tree_view);
    gtk_box_pack_start (GTK_BOX (vbox), scroller, TRUE, TRUE, 0);

    GtkWidget *statusbar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width (GTK_CONTAINER (statusbar), 4);

    status_label = gtk_label_new ("Type a name and press Search.");
    gtk_label_set_xalign (GTK_LABEL (status_label), 0.0f);
    gtk_box_pack_start (GTK_BOX (statusbar), status_label, TRUE, TRUE, 0);

    summary_label = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (summary_label), 1.0f);
    gtk_box_pack_end (GTK_BOX (statusbar), summary_label, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (vbox), statusbar, FALSE, FALSE, 0);

    if (start_folder)
        gtk_entry_set_text (GTK_ENTRY (folder_entry), start_folder);
    else
        gtk_entry_set_text (GTK_ENTRY (folder_entry), g_get_home_dir ());

    if (start_pattern)
        gtk_entry_set_text (GTK_ENTRY (name_entry), start_pattern);

    gtk_widget_show_all (window);
    gtk_widget_grab_focus (name_entry);

    if (start_folder)
        start_search (start_folder, start_pattern);

    g_free (start_folder);
    g_free (start_pattern);

    gtk_main ();

    /* Let the worker see the cancel flag before the process goes away. */
    g_atomic_int_set (&cancel_flag, 1);
    g_usleep (100000);

    return 0;
}
