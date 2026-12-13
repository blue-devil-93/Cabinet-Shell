/*
 * gtkui - GTK boilerplate shared by the programs.
 *
 * Every program loads its theme the same way: the active theme is a folder
 * in C:\Cabshell\themes, and C:\Cabshell\themes\current holds the copy that is
 * in use.  A theme folder contains gtk.css (windows, controls and the panel
 * through the standard xfce4-panel selectors).  Pictures used by gtk.css live
 * in an assets subfolder next to it.  That is one function now.
 */
#ifndef GTKUI_H
#define GTKUI_H

#include <gtk/gtk.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Where themes live.  Every subfolder is one theme; "current" is the active
 * copy and is ignored when listing themes. */
#define GTKUI_THEMES_DIR "C:\\Cabshell\\themes"

/* The theme tree ships next to the .exe as "themes\".  The first run copies
 * whatever is missing into GTKUI_THEMES_DIR, so a fresh installation already
 * has "11 Fusion" available.  A theme's assets subfolder and a shared
 * themes\assets folder are copied along, because gtk.css refers to its
 * pictures relative to the stylesheet. */
void gtkui_themes_ensure (void);

/* Paths, newly allocated UTF-8 (free with g_free).  gtkui_theme_file returns
 * NULL when the active theme has no file of that name. */
gchar *gtkui_theme_root (void);
gchar *gtkui_theme_current_dir (void);
gchar *gtkui_theme_file (const char *file_name);

/* Display name of the active theme ("11 Fusion" by default).  Free the
 * result with g_free. */
gchar *gtkui_active_theme_name (void);

/* Copy themes\<name> over themes\current, replacing the previous copy.
 * Returns TRUE on success. */
gboolean gtkui_theme_apply (const char *theme_name);

/* Re-read themes\current\gtk.css into the provider of the default screen.
 * gtk_load_default_css installs a small timer that calls this whenever the
 * active theme changes, so running programs restyle themselves. */
void gtkui_themes_reload (void);

/* Load a CSS file: the active theme's copy first, the one next to the
 * executable as a fallback.  A missing file is a warning, not a fatal error:
 * the programs still work with the stock GTK theme. */
void gtk_load_app_css (const char *css_file_name);

/* The tree's theme file, "gtk.css", from the active theme (the panel included).
 * Also starts the live reload timer. */
void gtk_load_default_css (void);

/* A menu item that shows an image next to its label.  GTK3 deprecated
 * GtkImageMenuItem; this builds the equivalent from a GtkBox.  The image
 * widget is adopted by the item, so the caller must not unref it. */
GtkWidget *gtkui_menu_item_with_image (const char *label, GtkWidget *image);

/* Size of the primary monitor in pixels.  Either pointer may be NULL.
 * Falls back to 1024x768 when GDK has no monitor information yet. */
void gtkui_screen_size (int *width, int *height);

#ifdef __cplusplus
}
#endif

#endif /* GTKUI_H */
