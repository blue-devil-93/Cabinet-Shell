/*
 * killshell - close every Cabinet Shell program that is running.
 *
 * The shell has no single supervisor: splash.exe starts the desktop, the task
 * bar, the tray and the taskbar registration, and each program then runs on
 * its own.  After a crash, or before an update, the pieces have to be stopped
 * one by one.  This program does that: it walks the process list, keeps the
 * ones whose file name is a Cabinet Shell component, asks each window to close
 * (WM_CLOSE, so a program can still save its work) and terminates the rest
 * after a short wait.
 *
 * It is plain Win32, like register_taskbar.c: no GTK, no theme, no DLLs of its
 * own, so it also works when the shell itself is broken.
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <wchar.h>

/* Every program the tree builds, extras included.  taskman.exe and
 * killshell.exe are not on the list: they are tools, not shell parts, and
 * killing the program that is doing the killing is never wanted. */
static const wchar_t *const shell_programs[] = {
    L"cabinet.exe",
    L"desk_viewer.exe",
    L"splash.exe",
    L"splash-fixed.exe",
    L"shellbar.exe",
    L"imageviewer.exe",
    L"openwith.exe",
    L"control-panel.exe",
    L"monitor-settings.exe",
    L"uninstall.exe",
    L"uninstall-gshell.exe",
    L"calculator.exe",
    L"textpad.exe",
    L"paint.exe",
    L"charmap.exe",
    L"soundcontrol.exe",
    L"archiver.exe",
    L"mines.exe",
    L"lint.exe",
    L"trayhost.exe",
    L"traybox.exe",
    L"theme.exe",
    L"register_taskbar.exe",
};

static BOOL is_shell_program (const wchar_t *exe_name)
{
    size_t i;

    for (i = 0; i < sizeof shell_programs / sizeof shell_programs[0]; i++)
        if (_wcsicmp (exe_name, shell_programs[i]) == 0)
            return TRUE;

    return FALSE;
}

/* Post WM_CLOSE to every visible top-level window of one process, the way
 * Task Manager's End Task does.  A program with a save prompt keeps it. */
struct close_data {
    DWORD pid;
};

static BOOL CALLBACK post_close_to_window (HWND hwnd, LPARAM param)
{
    const struct close_data *data = (const struct close_data *) param;
    DWORD window_pid = 0;

    GetWindowThreadProcessId (hwnd, &window_pid);

    if (window_pid == data->pid && IsWindowVisible (hwnd))
        PostMessageW (hwnd, WM_CLOSE, 0, 0);

    return TRUE;
}

/* One line per closed program, in a fixed buffer; the list is short. */
static void add_report_line (wchar_t *report, size_t capacity,
                             const wchar_t *exe_name, DWORD pid)
{
    wchar_t line[160];
    size_t used = wcslen (report);

    _snwprintf (line, sizeof line / sizeof line[0], L"%ls (PID %lu)\n",
                exe_name, (unsigned long) pid);
    line[(sizeof line / sizeof line[0]) - 1] = L'\0';

    if (used + wcslen (line) + 1 < capacity)
        wcscat (report, line);
}

int WINAPI WinMain (HINSTANCE instance, HINSTANCE previous, LPSTR command_line,
                    int show)
{
    (void) instance;
    (void) previous;
    (void) command_line;
    (void) show;

    HANDLE snapshot;
    PROCESSENTRY32W entry;
    DWORD self = GetCurrentProcessId ();
    int closed = 0;
    int failed = 0;
    wchar_t report[4096] = L"";
    wchar_t message[4600];

    snapshot = CreateToolhelp32Snapshot (TH32CS_SNAPPROCESS, 0);
    if (snapshot == INVALID_HANDLE_VALUE)
    {
        MessageBoxW (NULL, L"The process list cannot be read.",
                     L"Close Cabinet Shell", MB_OK | MB_ICONERROR);
        return 1;
    }

    entry.dwSize = sizeof entry;

    if (Process32FirstW (snapshot, &entry))
    {
        do
        {
            HANDLE process;
            struct close_data data;

            if (entry.th32ProcessID == 0 || entry.th32ProcessID == self)
                continue;
            if (!is_shell_program (entry.szExeFile))
                continue;

            process = OpenProcess (SYNCHRONIZE | PROCESS_TERMINATE |
                                   PROCESS_QUERY_LIMITED_INFORMATION,
                                   FALSE, entry.th32ProcessID);
            if (process == NULL)
            {
                failed++;
                continue;
            }

            data.pid = entry.th32ProcessID;
            EnumWindows (post_close_to_window, (LPARAM) &data);

            /* Give the window a moment to close by itself and save its work. */
            if (WaitForSingleObject (process, 1200) != WAIT_OBJECT_0)
            {
                if (!TerminateProcess (process, 0))
                {
                    failed++;
                    CloseHandle (process);
                    continue;
                }
                WaitForSingleObject (process, 2000);
            }

            CloseHandle (process);
            closed++;
            add_report_line (report, sizeof report / sizeof report[0],
                             entry.szExeFile, entry.th32ProcessID);
        }
        while (Process32NextW (snapshot, &entry));
    }

    CloseHandle (snapshot);

    if (closed == 0 && failed == 0)
    {
        MessageBoxW (NULL, L"No Cabinet Shell programs are running.",
                     L"Close Cabinet Shell", MB_OK | MB_ICONINFORMATION);
        return 0;
    }

    if (closed == 0)
    {
        _snwprintf (message, sizeof message / sizeof message[0],
                    L"No Cabinet Shell program could be closed.\n\n"
                    L"%d program(s) refused to stop.  They may need "
                    L"administrator rights.", failed);
    }
    else if (failed == 0)
    {
        _snwprintf (message, sizeof message / sizeof message[0],
                    L"Closed %d Cabinet Shell program(s):\n\n%ls",
                    closed, report);
    }
    else
    {
        _snwprintf (message, sizeof message / sizeof message[0],
                    L"Closed %d Cabinet Shell program(s):\n\n%ls\n"
                    L"%d program(s) refused to stop.",
                    closed, report, failed);
    }

    message[(sizeof message / sizeof message[0]) - 1] = L'\0';

    MessageBoxW (NULL, message, L"Close Cabinet Shell",
                 MB_OK | MB_ICONINFORMATION);

    return 0;
}
