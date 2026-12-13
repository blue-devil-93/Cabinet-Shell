#include "gtkui.h"
#include "winutil.h"

#include <glib/gstdio.h>
#include <string.h>

#define THEME_DEFAULT_NAME "11 Fusion"

/* A CSS file that is really there and not an empty leftover. */
static gboolean theme_css_ready (const gchar *path)
{
    GStatBuf info = {0};

    return path && *path && g_stat (path, &info) == 0 && info.st_size > 0;
}

/* --- Theme folders ---------------------------------------------------- */

gchar *gtkui_theme_root (void)
{
    return g_strdup (GTKUI_THEMES_DIR);
}

gchar *gtkui_theme_current_dir (void)
{
    return g_build_filename (GTKUI_THEMES_DIR, "current", NULL);
}

gchar *gtkui_theme_file (const char *file_name)
{
    if (!file_name || !*file_name)
        return NULL;

    gchar *current = gtkui_theme_current_dir ();
    gchar *path = g_build_filename (current, file_name, NULL);
    g_free (current);

    if (!g_file_test (path, G_FILE_TEST_IS_REGULAR))
    {
        g_free (path);
        return NULL;
    }

    return path;
}

gchar *gtkui_active_theme_name (void)
{
    gchar *path = gtkui_theme_file ("theme.txt");
    if (!path)
        return g_strdup (THEME_DEFAULT_NAME);

    gchar *contents = NULL;
    gchar *name = NULL;
    if (g_file_get_contents (path, &contents, NULL, NULL))
    {
        g_strstrip (contents);
        if (*contents)
            name = g_strdup (contents);
        g_free (contents);
    }
    g_free (path);

    return name ? name : g_strdup (THEME_DEFAULT_NAME);
}

/* Copy a folder tree.  Themes are small, so plain file contents are enough;
 * g_file_get_contents/g_file_set_contents are binary safe. */
static gboolean copy_tree (const gchar *source, const gchar *target)
{
    GDir *dir = g_dir_open (source, 0, NULL);
    if (!dir)
        return FALSE;

    if (g_mkdir_with_parents (target, 0755) != 0)
    {
        g_dir_close (dir);
        return FALSE;
    }

    gboolean ok = TRUE;
    const gchar *name;
    while ((name = g_dir_read_name (dir)) != NULL)
    {
        gchar *src = g_build_filename (source, name, NULL);
        gchar *dst = g_build_filename (target, name, NULL);

        if (g_file_test (src, G_FILE_TEST_IS_DIR))
        {
            if (!copy_tree (src, dst))
                ok = FALSE;
        }
        else if (g_file_test (src, G_FILE_TEST_IS_REGULAR))
        {
            gchar *data = NULL;
            gsize length = 0;

            if (g_file_get_contents (src, &data, &length, NULL))
            {
                if (!g_file_set_contents (dst, data, (gssize) length, NULL))
                    ok = FALSE;
                g_free (data);
            }
            else
            {
                ok = FALSE;
            }
        }

        g_free (src);
        g_free (dst);
    }

    g_dir_close (dir);
    return ok;
}

/* A theme's gtk.css names its pictures as url("assets/...").  GTK resolves
 * those paths next to the stylesheet, so themes\current needs the folder too.
 * copy_tree() already carries a theme's own assets along.  When a theme has
 * none, a shared themes\assets (or assets next to the .exe) is copied in, so
 * the pictures can be shipped once for all themes. */
static void ensure_theme_assets (const gchar *theme_dir)
{
    gchar *target = g_build_filename (theme_dir, "assets", NULL);

    if (!g_file_test (target, G_FILE_TEST_IS_DIR))
    {
        gchar *root = gtkui_theme_root ();
        gchar *exe_dir = win_executable_dir ();
        gchar *from_root = g_build_filename (root, "assets", NULL);
        gchar *from_exe = g_build_filename (exe_dir, "assets", NULL);

        if (g_file_test (from_root, G_FILE_TEST_IS_DIR))
            copy_tree (from_root, target);
        else if (g_file_test (from_exe, G_FILE_TEST_IS_DIR))
            copy_tree (from_exe, target);

        g_free (from_exe);
        g_free (from_root);
        g_free (exe_dir);
        g_free (root);
    }

    g_free (target);
}

/* Remove a folder tree; used to replace "current" when a theme is applied. */
static gboolean remove_tree (const gchar *path)
{
    if (!g_file_test (path, G_FILE_TEST_IS_DIR))
        return TRUE;

    GDir *dir = g_dir_open (path, 0, NULL);
    if (!dir)
        return FALSE;

    gboolean ok = TRUE;
    const gchar *name;
    while ((name = g_dir_read_name (dir)) != NULL)
    {
        gchar *child = g_build_filename (path, name, NULL);

        if (g_file_test (child, G_FILE_TEST_IS_DIR))
        {
            if (!remove_tree (child))
                ok = FALSE;
        }
        else if (g_remove (child) != 0)
        {
            ok = FALSE;
        }

        g_free (child);
    }

    g_dir_close (dir);

    if (g_rmdir (path) != 0)
        ok = FALSE;

    return ok;
}

/* Make sure C:\Cabshell\themes exists, that the themes shipped next to the
 * .exe are available there, and that something is active. */
void gtkui_themes_ensure (void)
{
    static gboolean done = FALSE;
    if (done)
        return;

    gchar *root = gtkui_theme_root ();

    if (g_mkdir_with_parents (root, 0755) != 0)
    {
        g_free (root);
        return;
    }

    gchar *exe_dir = win_executable_dir ();
    gchar *bundled = g_build_filename (exe_dir, "themes", NULL);

    if (g_file_test (bundled, G_FILE_TEST_IS_DIR))
    {
        GDir *dir = g_dir_open (bundled, 0, NULL);
        const gchar *name;

        while (dir && (name = g_dir_read_name (dir)) != NULL)
        {
            if (strcmp (name, "current") == 0)
                continue;

            gchar *src = g_build_filename (bundled, name, NULL);
            gchar *dst = g_build_filename (root, name, NULL);

            if (g_file_test (src, G_FILE_TEST_IS_DIR) &&
                !g_file_test (dst, G_FILE_TEST_IS_DIR))
                copy_tree (src, dst);

            g_free (src);
            g_free (dst);
        }

        if (dir)
            g_dir_close (dir);
    }

    /* Seed "current" when it is missing, but also when it exists without a
     * usable gtk.css: several programs start at once, and one of them can see
     * the folder while the copy of another one is still in progress. */
    gchar *current = gtkui_theme_current_dir ();
    gchar *current_css = g_build_filename (current, "gtk.css", NULL);

    if (!theme_css_ready (current_css))
    {
        gchar *chosen = g_build_filename (root, THEME_DEFAULT_NAME, NULL);

        /* A theme is always shipped, but if the default was renamed pick the
         * first folder that is not "current". */
        if (!g_file_test (chosen, G_FILE_TEST_IS_DIR))
        {
            GDir *dir = g_dir_open (root, 0, NULL);
            const gchar *name;

            while (dir && (name = g_dir_read_name (dir)) != NULL)
            {
                /* "assets" is the shared picture folder, not a theme. */
                if (strcmp (name, "current") == 0 ||
                    strcmp (name, "assets") == 0)
                    continue;

                gchar *candidate = g_build_filename (root, name, NULL);
                if (g_file_test (candidate, G_FILE_TEST_IS_DIR))
                {
                    g_free (chosen);
                    chosen = candidate;
                    break;
                }
                g_free (candidate);
            }
            if (dir)
                g_dir_close (dir);
        }

        copy_tree (chosen, current);
        g_free (chosen);
    }

    /* Pictures for gtk.css, including the shared themes\assets fallback. */
    ensure_theme_assets (current);

    g_free (current_css);
    g_free (current);
    g_free (bundled);
    g_free (exe_dir);
    g_free (root);

    done = TRUE;
}

gboolean gtkui_theme_apply (const char *theme_name)
{
    if (!theme_name || !*theme_name)
        return FALSE;

    gtkui_themes_ensure ();

    gchar *root = gtkui_theme_root ();
    gchar *source = g_build_filename (root, theme_name, NULL);
    gchar *current = gtkui_theme_current_dir ();

    gboolean ok = FALSE;
    if (g_file_test (source, G_FILE_TEST_IS_DIR) &&
        strcmp (theme_name, "current") != 0)
    {
        /* Build the new theme next to the old one first.  A full disk or a
         * locked file must not leave the shell without a theme. */
        gchar *staging = g_strconcat (current, ".new", NULL);
        remove_tree (staging);
        ok = copy_tree (source, staging);

        if (ok)
        {
            remove_tree (current);
            if (g_rename (staging, current) != 0)
            {
                /* Rename can fail when another program holds the folder;
                   copy instead, so the result is the same. */
                ok = copy_tree (staging, current);
                remove_tree (staging);
            }
        }
        else
        {
            remove_tree (staging);
        }
        g_free (staging);

        if (ok)
        {
            /* Only 11 Fusion ships a theme.txt.  Write the name of the
             * copied theme when it is missing, or the switcher keeps showing
             * the default name and applies the wrong theme next time. */
            gchar *stamp_name = g_build_filename (current, "theme.txt", NULL);
            if (!g_file_test (stamp_name, G_FILE_TEST_IS_REGULAR))
                g_file_set_contents (stamp_name, theme_name, -1, NULL);
            g_free (stamp_name);

            /* gtk.css refers to pictures as assets/...; keep that folder in
             * the copy so GTK can resolve the relative URLs. */
            ensure_theme_assets (current);

            /* The stamp is what the running programs watch; it changes even
             * when the copied files happen to have the same timestamps. */
            gchar *stamp = g_build_filename (current, ".theme-revision", NULL);
            gchar *text = g_strdup_printf ("%" G_GINT64_FORMAT "\n",
                                           g_get_real_time ());
            g_file_set_contents (stamp, text, -1, NULL);
            g_free (text);
            g_free (stamp);
        }
    }

    g_free (current);
    g_free (source);
    g_free (root);

    return ok;
}

/* --- CSS -------------------------------------------------------------- */

static GtkCssProvider *theme_provider = NULL;
static gboolean watch_installed = FALSE;
static gboolean loaded_ok = FALSE;
static gint64 loaded_revision = 0;

static gint64 active_revision (void)
{
    gchar *current = gtkui_theme_current_dir ();
    gchar *stamp = g_build_filename (current, ".theme-revision", NULL);
    gchar *text = NULL;
    gint64 revision = 0;

    if (g_file_get_contents (stamp, &text, NULL, NULL))
    {
        revision = g_ascii_strtoll (text, NULL, 10);
        g_free (text);
    }

    g_free (stamp);
    g_free (current);
    return revision;
}

/* Returns TRUE when a usable stylesheet was loaded. */
static gboolean load_theme_css_into (GtkCssProvider *provider)
{
    GdkDisplay *display = gdk_display_get_default ();
    if (!display)
        return FALSE;

    gchar *theme_css = gtkui_theme_file ("gtk.css");
    gchar *path = theme_css_ready (theme_css) ? g_strdup (theme_css) : NULL;

    if (!path)
    {
        /* No usable active theme: the file next to the .exe still works. */
        gchar *exe_dir = win_executable_dir ();
        path = g_build_filename (exe_dir, "gtk.css", NULL);
        g_free (exe_dir);
    }

    gboolean ok = theme_css_ready (path);

    if (ok)
    {
        GError *error = NULL;

        gtk_css_provider_load_from_path (provider, path, &error);

        if (error)
        {
            g_warning ("Failed to load CSS file %s: %s", path, error->message);
            g_clear_error (&error);
            ok = FALSE;
        }
    }

    g_free (path);
    g_free (theme_css);

    return ok;
}

void gtkui_themes_reload (void)
{
    GdkDisplay *display = gdk_display_get_default ();
    if (!display)
        return;

    gtkui_themes_ensure ();

    if (!theme_provider)
    {
        theme_provider = gtk_css_provider_new ();
        gtk_style_context_add_provider_for_screen (
            gdk_display_get_default_screen (display),
            GTK_STYLE_PROVIDER (theme_provider),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);
    }

    loaded_ok = load_theme_css_into (theme_provider);
    loaded_revision = active_revision ();
}

/* Runs in every program: when the Theme Switcher replaces
 * themes\current, the windows restyle within a couple of seconds. */
static gboolean theme_watch_tick (gpointer data)
{
    (void) data;

    /* Retry while no stylesheet could be loaded: the theme folder may still
     * be copying, or the program started before it existed. */
    if (loaded_ok && active_revision () == loaded_revision)
        return G_SOURCE_CONTINUE;

    gtkui_themes_reload ();
    return G_SOURCE_CONTINUE;
}

void gtk_load_app_css (const char *css_file_name)
{
    if (!css_file_name || !*css_file_name)
        css_file_name = "gtk.css";

    GdkDisplay *display = gdk_display_get_default ();
    if (!display)
        return;

    gtkui_themes_ensure ();

    gchar *theme_css = gtkui_theme_file (css_file_name);
    gchar *path = theme_css_ready (theme_css) ? g_strdup (theme_css) : NULL;

    if (!path)
    {
        gchar *exe_dir = win_executable_dir ();
        path = g_build_filename (exe_dir, css_file_name, NULL);
        g_free (exe_dir);
    }

    GdkScreen *screen = gdk_display_get_default_screen (display);
    GtkCssProvider *provider = gtk_css_provider_new ();

    GError *error = NULL;
    gtk_css_provider_load_from_path (provider, path, &error);

    if (error)
    {
        g_warning ("Failed to load CSS file %s: %s", path, error->message);
        g_clear_error (&error);
    }

    gtk_style_context_add_provider_for_screen (
        screen, GTK_STYLE_PROVIDER (provider),
        GTK_STYLE_PROVIDER_PRIORITY_APPLICATION);

    g_object_unref (provider);
    g_free (path);
    g_free (theme_css);
}

void gtk_load_default_css (void)
{
    gtkui_themes_reload ();

    if (!watch_installed && theme_provider)
    {
        g_timeout_add_seconds (2, theme_watch_tick, NULL);
        watch_installed = TRUE;
    }
}

GtkWidget *gtkui_menu_item_with_image (const char *label, GtkWidget *image)
{
    GtkWidget *item = gtk_menu_item_new ();
    GtkWidget *box = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);

    if (image)
        gtk_box_pack_start (GTK_BOX (box), image, FALSE, FALSE, 0);

    GtkWidget *text = gtk_label_new (label ? label : "");
    gtk_label_set_xalign (GTK_LABEL (text), 0.0f);
    gtk_box_pack_start (GTK_BOX (box), text, TRUE, TRUE, 0);

    gtk_container_add (GTK_CONTAINER (item), box);
    gtk_widget_show_all (box);

    return item;
}

void gtkui_screen_size (int *width, int *height)
{
    int w = 0;
    int h = 0;
    GdkDisplay *display = gdk_display_get_default ();

    if (display)
    {
        GdkMonitor *monitor = gdk_display_get_primary_monitor (display);
        if (!monitor)
            monitor = gdk_display_get_monitor (display, 0);

        if (monitor)
        {
            GdkRectangle geometry;
            gdk_monitor_get_geometry (monitor, &geometry);
            w = geometry.width;
            h = geometry.height;
        }
    }

    if (w <= 0)
        w = 1024;
    if (h <= 0)
        h = 768;

    if (width)
        *width = w;
    if (height)
        *height = h;
}
