#include "splash.h"
#include "gtkui.h"
#include "winutil.h"

#include <stdio.h>

namespace
{

struct SplashScreen
{
    GtkWidget *window;
    GtkWidget *progress_bar;
    GtkWidget *status_label;
    GtkWidget *close_button;
    GString *log;
    const SplashComponent *components;
    int component_count;
    int stage;
    int launched;
    int failed;
};

gboolean quit_main (gpointer)
{
    gtk_main_quit ();
    return G_SOURCE_REMOVE;
}

void on_close_clicked (GtkWidget *widget, gpointer data)
{
    (void) widget;
    (void) data;
    gtk_main_quit ();
}

/* What the loader tried, in the order it tried it.  Written next to
 * splash.exe only when something went wrong, so a window that closes without
 * starting anything is never the only clue. */
void write_log (SplashScreen *splash)
{
    gchar *exe_dir = win_executable_dir ();
    gchar *path    = g_build_filename (exe_dir, "splash-log.txt", NULL);

    g_file_set_contents (path, splash->log->str, (gssize) splash->log->len, NULL);

    g_free (path);
    g_free (exe_dir);
}

void launch_component (const SplashComponent *component, SplashScreen *splash,
                       double progress)
{
    char status_text[512];

    snprintf (status_text, sizeof (status_text), "Loading %s...", component->label);
    gtk_label_set_text (GTK_LABEL (splash->status_label), status_text);
    gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (splash->progress_bar), progress);

    /* Let the label and the bar paint before the next program starts. */
    while (gtk_events_pending ())
        gtk_main_iteration ();

    gchar *exe_dir = win_executable_dir ();
    gchar *path    = g_build_filename (exe_dir, component->executable, NULL);

    if (!g_file_test (path, G_FILE_TEST_EXISTS))
    {
        /* An optional component that is simply not installed (there is no
         * source for autostart_loader.exe in this tree) is not a failure. */
        g_string_append_printf (splash->log, "%s: not found (%s), skipped\n",
                                component->executable, path);
    }
    else if (win_launch_next_to_exe (component->executable))
    {
        g_string_append_printf (splash->log, "%s: started (%s)\n",
                                component->executable, path);
        splash->launched++;
    }
    else
    {
        DWORD error = GetLastError ();

        g_string_append_printf (splash->log, "%s: FAILED, Win32 error %lu (%s)\n",
                                component->executable, (unsigned long) error, path);
        splash->failed++;

        snprintf (status_text, sizeof (status_text),
                  "Could not start %s (error %lu)", component->label,
                  (unsigned long) error);
        gtk_label_set_text (GTK_LABEL (splash->status_label), status_text);
    }

    g_free (path);
    g_free (exe_dir);
}

gboolean finish (gpointer data)
{
    SplashScreen *splash = static_cast<SplashScreen *> (data);

    if (splash->failed > 0 || splash->launched == 0)
    {
        gchar *exe_dir  = win_executable_dir ();
        gchar *log_path = g_build_filename (exe_dir, "splash-log.txt", NULL);
        char   status_text[512];

        write_log (splash);

        if (splash->launched == 0)
            snprintf (status_text, sizeof (status_text),
                      "Nothing was started.  splash-log.txt next to splash.exe "
                      "lists what was looked for in %s.",
                      exe_dir);
        else
            snprintf (status_text, sizeof (status_text),
                      "Some components could not be started.  The details are "
                      "in splash-log.txt next to splash.exe.");

        gtk_label_set_text (GTK_LABEL (splash->status_label), status_text);
        gtk_widget_show (splash->close_button);

        g_free (log_path);
        g_free (exe_dir);

        return G_SOURCE_REMOVE;
    }

    gtk_label_set_text (GTK_LABEL (splash->status_label),
                        "System loaded successfully!");
    g_timeout_add (500, quit_main, NULL);
    return G_SOURCE_REMOVE;
}

gboolean update_progress_bar (gpointer data)
{
    SplashScreen *splash = static_cast<SplashScreen *> (data);

    if (splash->stage >= splash->component_count)
    {
        g_timeout_add (1000, finish, splash);
        return G_SOURCE_REMOVE;
    }

    double progress = (double) (splash->stage + 1) / (double) splash->component_count;
    launch_component (&splash->components[splash->stage], splash, progress);
    splash->stage++;

    return G_SOURCE_CONTINUE;
}

} // namespace

int splash_run (const char *title, const SplashComponent *components,
                int component_count, guint delay_ms)
{
    if (!components || component_count <= 0)
        return 1;

    gtk_load_default_css ();

    SplashScreen splash = {};
    splash.components = components;
    splash.component_count = component_count;
    splash.log = g_string_new ("System Loader\n");

    splash.window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (splash.window), title ? title : "System Loader");
    gtk_window_set_default_size (GTK_WINDOW (splash.window), 400, 200);
    gtk_window_set_position (GTK_WINDOW (splash.window), GTK_WIN_POS_CENTER);
    gtk_window_set_decorated (GTK_WINDOW (splash.window), FALSE);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_add (GTK_CONTAINER (splash.window), vbox);
    gtk_container_set_border_width (GTK_CONTAINER (vbox), 20);

    GtkWidget *title_label = gtk_label_new ("System Component Loader");
    PangoAttrList *attr_list = pango_attr_list_new ();
    pango_attr_list_insert (attr_list, pango_attr_weight_new (PANGO_WEIGHT_BOLD));
    gtk_label_set_attributes (GTK_LABEL (title_label), attr_list);
    pango_attr_list_unref (attr_list);
    gtk_box_pack_start (GTK_BOX (vbox), title_label, FALSE, FALSE, 0);

    splash.progress_bar = gtk_progress_bar_new ();
    gtk_progress_bar_set_fraction (GTK_PROGRESS_BAR (splash.progress_bar), 0.0);
    gtk_box_pack_start (GTK_BOX (vbox), splash.progress_bar, FALSE, FALSE, 0);

    splash.status_label = gtk_label_new ("Initializing...");
    gtk_label_set_line_wrap (GTK_LABEL (splash.status_label), TRUE);
    gtk_label_set_max_width_chars (GTK_LABEL (splash.status_label), 48);
    gtk_box_pack_start (GTK_BOX (vbox), splash.status_label, FALSE, FALSE, 0);

    /* Only shown when something went wrong: the window has no title bar, so
     * there has to be a visible way out of it. */
    splash.close_button = gtk_button_new_with_label ("Close");
    gtk_widget_set_halign (splash.close_button, GTK_ALIGN_CENTER);
    g_signal_connect (splash.close_button, "clicked",
                      G_CALLBACK (on_close_clicked), NULL);
    gtk_box_pack_start (GTK_BOX (vbox), splash.close_button, FALSE, FALSE, 0);

    gtk_widget_show_all (splash.window);
    gtk_widget_hide (splash.close_button);

    if (delay_ms > 0)
        g_timeout_add (delay_ms, update_progress_bar, &splash);
    else
        g_idle_add (update_progress_bar, &splash);

    gtk_main ();

    g_string_free (splash.log, TRUE);
    return 0;
}
