/*
 * taskman - the Task Manager.
 *
 * A small process list in the spirit of lxtask, with the four columns such a
 * tool has had since Windows 9x: process name, PID, memory and CPU.  It is a
 * normal GTK3 program of this tree, so it takes its look from the active
 * theme in C:\Cabshell\themes, and it uses the Win32 process API directly
 * (Toolhelp32 for the process list, GetProcessTimes for the CPU share,
 * GetProcessMemoryInfo for the working set).
 *
 * End Task asks the program's windows to close first, so an editor can still
 * save its work; a program that does not go is terminated.  The list follows
 * the machine every two seconds while Auto refresh is on.
 */
#include "winutil.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <windows.h>
#include <shellapi.h>
#include <psapi.h>
#include <tlhelp32.h>

#include <map>
#include <string>

enum {
    COL_NAME,
    COL_PID,
    COL_MEMORY_KIB,
    COL_CPU,
    COL_COUNT
};

static GtkWidget *window = NULL;
static GtkWidget *tree = NULL;
static GtkWidget *status_label = NULL;
static GtkWidget *auto_check = NULL;
static GtkListStore *store = NULL;

/* Sampled once per refresh: the system's total processor time, its idle time
 * and the processor time of each process, so the next refresh can report the
 * share a process used in between.  Kept across refreshes on purpose.
 *
 * Task Manager shows the share of the whole machine, not of one core.  The
 * kernel time from GetSystemTimes() includes the idle time, so the idle part
 * is removed before the share is worked out; otherwise one busy core on an
 * eight-core machine would show about 12 % and light work would round to
 * 0.0 %. */
static ULONGLONG previous_total = 0;
static ULONGLONG previous_idle = 0;
static std::map<DWORD, ULONGLONG> previous_times;

static ULONGLONG filetime_value (const FILETIME &value)
{
    ULONGLONG high = (ULONGLONG) value.dwHighDateTime << 32;

    return high | (ULONGLONG) value.dwLowDateTime;
}

/* A process's file name, from the full image path when Windows lets us read
 * it, otherwise from the process list entry.  Always free with g_free. */
static gchar *process_name (DWORD pid, const wchar_t *fallback)
{
    wchar_t path[MAX_PATH];
    DWORD length = MAX_PATH;
    gchar *name = NULL;
    HANDLE process;

    process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);

    if (process)
    {
        if (QueryFullProcessImageNameW (process, 0, path, &length))
        {
            wchar_t *base = wcsrchr (path, L'\\');
            name = win_wide_to_utf8 (base ? base + 1 : path);
        }

        CloseHandle (process);
    }

    if (name == NULL)
        name = win_wide_to_utf8 (fallback);

    return name ? name : g_strdup ("?");
}

static BOOL CALLBACK post_close_to_window (HWND hwnd, LPARAM param)
{
    DWORD pid = (DWORD) param;
    DWORD window_pid = 0;

    GetWindowThreadProcessId (hwnd, &window_pid);

    if (window_pid == pid && IsWindowVisible (hwnd))
        PostMessageW (hwnd, WM_CLOSE, 0, 0);

    return TRUE;
}

/* TRUE when the process is gone.  Windows system processes and this program
 * itself cannot be ended. */
static bool end_process (guint pid)
{
    HANDLE process;

    if (pid <= 4 || pid == GetCurrentProcessId ())
        return false;

    process = OpenProcess (PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid);
    if (process == NULL)
        return false;

    EnumWindows (post_close_to_window, (LPARAM) (DWORD) pid);

    bool gone = true;

    if (WaitForSingleObject (process, 800) != WAIT_OBJECT_0)
    {
        gone = TerminateProcess (process, 1) != 0;
        WaitForSingleObject (process, 2000);
    }

    CloseHandle (process);

    return gone;
}

static guint selected_pid (void)
{
    GtkTreeSelection *selection;
    GtkTreeModel *model;
    GtkTreeIter iter;
    guint pid = 0;

    if (tree == NULL)
        return 0;

    selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (tree));
    if (!gtk_tree_selection_get_selected (selection, &model, &iter))
        return 0;

    gtk_tree_model_get (model, &iter, COL_PID, &pid, -1);

    return pid;
}

static void refresh_list (void)
{
    FILETIME idle_value, kernel_value, user_value;
    ULONGLONG total = 0;
    ULONGLONG idle = 0;
    ULONGLONG total_delta = 0;
    std::map<DWORD, ULONGLONG> current_times;
    guint keep_pid = selected_pid ();
    guint64 memory_sum = 0;
    int shown = 0;
    HANDLE snapshot;
    PROCESSENTRY32W entry;

    if (GetSystemTimes (&idle_value, &kernel_value, &user_value))
    {
        idle = filetime_value (idle_value);
        total = filetime_value (kernel_value) + filetime_value (user_value);

        if (previous_total > 0 && total > previous_total &&
            idle >= previous_idle)
            total_delta = (total - previous_total) - (idle - previous_idle);

        previous_total = total;
        previous_idle = idle;
    }

    gtk_list_store_clear (store);

    snapshot = CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0);

    if (snapshot != INVALID_HANDLE_VALUE)
    {
        entry.dwSize = sizeof entry;

        if (Process32FirstW (snapshot, &entry))
        {
            do
            {
                DWORD pid = entry.th32ProcessID;
                ULONGLONG process_time = 0;
                guint64 memory_kib = 0;
                double cpu = 0.0;
                gchar *name;

                /* PID 0 is the idle "process".  It has no memory and no
                 * windows, only a name. */
                if (pid == 0)
                    continue;

                name = process_name (pid, entry.szExeFile);

                HANDLE process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION |
                                              PROCESS_VM_READ, FALSE, pid);

                if (process)
                {
                    FILETIME created, exited, kernel, user;
                    PROCESS_MEMORY_COUNTERS counters;

                    if (GetProcessTimes (process, &created, &exited,
                                         &kernel, &user))
                        process_time = filetime_value (kernel) +
                                       filetime_value (user);

                    if (GetProcessMemoryInfo (process, &counters,
                                              sizeof counters))
                    {
                        /* 64-bit: a process above 4 GiB must not wrap. */
                        memory_kib = (guint64) (counters.WorkingSetSize / 1024);
                        memory_sum += counters.WorkingSetSize;
                    }

                    CloseHandle (process);
                }

                current_times[pid] = process_time;

                if (total_delta > 0)
                {
                    std::map<DWORD, ULONGLONG>::const_iterator before =
                        previous_times.find (pid);

                    if (before != previous_times.end () &&
                        process_time >= before->second)
                        cpu = 100.0 * (double) (process_time - before->second) /
                              (double) total_delta;
                }

                if (cpu < 0.0)
                    cpu = 0.0;
                if (cpu > 100.0)
                    cpu = 100.0;

                GtkTreeIter iter;
                gtk_list_store_append (store, &iter);
                gtk_list_store_set (store, &iter,
                                    COL_NAME, name,
                                    COL_PID, (guint) pid,
                                    COL_MEMORY_KIB, memory_kib,
                                    COL_CPU, cpu,
                                    -1);
                g_free (name);
                shown++;
            }
            while (Process32NextW (snapshot, &entry));
        }

        CloseHandle (snapshot);
    }

    previous_times.swap (current_times);

    /* Put the selection back on the same process; row order can change. */
    if (keep_pid != 0)
    {
        GtkTreeIter iter;
        gboolean valid = gtk_tree_model_get_iter_first (GTK_TREE_MODEL (store),
                                                       &iter);

        while (valid)
        {
            guint pid = 0;

            gtk_tree_model_get (GTK_TREE_MODEL (store), &iter,
                                COL_PID, &pid, -1);

            if (pid == keep_pid)
            {
                GtkTreeSelection *selection =
                    gtk_tree_view_get_selection (GTK_TREE_VIEW (tree));

                gtk_tree_selection_select_iter (selection, &iter);
                break;
            }

            valid = gtk_tree_model_iter_next (GTK_TREE_MODEL (store), &iter);
        }
    }

    gchar *memory_text = win_format_size (memory_sum);
    gchar *text = g_strdup_printf ("%d process%s. %s in use.",
                                   shown, shown == 1 ? "" : "es",
                                   memory_text);
    gtk_label_set_text (GTK_LABEL (status_label), text);
    g_free (text);
    g_free (memory_text);
}

static void on_end_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    GtkTreeSelection *selection = gtk_tree_view_get_selection (
        GTK_TREE_VIEW (tree));
    GtkTreeModel *model;
    GtkTreeIter iter;

    if (!gtk_tree_selection_get_selected (selection, &model, &iter))
    {
        gtk_label_set_text (GTK_LABEL (status_label),
                            "Select a process first.");
        return;
    }

    gchar *name = NULL;
    guint pid = 0;

    gtk_tree_model_get (model, &iter,
                        COL_NAME, &name,
                        COL_PID, &pid,
                        -1);

    if (pid <= 4 || pid == GetCurrentProcessId ())
    {
        gchar *text = g_strdup_printf (
            "\"%s\" is a system process and cannot be ended here.", name);
        gtk_label_set_text (GTK_LABEL (status_label), text);
        g_free (text);
        g_free (name);
        return;
    }

    GtkWidget *dialog = gtk_message_dialog_new (
        GTK_WINDOW (window),
        (GtkDialogFlags) (GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        GTK_MESSAGE_QUESTION, GTK_BUTTONS_NONE,
        "End \"%s\" (PID %u)?", name, pid);

    gtk_dialog_add_buttons (GTK_DIALOG (dialog),
                            "Cancel", GTK_RESPONSE_CANCEL,
                            "End Task", GTK_RESPONSE_OK, NULL);
    gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_CANCEL);

    gint response = gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);

    if (response != GTK_RESPONSE_OK)
    {
        g_free (name);
        return;
    }

    gboolean ended = end_process (pid);

    /* Update the list first: refresh_list() writes the process count into
     * the status label and would wipe the result message. */
    refresh_list ();

    if (ended)
    {
        gchar *text = g_strdup_printf ("Ended \"%s\" (PID %u).", name, pid);
        gtk_label_set_text (GTK_LABEL (status_label), text);
        g_free (text);
    }
    else
    {
        gchar *text = g_strdup_printf (
            "\"%s\" (PID %u) could not be ended.  It may need administrator "
            "rights.", name, pid);
        gtk_label_set_text (GTK_LABEL (status_label), text);
        g_free (text);
    }

    g_free (name);
}

/* row-activated passes the view, the path and the column.  Ending the task
 * rebuilds the whole list, which must not happen inside that signal, so the
 * work waits for the next idle moment. */
static gboolean end_selected_when_idle (gpointer data)
{
    (void) data;

    on_end_clicked (NULL, NULL);
    return G_SOURCE_REMOVE;
}

static void on_row_activated (GtkTreeView *view, GtkTreePath *path,
                              GtkTreeViewColumn *column, gpointer data)
{
    (void) view;
    (void) path;
    (void) column;
    (void) data;

    g_idle_add (end_selected_when_idle, NULL);
}

/* New Task asks for a program name and starts it through the shell, like the
 * Run box: a full path, a name on PATH, a folder, a document or a URL all
 * work. */
static void on_new_task_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    GtkWidget *dialog = gtk_dialog_new_with_buttons (
        "New Task",
        GTK_WINDOW (window),
        (GtkDialogFlags) (GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Run", GTK_RESPONSE_OK,
        NULL);

    gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_OK);

    GtkWidget *content = gtk_dialog_get_content_area (GTK_DIALOG (dialog));
    gtk_container_set_border_width (GTK_CONTAINER (content), 8);

    GtkWidget *label = gtk_label_new (
        "Type the name of a program, a folder, a document or a web address:");
    gtk_label_set_xalign (GTK_LABEL (label), 0.0f);
    gtk_box_pack_start (GTK_BOX (content), label, FALSE, FALSE, 6);

    GtkWidget *entry = gtk_entry_new ();
    gtk_entry_set_activates_default (GTK_ENTRY (entry), TRUE);
    gtk_entry_set_placeholder_text (GTK_ENTRY (entry), "notepad.exe");
    gtk_box_pack_start (GTK_BOX (content), entry, FALSE, FALSE, 6);

    gtk_widget_show_all (dialog);

    gchar *failure = NULL;

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        const gchar *typed = gtk_entry_get_text (GTK_ENTRY (entry));

        if (typed != NULL && *typed != '\0')
        {
            wchar_t *wide = win_utf8_to_wide (typed);

            if (wide == NULL)
                failure = g_strdup_printf ("Could not start \"%s\".", typed);
            else
            {
                HINSTANCE result = ShellExecuteW (NULL, L"open", wide, NULL,
                                                  NULL, SW_SHOWNORMAL);
                g_free (wide);

                if ((INT_PTR) result <= 32)
                    failure = g_strdup_printf ("Could not start \"%s\".",
                                               typed);
            }
        }
    }

    gtk_widget_destroy (dialog);

    /* The message goes in after the refresh, or the process count would
     * replace it. */
    refresh_list ();

    if (failure != NULL)
    {
        gtk_label_set_text (GTK_LABEL (status_label), failure);
        g_free (failure);
    }
}

static void on_refresh_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    refresh_list ();
}

static gboolean on_refresh_timer (gpointer data)
{
    (void) data;

    if (gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (auto_check)))
        refresh_list ();

    return G_SOURCE_CONTINUE;
}

static void on_auto_toggled (GtkToggleButton *button, gpointer data)
{
    (void) data;

    if (gtk_toggle_button_get_active (button))
        refresh_list ();
}

/* The memory and CPU columns show a number the reader can use, but sort on
 * the raw value in the model, so 900 KB does not sort above 2 MB. */
static void memory_cell_data (GtkTreeViewColumn *column, GtkCellRenderer *cell,
                              GtkTreeModel *model, GtkTreeIter *iter,
                              gpointer data)
{
    (void) column;
    (void) data;

    guint64 kib = 0;

    gtk_tree_model_get (model, iter, COL_MEMORY_KIB, &kib, -1);

    gchar *text = win_format_size (kib * 1024);
    g_object_set (cell, "text", text, NULL);
    g_free (text);
}

static void cpu_cell_data (GtkTreeViewColumn *column, GtkCellRenderer *cell,
                           GtkTreeModel *model, GtkTreeIter *iter,
                           gpointer data)
{
    (void) column;
    (void) data;

    double cpu = 0.0;

    gtk_tree_model_get (model, iter, COL_CPU, &cpu, -1);

    gchar *text = g_strdup_printf ("%.1f %%", cpu);
    g_object_set (cell, "text", text, NULL);
    g_free (text);
}

int main (int argc, char *argv[])
{
    gtk_init (&argc, &argv);

    gtkui_themes_ensure ();
    gtk_load_default_css ();

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Task Manager");
    gtk_window_set_default_size (GTK_WINDOW (window), 620, 440);
    gtk_window_set_position (GTK_WINDOW (window), GTK_WIN_POS_CENTER);
    g_signal_connect (window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

    GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width (GTK_CONTAINER (outer), 10);
    gtk_container_add (GTK_CONTAINER (window), outer);

    GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
    gtk_widget_set_vexpand (scroll, TRUE);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroll),
                                         GTK_SHADOW_IN);
    gtk_box_pack_start (GTK_BOX (outer), scroll, TRUE, TRUE, 0);

    store = gtk_list_store_new (COL_COUNT,
                                G_TYPE_STRING,  /* name */
                                G_TYPE_UINT,    /* pid */
                                G_TYPE_UINT64,  /* memory in KiB */
                                G_TYPE_DOUBLE); /* cpu share */

    tree = gtk_tree_view_new_with_model (GTK_TREE_MODEL (store));
    gtk_tree_view_set_headers_clickable (GTK_TREE_VIEW (tree), TRUE);
    gtk_tree_view_set_rules_hint (GTK_TREE_VIEW (tree), TRUE);
    gtk_container_add (GTK_CONTAINER (scroll), tree);

    GtkTreeViewColumn *column;
    GtkCellRenderer *renderer;

    column = gtk_tree_view_column_new_with_attributes (
        "Process", gtk_cell_renderer_text_new (), "text", COL_NAME, NULL);
    gtk_tree_view_column_set_sort_column_id (column, COL_NAME);
    gtk_tree_view_column_set_expand (column, TRUE);
    gtk_tree_view_append_column (GTK_TREE_VIEW (tree), column);

    column = gtk_tree_view_column_new_with_attributes (
        "PID", gtk_cell_renderer_text_new (), "text", COL_PID, NULL);
    gtk_tree_view_column_set_sort_column_id (column, COL_PID);
    gtk_tree_view_append_column (GTK_TREE_VIEW (tree), column);

    renderer = gtk_cell_renderer_text_new ();
    g_object_set (renderer, "xalign", 1.0, NULL);
    column = gtk_tree_view_column_new ();
    gtk_tree_view_column_set_title (column, "Memory");
    gtk_tree_view_column_pack_start (column, renderer, TRUE);
    gtk_tree_view_column_set_cell_data_func (column, renderer,
                                             memory_cell_data, NULL, NULL);
    gtk_tree_view_column_set_sort_column_id (column, COL_MEMORY_KIB);
    gtk_tree_view_column_set_alignment (column, 1.0f);
    gtk_tree_view_append_column (GTK_TREE_VIEW (tree), column);

    renderer = gtk_cell_renderer_text_new ();
    g_object_set (renderer, "xalign", 1.0, NULL);
    column = gtk_tree_view_column_new ();
    gtk_tree_view_column_set_title (column, "CPU");
    gtk_tree_view_column_pack_start (column, renderer, TRUE);
    gtk_tree_view_column_set_cell_data_func (column, renderer,
                                             cpu_cell_data, NULL, NULL);
    gtk_tree_view_column_set_sort_column_id (column, COL_CPU);
    gtk_tree_view_column_set_alignment (column, 1.0f);
    gtk_tree_view_append_column (GTK_TREE_VIEW (tree), column);

    gtk_tree_sortable_set_sort_column_id (GTK_TREE_SORTABLE (store), COL_NAME,
                                          GTK_SORT_ASCENDING);

    /* Double-clicking a row is the fast way to End Task.  row-activated has
     * its own signature; the actual ending waits for an idle callback, so the
     * list is never cleared while GTK is still emitting the signal. */
    g_signal_connect (tree, "row-activated",
                      G_CALLBACK (on_row_activated), NULL);

    status_label = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (status_label), 0.0f);
    gtk_label_set_ellipsize (GTK_LABEL (status_label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start (GTK_BOX (outer), status_label, FALSE, FALSE, 0);

    GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start (GTK_BOX (outer), buttons, FALSE, FALSE, 0);

    GtkWidget *end_button = gtk_button_new_with_label ("End Task");
    gtk_style_context_add_class (gtk_widget_get_style_context (end_button),
                                 "destructive-action");
    g_signal_connect (end_button, "clicked", G_CALLBACK (on_end_clicked), NULL);
    gtk_box_pack_start (GTK_BOX (buttons), end_button, FALSE, FALSE, 0);

    GtkWidget *new_button = gtk_button_new_with_label ("New Task");
    g_signal_connect (new_button, "clicked",
                      G_CALLBACK (on_new_task_clicked), NULL);
    gtk_box_pack_start (GTK_BOX (buttons), new_button, FALSE, FALSE, 0);

    GtkWidget *refresh_button = gtk_button_new_with_label ("Refresh");
    g_signal_connect (refresh_button, "clicked",
                      G_CALLBACK (on_refresh_clicked), NULL);
    gtk_box_pack_end (GTK_BOX (buttons), refresh_button, FALSE, FALSE, 0);

    auto_check = gtk_check_button_new_with_label ("Auto refresh");
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (auto_check), TRUE);
    g_signal_connect (auto_check, "toggled",
                      G_CALLBACK (on_auto_toggled), NULL);
    gtk_box_pack_end (GTK_BOX (buttons), auto_check, FALSE, FALSE, 0);

    refresh_list ();
    g_timeout_add (2000, on_refresh_timer, NULL);

    gtk_widget_show_all (window);
    gtk_main ();

    return 0;
}
