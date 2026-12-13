/*
 * theme - the Theme Switcher.
 *
 * Every folder in C:\Cabshell\themes is a theme.  Picking one copies its files
 * over C:\Cabshell\themes\current, which is the folder every other program
 * reads its gtk.css from.  Running programs notice the new copy within a
 * couple of seconds and restyle themselves.
 */
#include "winutil.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <string>
#include <vector>
#include <algorithm>

static GtkWidget *window = NULL;
static GtkWidget *theme_list = NULL;
static GtkWidget *status_label = NULL;
static GtkWidget *apply_button = NULL;
static GtkWidget *active_label = NULL;

static std::vector<std::string> themes;
static std::string selected;

static void set_status (const char *text)
{
    gtk_label_set_text (GTK_LABEL (status_label), text ? text : "");
}

/* Folder names below C:\Cabshell\themes, without "current" and hidden
 * entries.  Sorted so the list is stable between runs. */
static void scan_themes (void)
{
    themes.clear ();

    gchar *root = gtkui_theme_root ();
    GDir *dir = g_dir_open (root, 0, NULL);
    const gchar *name;

    while (dir && (name = g_dir_read_name (dir)) != NULL)
    {
        /* "assets" holds the pictures for gtk.css, not a theme. */
        if (name[0] == '.' || g_strcmp0 (name, "current") == 0 ||
            g_strcmp0 (name, "assets") == 0)
            continue;

        gchar *path = g_build_filename (root, name, NULL);
        if (g_file_test (path, G_FILE_TEST_IS_DIR))
            themes.push_back (name);
        g_free (path);
    }

    if (dir)
        g_dir_close (dir);
    g_free (root);

    std::sort (themes.begin (), themes.end ());
}

static void on_row_activated (GtkListBox *list, GtkListBoxRow *row, gpointer data)
{
    (void) list;
    (void) data;

    if (!row)
        return;

    int index = gtk_list_box_row_get_index (row);
    if (index < 0 || index >= (int) themes.size ())
        return;

    selected = themes[(size_t) index];
    gtk_widget_set_sensitive (apply_button, TRUE);
}

static void refresh_list (void)
{
    GList *children = gtk_container_get_children (GTK_CONTAINER (theme_list));
    for (GList *item = children; item; item = item->next)
        gtk_widget_destroy (GTK_WIDGET (item->data));
    g_list_free (children);

    gchar *active = gtkui_active_theme_name ();

    for (size_t i = 0; i < themes.size (); i++)
    {
        GtkWidget *row = gtk_list_box_row_new ();
        GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 12);
        GtkWidget *label = gtk_label_new (themes[i].c_str ());
        gtk_label_set_xalign (GTK_LABEL (label), 0.0f);

        gtk_box_pack_start (GTK_BOX (box), label, TRUE, TRUE, 0);

        if (g_strcmp0 (themes[i].c_str (), active) == 0)
        {
            GtkWidget *mark = gtk_label_new ("Active");
            gtk_style_context_add_class (gtk_widget_get_style_context (mark),
                                         "dim-label");
            gtk_box_pack_start (GTK_BOX (box), mark, FALSE, FALSE, 0);
        }

        gtk_widget_set_margin_start (box, 10);
        gtk_widget_set_margin_end (box, 10);
        gtk_widget_set_margin_top (box, 8);
        gtk_widget_set_margin_bottom (box, 8);

        gtk_container_add (GTK_CONTAINER (row), box);
        gtk_list_box_insert (GTK_LIST_BOX (theme_list), row, -1);
    }

    gtk_widget_show_all (theme_list);

    gchar *text = g_strdup_printf ("Active theme: %s", active);
    gtk_label_set_text (GTK_LABEL (active_label), text);
    g_free (text);
    g_free (active);

    /* Keep the active theme selected when it is still in the list.
     * Otherwise select the first entry. */
    gchar *active_again = gtkui_active_theme_name ();
    selected.clear ();
    for (size_t i = 0; i < themes.size (); i++)
    {
        if (themes[i] == active_again)
        {
            selected = themes[i];
            gtk_list_box_select_row (
                GTK_LIST_BOX (theme_list),
                gtk_list_box_get_row_at_index (GTK_LIST_BOX (theme_list), (int) i));
            break;
        }
    }
    g_free (active_again);

    if (selected.empty () && !themes.empty ())
        selected = themes.front ();

    gtk_widget_set_sensitive (apply_button, !selected.empty ());
}

static void apply_selected (void)
{
    if (selected.empty ())
    {
        set_status ("Choose a theme first.");
        return;
    }

    if (!gtkui_theme_apply (selected.c_str ()))
    {
        set_status ("Could not copy the theme to C:\\Cabshell\\themes\\current.");
        return;
    }

    gtkui_themes_reload ();

    gchar *text = g_strdup_printf (
        "\"%s\" is now the active theme. Open windows restyle within a couple "
        "of seconds.", selected.c_str ());
    set_status (text);
    g_free (text);

    refresh_list ();
}

static void on_apply_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;
    apply_selected ();
}

static void on_refresh_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    scan_themes ();
    refresh_list ();

    if (themes.empty ())
        set_status ("No themes found in C:\\Cabshell\\themes.");
    else
        set_status ("Theme list refreshed.");
}

static void on_open_folder_clicked (GtkButton *button, gpointer data)
{
    (void) button;
    (void) data;

    gchar *root = gtkui_theme_root ();
    win_open_path (root);
    g_free (root);
}

int main (int argc, char *argv[])
{
    gtk_init (&argc, &argv);

    gtkui_themes_ensure ();
    gtk_load_default_css ();

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Themes");
    gtk_window_set_default_size (GTK_WINDOW (window), 520, 420);
    gtk_window_set_position (GTK_WINDOW (window), GTK_WIN_POS_CENTER);
    g_signal_connect (window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

    GtkWidget *outer = gtk_box_new (GTK_ORIENTATION_VERTICAL, 10);
    gtk_container_set_border_width (GTK_CONTAINER (outer), 12);
    gtk_container_add (GTK_CONTAINER (window), outer);

    GtkWidget *heading = gtk_label_new ("Choose a theme");
    gtk_label_set_xalign (GTK_LABEL (heading), 0.0f);
    gtk_style_context_add_class (gtk_widget_get_style_context (heading),
                                 "title-2");
    gtk_box_pack_start (GTK_BOX (outer), heading, FALSE, FALSE, 0);

    active_label = gtk_label_new ("Active theme: 11 Fusion");
    gtk_label_set_xalign (GTK_LABEL (active_label), 0.0f);
    gtk_style_context_add_class (gtk_widget_get_style_context (active_label),
                                 "dim-label");
    gtk_box_pack_start (GTK_BOX (outer), active_label, FALSE, FALSE, 0);

    GtkWidget *folder_hint = gtk_label_new (
        "Themes live in C:\\Cabshell\\themes - one folder per style.");
    gtk_label_set_xalign (GTK_LABEL (folder_hint), 0.0f);
    gtk_label_set_line_wrap (GTK_LABEL (folder_hint), TRUE);
    gtk_style_context_add_class (gtk_widget_get_style_context (folder_hint),
                                 "dim-label");
    gtk_box_pack_start (GTK_BOX (outer), folder_hint, FALSE, FALSE, 0);

    GtkWidget *scroll = gtk_scrolled_window_new (NULL, NULL);
    gtk_widget_set_vexpand (scroll, TRUE);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroll),
                                         GTK_SHADOW_IN);
    gtk_box_pack_start (GTK_BOX (outer), scroll, TRUE, TRUE, 0);

    theme_list = gtk_list_box_new ();
    gtk_list_box_set_activate_on_single_click (GTK_LIST_BOX (theme_list), FALSE);
    gtk_container_add (GTK_CONTAINER (scroll), theme_list);
    g_signal_connect (theme_list, "row-activated",
                      G_CALLBACK (on_row_activated), NULL);
    g_signal_connect (theme_list, "row-selected",
                      G_CALLBACK (on_row_activated), NULL);

    GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 8);
    gtk_box_pack_start (GTK_BOX (outer), buttons, FALSE, FALSE, 0);

    GtkWidget *open_button = gtk_button_new_with_label ("Open Themes Folder");
    g_signal_connect (open_button, "clicked",
                      G_CALLBACK (on_open_folder_clicked), NULL);
    gtk_box_pack_start (GTK_BOX (buttons), open_button, FALSE, FALSE, 0);

    GtkWidget *refresh_button = gtk_button_new_with_label ("Refresh");
    g_signal_connect (refresh_button, "clicked",
                      G_CALLBACK (on_refresh_clicked), NULL);
    gtk_box_pack_end (GTK_BOX (buttons), refresh_button, FALSE, FALSE, 0);

    apply_button = gtk_button_new_with_label ("Apply Theme");
    gtk_style_context_add_class (gtk_widget_get_style_context (apply_button),
                                 "suggested-action");
    g_signal_connect (apply_button, "clicked",
                      G_CALLBACK (on_apply_clicked), NULL);
    gtk_box_pack_end (GTK_BOX (buttons), apply_button, FALSE, FALSE, 0);

    status_label = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (status_label), 0.0f);
    gtk_label_set_line_wrap (GTK_LABEL (status_label), TRUE);
    gtk_box_pack_start (GTK_BOX (outer), status_label, FALSE, FALSE, 0);

    scan_themes ();
    refresh_list ();

    if (themes.empty ())
        set_status ("No themes found in C:\\Cabshell\\themes.");

    gtk_widget_show_all (window);
    gtk_main ();

    return 0;
}
