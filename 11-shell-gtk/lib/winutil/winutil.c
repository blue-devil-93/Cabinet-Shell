#include "winutil.h"

#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>
#include <string.h>

gchar *win_executable_dir (void)
{
    /* Wide API: an installation directory with non-ASCII characters in it
     * used to come back as '?' and every asset lookup then failed.  The buffer
     * grows instead of silently giving up on paths longer than MAX_PATH. */
    DWORD    cap = MAX_PATH;
    wchar_t *wide = NULL;
    DWORD    len = 0;

    for (;;)
    {
        wide = (wchar_t *) g_malloc0 ((gsize) cap * sizeof (wchar_t));
        len = GetModuleFileNameW (NULL, wide, cap);

        /* len < cap means the whole path fits; equal means it was truncated. */
        if (len > 0 && len < cap)
            break;

        g_free (wide);
        wide = NULL;

        if (len == 0 || cap >= 32768)
            return g_strdup ("");

        cap *= 2;
    }

    /* Drop the file name. */
    wchar_t *slash = wcsrchr (wide, L'\\');
    if (slash)
        *slash = L'\0';

    gchar *utf8 = win_wide_to_utf8 (wide);
    g_free (wide);

    return utf8 ? utf8 : g_strdup ("");
}

gchar *win_desktop_dir (void)
{
    wchar_t wide[MAX_PATH];

    if (SUCCEEDED (SHGetFolderPathW (NULL, CSIDL_DESKTOPDIRECTORY, NULL, 0, wide)))
    {
        gchar *utf8 = win_wide_to_utf8 (wide);
        if (utf8)
            return utf8;
    }

    return g_strdup ("");
}

wchar_t *win_utf8_to_wide (const char *utf8)
{
    if (!utf8)
        return NULL;

    int needed = MultiByteToWideChar (CP_UTF8, 0, utf8, -1, NULL, 0);
    if (needed <= 0)
        return NULL;

    wchar_t *wide = (wchar_t *) g_malloc0 ((gsize) needed * sizeof (wchar_t));
    if (!MultiByteToWideChar (CP_UTF8, 0, utf8, -1, wide, needed))
    {
        g_free (wide);
        return NULL;
    }

    return wide;
}

char *win_wide_to_utf8 (const wchar_t *wide)
{
    if (!wide)
        return NULL;

    int needed = WideCharToMultiByte (CP_UTF8, 0, wide, -1, NULL, 0, NULL, NULL);
    if (needed <= 0)
        return NULL;

    char *utf8 = (char *) g_malloc0 ((gsize) needed);
    if (!WideCharToMultiByte (CP_UTF8, 0, wide, -1, utf8, needed, NULL, NULL))
    {
        g_free (utf8);
        return NULL;
    }

    return utf8;
}

gchar *win_format_size (guint64 size)
{
    if (size < 1024)
        return g_strdup_printf ("%" G_GUINT64_FORMAT " B", size);
    if (size < 1024 * 1024)
        return g_strdup_printf ("%.1f KB", size / 1024.0);
    if (size < G_GUINT64_CONSTANT (1024) * 1024 * 1024)
        return g_strdup_printf ("%.1f MB", size / (1024.0 * 1024.0));

    return g_strdup_printf ("%.1f GB", size / (1024.0 * 1024.0 * 1024.0));
}

void win_open_path (const gchar *utf8_path)
{
    if (!utf8_path || !*utf8_path)
        return;

    /* A click on the desktop or in the taskbar should bring the window we
     * start to the front; without this the shell keeps the focus. */
    AllowSetForegroundWindow (ASFW_ANY);

    /* Previously ShellExecuteA() re-read the UTF-8 path as ANSI, so nothing
     * with an accented or non-Latin name opened at all. */
    wchar_t *wide = win_utf8_to_wide (utf8_path);
    if (wide)
    {
        ShellExecuteW (NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
        g_free (wide);
        return;
    }

    ShellExecuteA (NULL, "open", utf8_path, NULL, NULL, SW_SHOWNORMAL);
}

gboolean win_launch_program (const gchar *utf8_path)
{
    if (!utf8_path || !*utf8_path)
        return FALSE;

    gchar   *dir      = g_path_get_dirname (utf8_path);
    wchar_t *wide_dir = win_utf8_to_wide (dir);
    wchar_t *wide_exe = win_utf8_to_wide (utf8_path);
    gboolean started  = FALSE;
    DWORD    error    = 0;

    if (wide_exe)
    {
        STARTUPINFOW si = {0};
        si.cb = sizeof (si);

        PROCESS_INFORMATION pi = {0};

        /* The program path is quoted for the command line.  An unquoted
         * absolute path is split at its spaces and CreateProcess then looks
         * for the wrong file; lpApplicationName names the exact file, and
         * lpCurrentDirectory gives the child the folder it lives in, which is
         * what the components expect for their DLLs, themes and assets. */
        wchar_t command[MAX_PATH * 2];
        int     name_len = lstrlenW (wide_exe);

        if (name_len + 3 <= (int) G_N_ELEMENTS (command))
        {
            command[0] = L'"';
            lstrcpynW (command + 1, wide_exe, name_len + 1);
            command[name_len + 1] = L'"';
            command[name_len + 2] = L'\0';

            if (CreateProcessW (wide_exe, command, NULL, NULL, FALSE,
                                CREATE_NO_WINDOW, NULL, wide_dir, &si, &pi))
            {
                CloseHandle (pi.hProcess);
                CloseHandle (pi.hThread);
                started = TRUE;
            }
            else
            {
                error = GetLastError ();
            }
        }

        /* Second attempt through the shell, which also starts a program the
         * process API refuses (a shell hook, a network share). */
        if (!started)
        {
            HINSTANCE result = ShellExecuteW (NULL, L"open", wide_exe, NULL,
                                              wide_dir, SW_SHOWNORMAL);
            started = (INT_PTR) result > 32;
        }
    }

    if (!started && error)
        SetLastError (error);

    g_free (wide_exe);
    g_free (wide_dir);
    g_free (dir);

    return started;
}

gboolean win_launch_next_to_exe (const gchar *utf8_exe_name)
{
    if (!utf8_exe_name || !*utf8_exe_name)
        return FALSE;

    gchar   *exe_dir  = win_executable_dir ();
    gchar   *exe_path = g_build_filename (exe_dir, utf8_exe_name, NULL);
    gboolean started  = win_launch_program (exe_path);

    g_free (exe_path);
    g_free (exe_dir);

    return started;
}

void win_clipboard_copy_file (const gchar *utf8_path)
{
    if (!utf8_path)
        return;

    GList *paths = g_list_append (NULL, (gpointer) utf8_path);
    win_clipboard_copy_files (paths, FALSE);
    g_list_free (paths);
}

void win_clipboard_copy_files (GList *utf8_paths, gboolean cut)
{
    if (!utf8_paths)
        return;
    if (!OpenClipboard (NULL))
        return;

    EmptyClipboard ();

    /* CF_HDROP wants one double-NUL terminated block of paths.  The first
     * NUL after the last path terminates the list, hence the extra slot. */
    size_t total_wide = 1;
    for (GList *l = utf8_paths; l; l = l->next)
    {
        int sz = MultiByteToWideChar (CP_UTF8, 0, (const gchar *) l->data, -1, NULL, 0);
        if (sz > 0)
            total_wide += (size_t) sz;
    }

    SIZE_T dropfiles_size = sizeof (DROPFILES) + total_wide * sizeof (WCHAR);
    HGLOBAL hdrop = GlobalAlloc (GHND, dropfiles_size);

    if (hdrop)
    {
        DROPFILES *df = (DROPFILES *) GlobalLock (hdrop);

        if (!df)
        {
            GlobalFree (hdrop);
        }
        else
        {
            df->pFiles = sizeof (DROPFILES);
            df->fWide = TRUE;

            WCHAR *dest = (WCHAR *) ((BYTE *) df + sizeof (DROPFILES));
            size_t remaining = total_wide;

            for (GList *l = utf8_paths; l; l = l->next)
            {
                int written = MultiByteToWideChar (CP_UTF8, 0, (const gchar *) l->data,
                                                  -1, dest, (int) remaining);
                if (written > 0)
                {
                    dest += written;
                    remaining -= (size_t) written;
                }
            }

            *dest = L'\0';
            GlobalUnlock (hdrop);

            /* The clipboard owns the block on success; free it otherwise. */
            if (!SetClipboardData (CF_HDROP, hdrop))
                GlobalFree (hdrop);
        }
    }

    /* Tell Explorer whether the following paste is a copy or a move. */
    HGLOBAL hEffect = GlobalAlloc (GHND, sizeof (DWORD));
    if (hEffect)
    {
        DWORD *effect = (DWORD *) GlobalLock (hEffect);

        if (!effect)
        {
            GlobalFree (hEffect);
        }
        else
        {
            *effect = cut ? DROPEFFECT_MOVE : DROPEFFECT_COPY;
            GlobalUnlock (hEffect);

            if (!SetClipboardData (RegisterClipboardFormat (CFSTR_PREFERREDDROPEFFECT), hEffect))
                GlobalFree (hEffect);
        }
    }

    CloseClipboard ();
}

GList *win_clipboard_read_files (void)
{
    if (!IsClipboardFormatAvailable (CF_HDROP))
        return NULL;
    if (!OpenClipboard (NULL))
        return NULL;

    GList *paths = NULL;
    HANDLE handle = GetClipboardData (CF_HDROP);

    if (handle)
    {
        HDROP drop = (HDROP) handle;   /* owned by the clipboard, not freed here */
        UINT count = DragQueryFileW (drop, 0xFFFFFFFF, NULL, 0);

        for (UINT i = 0; i < count; i++)
        {
            UINT length = DragQueryFileW (drop, i, NULL, 0);
            if (!length)
                continue;

            WCHAR *wide = (WCHAR *) g_malloc ((length + 1) * sizeof (WCHAR));

            if (DragQueryFileW (drop, i, wide, length + 1))
            {
                char *utf8 = win_wide_to_utf8 (wide);
                if (utf8)
                    paths = g_list_append (paths, utf8);
            }

            g_free (wide);
        }
    }

    CloseClipboard ();
    return paths;
}

gboolean win_clipboard_prefers_move (void)
{
    if (!OpenClipboard (NULL))
        return FALSE;

    gboolean move = FALSE;
    HANDLE handle = GetClipboardData (RegisterClipboardFormat (CFSTR_PREFERREDDROPEFFECT));

    if (handle)
    {
        const DWORD *effect = (const DWORD *) GlobalLock (handle);

        if (effect)
        {
            move = ((*effect) & DROPEFFECT_MOVE) != 0;
            GlobalUnlock (handle);
        }
    }

    CloseClipboard ();
    return move;
}

void win_use_executable_dir (void)
{
    gchar   *dir  = win_executable_dir ();
    wchar_t *wide = (dir && *dir) ? win_utf8_to_wide (dir) : NULL;

    if (wide)
    {
        SetCurrentDirectoryW (wide);
        g_free (wide);
    }

    g_free (dir);
}

/* "\0" separated, double-NUL terminated filter list for OPENFILENAMEW, made
 * from the UTF-8 "Description|pattern;pattern" lines the callers pass. */
static wchar_t *win_build_filter (const gchar *spec)
{
    if (!spec || !*spec)
        spec = "All Files|*.*";

    GString *text = g_string_new (NULL);

    for (const gchar *p = spec; *p; p++)
    {
        if (*p == '|' || *p == '\n')
            g_string_append_c (text, '\0');
        else
            g_string_append_c (text, *p);
    }

    /* One more NUL: the list has to end with two. */
    g_string_append_c (text, '\0');

    gsize   len    = text->len;
    gchar  *bytes  = g_string_free (text, FALSE);
    gint    count  = MultiByteToWideChar (CP_UTF8, 0, bytes, (gint) len, NULL, 0);
    wchar_t *wide  = (wchar_t *) g_malloc0 (((gsize) count + 1) * sizeof (wchar_t));

    if (count > 0)
        MultiByteToWideChar (CP_UTF8, 0, bytes, (gint) len, wide, count);

    g_free (bytes);
    return wide;
}

gchar *win_file_dialog_open (const gchar *title, const gchar *filter_spec,
                             const gchar *initial_dir)
{
    /* Same dialog the Image Viewer has always used: the common dialog, no
     * owner window, OFN_EXPLORER, and a file that has to exist. */
    wchar_t file[MAX_PATH] = {0};
    wchar_t *wide_title  = title ? win_utf8_to_wide (title) : NULL;
    wchar_t *wide_dir    = (initial_dir && *initial_dir)
                           ? win_utf8_to_wide (initial_dir) : NULL;
    wchar_t *wide_filter = win_build_filter (filter_spec);

    OPENFILENAMEW ofn;
    ZeroMemory (&ofn, sizeof (ofn));
    ofn.lStructSize     = sizeof (ofn);
    ofn.hwndOwner       = NULL;
    ofn.lpstrFile       = file;
    ofn.nMaxFile        = MAX_PATH;
    ofn.lpstrFilter     = wide_filter;
    ofn.lpstrTitle      = wide_title;
    ofn.lpstrInitialDir = wide_dir;
    ofn.Flags           = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER;

    gchar *result = GetOpenFileNameW (&ofn) ? win_wide_to_utf8 (file) : NULL;

    g_free (wide_filter);
    g_free (wide_title);
    g_free (wide_dir);

    return result;
}

gchar *win_file_dialog_save (const gchar *title, const gchar *suggested_name,
                             const gchar *filter_spec, const gchar *default_ext,
                             const gchar *initial_dir)
{
    wchar_t file[MAX_PATH] = {0};
    wchar_t *wide_title  = title ? win_utf8_to_wide (title) : NULL;
    wchar_t *wide_dir    = (initial_dir && *initial_dir)
                           ? win_utf8_to_wide (initial_dir) : NULL;
    wchar_t *wide_filter = win_build_filter (filter_spec);
    wchar_t *wide_ext    = (default_ext && *default_ext)
                           ? win_utf8_to_wide (default_ext) : NULL;

    if (suggested_name && *suggested_name)
    {
        /* The name only; lpstrInitialDir carries the folder, so a path with
         * spaces or a name longer than MAX_PATH cannot truncate the buffer. */
        wchar_t *wide_name = win_utf8_to_wide (suggested_name);
        if (wide_name)
        {
            lstrcpynW (file, wide_name, MAX_PATH);
            g_free (wide_name);
        }
    }

    OPENFILENAMEW ofn;
    ZeroMemory (&ofn, sizeof (ofn));
    ofn.lStructSize     = sizeof (ofn);
    ofn.hwndOwner       = NULL;
    ofn.lpstrFile       = file;
    ofn.nMaxFile        = MAX_PATH;
    ofn.lpstrFilter     = wide_filter;
    ofn.nFilterIndex    = 1;
    ofn.lpstrTitle      = wide_title;
    ofn.lpstrInitialDir = wide_dir;
    ofn.lpstrDefExt     = wide_ext;
    ofn.Flags           = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;

    gchar *result = GetSaveFileNameW (&ofn) ? win_wide_to_utf8 (file) : NULL;

    g_free (wide_ext);
    g_free (wide_filter);
    g_free (wide_title);
    g_free (wide_dir);

    return result;
}

static int CALLBACK win_browse_callback (HWND hwnd, UINT message, LPARAM lparam,
                                         LPARAM data)
{
    (void) lparam;

    /* BFFM_INITIALIZED is the one moment the folder can be preselected. */
    if (message == BFFM_INITIALIZED && data)
        SendMessageW (hwnd, BFFM_SETSELECTIONW, TRUE, data);

    return 0;
}

gchar *win_file_dialog_select_folder (const gchar *title,
                                      const gchar *initial_dir)
{
    wchar_t display[MAX_PATH] = {0};
    wchar_t *wide_title = title ? win_utf8_to_wide (title) : NULL;
    wchar_t *wide_dir   = (initial_dir && *initial_dir)
                          ? win_utf8_to_wide (initial_dir) : NULL;

    BROWSEINFOW bi;
    ZeroMemory (&bi, sizeof (bi));
    bi.hwndOwner      = NULL;
    bi.pszDisplayName = display;
    bi.lpszTitle      = wide_title;
    bi.ulFlags        = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE;
    bi.lpfn           = wide_dir ? win_browse_callback : NULL;
    bi.lParam         = (LPARAM) wide_dir;

    PIDLIST_ABSOLUTE pidl = SHBrowseForFolderW (&bi);
    gchar *result = NULL;

    if (pidl)
    {
        wchar_t path[MAX_PATH] = {0};

        if (SHGetPathFromIDListW (pidl, path))
            result = win_wide_to_utf8 (path);

        CoTaskMemFree (pidl);
    }

    g_free (wide_title);
    g_free (wide_dir);

    return result;
}
