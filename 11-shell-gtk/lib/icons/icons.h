/*
 * icons - shell icon extraction for the GTK programs.
 *
 * The COM trick (IShellItemImageFactory), the SHGetFileInfo fallback, the
 * BGRA->RGBA fixup and the per-extension icon cache were duplicated in
 * cabinet.c/.cpp, desktop*.cpp, shellbar.cpp and control.cpp, each with its
 * own copy of the same 150 lines.  There is one implementation now.
 *
 * Every function returns a new reference (g_object_unref when done) or NULL.
 */
#ifndef ICONS_H
#define ICONS_H

#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 48x48 (or `size`) icon for a file or folder, asked of the shell.  Falls back
 * to a blank pixbuf when even the shell has nothing to offer. */
GdkPixbuf *shell_icon_for_path (const char *utf8_path, int size);

/* Same, but files that share an extension share one bitmap.  Folders and
 * files that carry their own artwork (.exe, .dll, .ico, .lnk, ...) are never
 * shared, because their icon is per item. */
GdkPixbuf *shell_icon_cached (const char *utf8_path, gboolean is_dir, int size);

/* Icon for an icon index inside shell32.dll, as the Control Panel list uses.
 * `size` <= 0 means "keep the bitmap's own size". */
GdkPixbuf *shell_icon_by_index (int index, int size);

/* Icon `icon_index` inside a file (.exe, .dll, .ico), for registry values such
 * as "C:\...\app.exe,0".  `size` <= 0 keeps the icon's own size.  NULL when
 * the file does not exist or carries no such icon. */
GdkPixbuf *shell_icon_from_file (const char *utf8_path, int icon_index, int size);

/* Convert an HICON to a pixbuf.  Does NOT destroy the icon: icons that come
 * from a window (WM_GETICON, GetClassLongPtr) belong to that other process. */
GdkPixbuf *shell_hicon_to_pixbuf (HICON icon, int width, int height);

/* The small icon a window advertises for itself, for taskbar buttons. */
GdkPixbuf *win_window_icon (HWND hwnd, int icon_size);

#ifdef __cplusplus
}
#endif

#endif /* ICONS_H */
