/*
 * run - the Windows 95 Run box as a program of its own.
 *
 * The taskbar has the same box inside its Start menu.  This program is for
 * everyone who wants Run on the desktop, in the Start menu folder, or on a
 * keyboard shortcut.  It takes a whole command line: CreateProcessW gets the
 * text unchanged and splits program and arguments itself.  Anything that is
 * not a program (a folder, a document, a URL) fails there and goes to
 * ShellExecute instead.
 */
#include "winutil.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <windows.h>
#include <shellapi.h>

#include <vector>

static GtkWidget *window = NULL;
static GtkWidget *entry = NULL;

static void
show_run_error (const gchar *command, DWORD error)
{
    wchar_t *message = NULL;
    FormatMessageW (FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                        FORMAT_MESSAGE_IGNORE_INSERTS,
                    NULL, error, 0, (LPWSTR) &message, 0, NULL);

    gchar *reason = message ? win_wide_to_utf8 (message) : NULL;
    gchar *detail = g_strdup_printf (
        "Windows cannot find \"%s\".\n\n%s",
        command,
        reason && *reason ? reason
                          : "Make sure you typed the name correctly, and then try again.");

    GtkWidget *dialog = gtk_message_dialog_new (
        GTK_WINDOW (window), GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
        "%s", detail);
    gtk_window_set_title (GTK_WINDOW (dialog), "Run");
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);

    g_free (detail);
    g_free (reason);
    if (message) LocalFree (message);
}

/* Returns TRUE when the window may close: the program started, or the box was
 * empty.  Returns FALSE on a failure, so the caller keeps the box open. */
static gboolean
run_command (const gchar *command)
{
    gchar *trimmed = g_strdup (command ? command : "");
    g_strstrip (trimmed);
    if (!*trimmed)
    {
        g_free (trimmed);
        return TRUE;
    }

    wchar_t *wide = win_utf8_to_wide (trimmed);
    if (!wide)
    {
        g_free (trimmed);
        return TRUE;
    }

    std::vector<wchar_t> line (wide, wide + wcslen (wide) + 1);
    STARTUPINFOW startup;
    ZeroMemory (&startup, sizeof startup);
    startup.cb = sizeof startup;
    PROCESS_INFORMATION process;
    ZeroMemory (&process, sizeof process);

    if (CreateProcessW (NULL, line.data (), NULL, NULL, FALSE, 0, NULL, NULL,
                        &startup, &process))
    {
        CloseHandle (process.hThread);
        CloseHandle (process.hProcess);
        g_free (wide);
        g_free (trimmed);
        return TRUE;
    }

    HINSTANCE result = ShellExecuteW (NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
    g_free (wide);

    gboolean started = TRUE;
    if ((INT_PTR) result <= 32)
    {
        DWORD error = (DWORD) (INT_PTR) result;
        if (error == 0)
            error = GetLastError ();
        show_run_error (trimmed, error);
        started = FALSE;
    }

    g_free (trimmed);
    return started;
}

static void
on_browse_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    gchar *filename = win_file_dialog_open (
        "Browse",
        "Programs|*.exe;*.com;*.bat;*.cmd\n"
        "All files|*.*",
        NULL);

    if (filename)
    {
        gtk_entry_set_text (GTK_ENTRY (entry), filename);
        gtk_editable_set_position (GTK_EDITABLE (entry), -1);
        g_free (filename);
    }
}

static void
on_ok_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    gchar *command = g_strdup (gtk_entry_get_text (GTK_ENTRY (entry)));

    /* Run first, close after.  A failure dialog needs the window alive as its
     * parent, and the box must stay open so the user can correct the name. */
    if (run_command (command))
        gtk_widget_destroy (window);

    g_free (command);
}

static void
on_cancel_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;
    gtk_widget_destroy (window);
}

static void
on_destroy (GtkWidget *widget, gpointer data)
{
    (void) widget;
    (void) data;
    gtk_main_quit ();
}

int
main (int argc, char **argv)
{
    /* A command on the command line fills the box, so "run.exe notepad" works
     * from a shortcut or from another program. */
    gchar *start_text = (argc > 1 && argv[1] && argv[1][0])
                        ? g_strdup (argv[1]) : NULL;

    win_use_executable_dir ();
    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Run");
    gtk_window_set_resizable (GTK_WINDOW (window), FALSE);
    gtk_window_set_position (GTK_WINDOW (window), GTK_WIN_POS_CENTER);
    gtk_window_set_default_size (GTK_WINDOW (window), 420, -1);
    g_signal_connect (window, "destroy", G_CALLBACK (on_destroy), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width (GTK_CONTAINER (vbox), 12);
    gtk_container_add (GTK_CONTAINER (window), vbox);

    GtkWidget *label = gtk_label_new (
        "Type the name of a program, folder, document, or Internet resource, "
        "and Windows will open it for you.");
    gtk_label_set_line_wrap (GTK_LABEL (label), TRUE);
    gtk_label_set_max_width_chars (GTK_LABEL (label), 52);
    gtk_widget_set_halign (label, GTK_ALIGN_START);
    gtk_box_pack_start (GTK_BOX (vbox), label, FALSE, FALSE, 0);

    GtkWidget *row = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *open_label = gtk_label_new_with_mnemonic ("_Open:");
    entry = gtk_entry_new ();
    gtk_entry_set_activates_default (GTK_ENTRY (entry), TRUE);
    gtk_widget_set_size_request (entry, 280, -1);
    GtkWidget *browse = gtk_button_new_with_label ("Browse...");
    gtk_label_set_mnemonic_widget (GTK_LABEL (open_label), entry);
    gtk_box_pack_start (GTK_BOX (row), open_label, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (row), entry, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (row), browse, FALSE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), row, FALSE, FALSE, 0);

    GtkWidget *buttons = gtk_button_box_new (GTK_ORIENTATION_HORIZONTAL);
    gtk_button_box_set_layout (GTK_BUTTON_BOX (buttons), GTK_BUTTONBOX_END);
    gtk_box_set_spacing (GTK_BOX (buttons), 6);
    GtkWidget *ok = gtk_button_new_with_label ("OK");
    GtkWidget *cancel = gtk_button_new_with_label ("Cancel");
    gtk_widget_set_can_default (ok, TRUE);
    gtk_container_add (GTK_CONTAINER (buttons), cancel);
    gtk_container_add (GTK_CONTAINER (buttons), ok);
    gtk_box_pack_start (GTK_BOX (vbox), buttons, FALSE, FALSE, 0);

    g_signal_connect (browse, "clicked", G_CALLBACK (on_browse_clicked), NULL);
    g_signal_connect (ok, "clicked", G_CALLBACK (on_ok_clicked), NULL);
    g_signal_connect (cancel, "clicked", G_CALLBACK (on_cancel_clicked), NULL);

    if (start_text)
    {
        gtk_entry_set_text (GTK_ENTRY (entry), start_text);
        gtk_editable_set_position (GTK_EDITABLE (entry), -1);
        g_free (start_text);
    }

    gtk_widget_grab_default (ok);
    gtk_widget_show_all (window);
    gtk_widget_grab_focus (entry);
    gtk_main ();

    return 0;
}
