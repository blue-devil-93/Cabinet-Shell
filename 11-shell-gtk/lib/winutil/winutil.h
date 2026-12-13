/*
 * winutil - small Win32 helpers shared by every program in this tree.
 *
 * Everything here used to be copy-pasted into cabinet.c, cabinet.cpp,
 * desktop*.cpp, splash*.cpp, shellbar.cpp and imageviewer.c.  The one copy
 * lives here now; the programs keep a one-line wrapper so their own call
 * sites did not have to change.
 *
 * All strings crossing this API are UTF-8, because that is what GTK and the
 * file models use.  The UTF-16 conversion happens at the Win32 boundary.
 */
#ifndef WINUTIL_H
#define WINUTIL_H

#include <glib.h>
#include <windows.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Directory that holds the running executable, as a newly allocated UTF-8
 * string (free with g_free).  Never NULL. */
gchar *win_executable_dir (void);

/* Make the folder that holds the running program the process working
 * directory.  A shortcut, the Run box or another program may start a shell
 * component with C:\\Windows\\System32 as its working directory; without this
 * the icons, themes and DLLs next to the .exe are looked up in the wrong place. */
void win_use_executable_dir (void);

/* The native Windows file dialogs, the same ones the Image Viewer shows.
 *
 * filter_spec is UTF-8, one filter per line, "Description|*.ext;*.ext";
 * NULL means "All Files|*.*".  The returned path is UTF-8 and must be
 * freed with g_free; NULL means the dialog was cancelled.  initial_dir is
 * where the dialog opens, or NULL.  save() also takes the suggested file
 * name, the default extension for a name typed without one, and the folder
 * to start in. */
gchar *win_file_dialog_open (const gchar *title, const gchar *filter_spec,
                             const gchar *initial_dir);
gchar *win_file_dialog_save (const gchar *title, const gchar *suggested_name,
                             const gchar *filter_spec, const gchar *default_ext,
                             const gchar *initial_dir);
gchar *win_file_dialog_select_folder (const gchar *title,
                                      const gchar *initial_dir);

/* The user's Desktop folder (CSIDL_DESKTOPDIRECTORY) as UTF-8, or an empty
 * string when the shell cannot resolve it.  Free with g_free. */
gchar *win_desktop_dir (void);

/* UTF-8 <-> UTF-16 conversion.  Both return g_malloc'd memory (free with
 * g_free) or NULL on failure. */
wchar_t *win_utf8_to_wide (const char *utf8);
char    *win_wide_to_utf8 (const wchar_t *wide);

/* "12 B" / "3.4 KB" / "1.8 GB" for a byte count.  Free with g_free. */
gchar *win_format_size (guint64 bytes);

/* Open a file, folder or URL with the shell's default handler.  Raises the
 * handler to the foreground, so a click in the taskbar or the desktop reaches
 * the new window instead of leaving it behind the shell. */
void win_open_path (const gchar *utf8_path);

/* Put one file on the clipboard as CF_HDROP so Explorer, GTK and everything
 * else can paste it. */
void win_clipboard_copy_file (const gchar *utf8_path);

/* Start an .exe from an absolute UTF-8 path.  Its directory becomes the
 * working directory, no console window is created, and a path that the
 * process API refuses is retried through the shell.  On failure the Win32
 * error from the process attempt is left in GetLastError(). */
gboolean win_launch_program (const gchar *utf8_path);

/* Start an .exe that sits next to the running program (a component of the
 * shell) by file name.  Same rules as win_launch_program(). */
gboolean win_launch_next_to_exe (const gchar *utf8_exe_name);

/* Put a list of UTF-8 paths on the clipboard as one CF_HDROP.  `cut` marks
 * the drop effect as move (Ctrl+X) instead of copy (Ctrl+C); Explorer reads
 * CFSTR_PREFERREDDROPEFFECT for that.  The list is not freed. */
void win_clipboard_copy_files (GList *utf8_paths, gboolean cut);

/* The file list currently on the clipboard as UTF-8 paths, or NULL when the
 * clipboard holds no files.  Free with g_list_free_full (list, g_free). */
GList *win_clipboard_read_files (void);

/* TRUE when the clipboard's file list asks the target to move the files
 * (Ctrl+X here or in Explorer) instead of copying them. */
gboolean win_clipboard_prefers_move (void);

#ifdef __cplusplus
}
#endif

#endif /* WINUTIL_H */
