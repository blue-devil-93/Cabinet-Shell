#include "winutil.h"
#include "icons.h"
#include "gtkui.h"

//g++ shellbar.cpp -o shellbar.exe `pkg-config --cflags --libs gtk+-3.0` -lshlwapi -lole32 -mwindows -lshlwapi -lole32 -luuid -lcomctl32 -lshell32 -lgdi32 -luser32 -std=c++17 -mwindows  -lversion
#include <gtk/gtk.h>
#include <windows.h>
#include <winuser.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <ole2.h>
#include <objbase.h>
#include <vector>
#include <string>
#include <algorithm> // For std::sort
#include <set>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <map>
#include <tuple>
#include <shobjidl.h>
#include <propvarutil.h>
#include <propkey.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <shellapi.h>      // SHAppBarMessage() / APPBARDATA
#include <gdk/gdkwin32.h>  // gdk_win32_window_get_handle()
#include <iostream>
#include <cwchar>

const int ICON_SIZE = 16;

GdkPixbuf* get_window_icon(HWND hwnd, int size) { return win_window_icon(hwnd, size); }



GdkPixbuf* extract_shell_icon(const std::string& filepath) { return shell_icon_for_path(filepath.c_str(), ICON_SIZE); }

std::string get_user_desktop_path() {
    gchar* path = win_desktop_dir();
    std::string result(path ? path : "");
    g_free(path);
    return result;
}


/* --- Run dialog ------------------------------------------------------ */

/* The Run box takes a whole command line, so CreateProcessW gets the text
 * unchanged and splits it into program and arguments itself.  Anything that is
 * not a program (a folder, a document, a URL) fails there and is handed to
 * ShellExecute instead. */
static void show_run_error(GtkWindow *parent, const gchar *command, DWORD error) {
    wchar_t *message = NULL;
    FormatMessageW(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_SYSTEM |
                       FORMAT_MESSAGE_IGNORE_INSERTS,
                   NULL, error, 0, (LPWSTR)&message, 0, NULL);

    gchar *reason = message ? win_wide_to_utf8(message) : NULL;
    gchar *detail = g_strdup_printf(
        "Windows cannot find \"%s\".\n\n%s",
        command,
        reason && *reason ? reason
                          : "Make sure you typed the name correctly, and then try again.");

    GtkWidget *dialog = gtk_message_dialog_new(
        parent, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
        "%s", detail);
    gtk_window_set_title(GTK_WINDOW(dialog), "Run");
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);

    g_free(detail);
    g_free(reason);
    if (message) LocalFree(message);
}

static void run_command_line(const gchar *command, GtkWindow *parent) {
    gchar *trimmed = g_strdup(command ? command : "");
    g_strstrip(trimmed);
    if (!*trimmed) {
        g_free(trimmed);
        return;
    }

    wchar_t *wide = win_utf8_to_wide(trimmed);
    if (!wide) {
        g_free(trimmed);
        return;
    }

    std::vector<wchar_t> line(wide, wide + wcslen(wide) + 1);
    STARTUPINFOW startup;
    ZeroMemory(&startup, sizeof(startup));
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process;
    ZeroMemory(&process, sizeof(process));

    if (CreateProcessW(NULL, line.data(), NULL, NULL, FALSE, 0, NULL, NULL,
                       &startup, &process)) {
        CloseHandle(process.hThread);
        CloseHandle(process.hProcess);
        g_free(wide);
        g_free(trimmed);
        return;
    }

    HINSTANCE result = ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL);
    g_free(wide);

    if ((INT_PTR)result <= 32) {
        DWORD error = (DWORD)(INT_PTR)result;
        if (error == 0)
            error = GetLastError();
        show_run_error(parent, trimmed, error);
    }
    g_free(trimmed);
}

/* The shell's own settings programs sit next to the taskbar, so they are
 * started by file name and keep working wherever the shell is installed. */
static void on_theme_settings_clicked(GtkMenuItem *, gpointer) {
    win_launch_next_to_exe("theme.exe");
}
static void on_control_panel_clicked(GtkMenuItem *, gpointer) {
    win_launch_next_to_exe("control-panel.exe");
}
static void on_monitor_settings_clicked(GtkMenuItem *, gpointer) {
    win_launch_next_to_exe("monitor-settings.exe");
}

static void on_run_browse_clicked(GtkButton *button, gpointer user_data) {
    (void)button;
    GtkWidget *entry = GTK_WIDGET(user_data);
    GtkWidget *toplevel = gtk_widget_get_toplevel(entry);

    (void)toplevel;

    /* The native Windows open dialog, the same one the Image Viewer uses. */
    gchar *filename = win_file_dialog_open(
        "Browse",
        "Programs|*.exe;*.com;*.bat;*.cmd\n"
        "All files|*.*",
        NULL);

    if (filename) {
        gtk_entry_set_text(GTK_ENTRY(entry), filename);
        gtk_editable_set_position(GTK_EDITABLE(entry), -1);
        g_free(filename);
    }
}

static void on_run_command_activate(GtkEntry *entry, gpointer user_data) {
    (void)entry;
    gtk_dialog_response(GTK_DIALOG(user_data), GTK_RESPONSE_OK);
}

/* Windows 95's Run box: one text field, Browse, OK and Cancel.  It is modal
 * and owned by the bar, and it never becomes a task button of its own. */
static void show_run_dialog(GtkWindow *parent) {
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Run", parent,
        (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
        "Cancel", GTK_RESPONSE_CANCEL, "OK", GTK_RESPONSE_OK, NULL);

    gtk_window_set_resizable(GTK_WINDOW(dialog), FALSE);
    gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER);
    gtk_window_set_skip_taskbar_hint(GTK_WINDOW(dialog), TRUE);
    /* The bar itself is topmost; without this the dialog opens behind it. */
    gtk_window_set_keep_above(GTK_WINDOW(dialog), TRUE);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 10);
    gtk_box_set_spacing(GTK_BOX(content), 8);

    GtkWidget *label = gtk_label_new(
        "Type the name of a program, folder, document, or Internet resource, "
        "and Windows will open it for you.");
    gtk_label_set_line_wrap(GTK_LABEL(label), TRUE);
    gtk_label_set_max_width_chars(GTK_LABEL(label), 48);
    gtk_widget_set_halign(label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(content), label, FALSE, FALSE, 0);

    GtkWidget *row = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_widget_set_size_request(entry, 260, -1);
    GtkWidget *browse = gtk_button_new_with_label("Browse...");
    gtk_box_pack_start(GTK_BOX(row), entry, TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(row), browse, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(content), row, FALSE, FALSE, 0);

    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);
    g_signal_connect(entry, "activate", G_CALLBACK(on_run_command_activate), dialog);
    g_signal_connect(browse, "clicked", G_CALLBACK(on_run_browse_clicked), entry);

    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(entry);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
        gchar *command = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));
        gtk_widget_destroy(dialog);
        run_command_line(command, parent);
        g_free(command);
        return;
    }

    gtk_widget_destroy(dialog);
}

class WindowManager {
private:
    std::vector<HWND> windows;
    std::set<HWND> previousWindows;
    HWND previousActiveWindow;
    std::unordered_map<HWND, ULONGLONG> windowTimestamps;
    
    static BOOL CALLBACK EnumWindowsProc(HWND hwnd, LPARAM lParam) {
    WindowManager* wm = reinterpret_cast<WindowManager*>(lParam);
    // Tool windows say so explicitly and never belong in the task bar.
    const bool isToolWindow =
        (GetWindowLongPtr(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
    if (IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == NULL && !isToolWindow) {
        wm->updateTimestamp(hwnd);  // Update timestamp when adding window
        wm->windows.push_back(hwnd);
    }
    return TRUE;
}

    bool hasWindowListChanged() {
        std::set<HWND> currentWindows(windows.begin(), windows.end());
        bool changed = currentWindows != previousWindows;
        previousWindows = currentWindows;
        return changed;
    }

    bool hasActiveWindowChanged() {
        HWND currentActive = GetForegroundWindow();
        bool changed = currentActive != previousActiveWindow;
        previousActiveWindow = currentActive;
        return changed;
    }
void updateTimestamp(HWND hwnd) {
    if (windowTimestamps.find(hwnd) == windowTimestamps.end()) {
        DWORD processId;
        GetWindowThreadProcessId(hwnd, &processId);
        HANDLE hProcess = OpenProcess(PROCESS_QUERY_INFORMATION, FALSE, processId);
        if (hProcess) {
            FILETIME ftCreate, ftExit, ftKernel, ftUser;
            if (GetProcessTimes(hProcess, &ftCreate, &ftExit, &ftKernel, &ftUser)) {
                ULARGE_INTEGER uli;
                uli.LowPart = ftCreate.dwLowDateTime;
                uli.HighPart = ftCreate.dwHighDateTime;
                windowTimestamps[hwnd] = uli.QuadPart;
            }
            CloseHandle(hProcess);
        }
    }
}

ULONGLONG getWindowTimestamp(HWND hwnd) {
    auto it = windowTimestamps.find(hwnd);
    return (it != windowTimestamps.end()) ? it->second : 0;
}

public:
    WindowManager() : previousActiveWindow(NULL) {}

    // Re-enumerates the top-level windows and reports whether that set changed.
    bool windowsChanged() {
        refresh();
        return hasWindowListChanged();
    }

    // Reports whether the foreground window changed since the last call.
    bool activeWindowChanged() {
        return hasActiveWindowChanged();
    }

    void refresh() {
        windows.clear();
        EnumWindows(EnumWindowsProc, reinterpret_cast<LPARAM>(this));

        // Forget creation times of windows that are gone, otherwise the map
        // keeps an entry for every window ever seen, for the whole session.
        for (auto it = windowTimestamps.begin(); it != windowTimestamps.end(); ) {
            if (IsWindow(it->first)) {
                ++it;
            } else {
                it = windowTimestamps.erase(it);
            }
        }
    }

    size_t getCount() const {
        return windows.size();
    }

    std::string getWindowTitle(size_t index) {
    if (index >= windows.size()) return "";

    WCHAR title[256];
    int length = GetWindowTextW(windows[index], title, sizeof(title) / sizeof(WCHAR));
    if (length <= 0) return "";
    // Convert exactly the characters read: passing -1 also copied the NUL, which
    // left every title one byte too long and broke comparisons like "Task Bar".
    int size_needed = WideCharToMultiByte(CP_UTF8, 0, title, length, NULL, 0, NULL, NULL);
    if (size_needed <= 0) return "";
    std::string title_utf8(size_needed, 0);
    WideCharToMultiByte(CP_UTF8, 0, title, length, &title_utf8[0], size_needed, NULL, NULL);
    return title_utf8;
}

    HWND getWindow(size_t index) {
        if (index >= windows.size()) return NULL;
        return windows[index];
    }

    // Task bar actions work on window handles, never on indices into the list
    // that the 50 ms poll keeps re-sorting: closing one window used to shift
    // every index, so the next Minimize/Close hit the wrong application.
    void maximizeWindow(HWND hwnd) {
        if (!hwnd || !IsWindow(hwnd)) return;
        ShowWindow(hwnd, SW_MAXIMIZE);
        SetForegroundWindow(hwnd);
    }

    void minimizeWindow(HWND hwnd) {
        if (!hwnd || !IsWindow(hwnd)) return;
        ShowWindow(hwnd, SW_MINIMIZE);
    }

    void closeWindow(HWND hwnd) {
        if (!hwnd || !IsWindow(hwnd)) return;
        /* Post, do not send: a busy or hung program must not freeze the bar. */
        PostMessage(hwnd, WM_CLOSE, 0, 0);
    }


    HWND getActiveWindow() {
        return GetForegroundWindow();
    }

    ULONGLONG fetchWindowTimestamp(HWND hwnd) {
    return getWindowTimestamp(hwnd);
}
};

/* ============================================================================
 * Show Desktop
 *
 * The desktop of this shell is not Explorer's: desk_viewer.exe draws a GTK
 * window inside the wallpaper WorkerW, and this task bar is the other half of
 * the shell. A Show Desktop that minimised everything in sight would hide the
 * very thing it is meant to reveal, so both halves are excluded, together with
 * the shell's own plumbing windows (Progman, WorkerW, the tray windows).
 * Pressing the button again brings back exactly the windows that were put away.
 * ========================================================================== */
static bool window_class_is (HWND hwnd, const char *name)
{
    char cls[64] = {0};
    if (!GetClassNameA (hwnd, cls, sizeof cls))
        return false;

    return g_strcmp0 (cls, name) == 0;
}

static bool is_desktop_window (HWND hwnd)
{
    static const char *const names[] = {
        "Progman", "WorkerW", "SHELLDLL_DefView", "Shell_TrayWnd",
        "Shell_SecondaryTrayWnd", "Shell_InputSwitchTopLevelWindow",
        "TaskListThumbnailWnd", "tooltips_class32", "SysShadow"
    };

    for (const char *name : names)
        if (window_class_is (hwnd, name))
            return true;

    return false;
}

/* Lower-case image name of the process that owns a window, "" if unknown. */
static std::string process_image_name (DWORD pid)
{
    std::string name;

    HANDLE process = OpenProcess (PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process)
        return name;

    wchar_t wide[MAX_PATH] = {0};
    DWORD length = MAX_PATH;

    if (QueryFullProcessImageNameW (process, 0, wide, &length))
    {
        gchar *utf8 = g_utf16_to_utf8 (reinterpret_cast<gunichar2*>(wide), -1,
                                       NULL, NULL, NULL);
        if (utf8)
        {
            const gchar *base = g_strrstr (utf8, "\\");
            name = base ? base + 1 : utf8;

            for (char &c : name)
                c = (char)g_ascii_tolower (c);

            g_free (utf8);
        }
    }

    CloseHandle (process);
    return name;
}

/* The components that make up the shell itself. They stay on screen; everything
 * else is what Show Desktop clears away. */
static bool is_shell_component (HWND hwnd)
{
    DWORD pid = 0;
    GetWindowThreadProcessId (hwnd, &pid);

    if (!pid || pid == GetCurrentProcessId ())
        return true;

    static const char *const names[] = {
        "desk_viewer.exe", "shellbar.exe", "autostart_loader.exe", "splash.exe"
    };

    std::string image = process_image_name (pid);
    if (image.empty ())
        return false;

    for (const char *name : names)
        if (image == name)
            return true;

    return false;
}

class ShowDesktop
{
public:
    /* Puts every application window away, or brings back the windows that the
     * previous call put away. */
    void toggle ()
    {
        if (shown_)
            restore ();
        else
            hide_all ();
    }

    bool isShown () const { return shown_; }

private:
    struct Hidden
    {
        HWND hwnd;
        bool wasHidden;  /* hidden instead of minimised */
    };

    std::vector<Hidden> hidden_;
    bool shown_ = false;

    static BOOL CALLBACK collect_windows (HWND hwnd, LPARAM lparam)
    {
        auto *targets = reinterpret_cast<std::vector<HWND>*> (lparam);

        if (!IsWindowVisible (hwnd) || IsIconic (hwnd))
            return TRUE;                 /* already out of the way */
        if (GetWindow (hwnd, GW_OWNER) != NULL)
            return TRUE;                 /* owned dialogs follow their owner */
        if (GetParent (hwnd) != NULL)
            return TRUE;                 /* reparented: the desktop viewer, app bars */
        if (GetWindowLongPtrW (hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW)
            return TRUE;                 /* never had a task bar button */
        if (is_desktop_window (hwnd) || is_shell_component (hwnd))
            return TRUE;                 /* the shell has to stay visible */

        targets->push_back (hwnd);
        return TRUE;
    }

    void hide_all ()
    {
        hidden_.clear ();

        std::vector<HWND> targets;
        EnumWindows (collect_windows, reinterpret_cast<LPARAM> (&targets));

        for (HWND hwnd : targets)
        {
            if (GetWindowLongPtrW (hwnd, GWL_STYLE) & WS_MINIMIZEBOX)
            {
                ShowWindow (hwnd, SW_MINIMIZE);
                hidden_.push_back ({hwnd, false});
            }
            else
            {
                /* A fixed-size dialog or tool window has no minimise box, so it
                   is hidden instead and shown again on the way back. */
                ShowWindow (hwnd, SW_HIDE);
                hidden_.push_back ({hwnd, true});
            }
        }

        shown_ = true;
    }

    void restore ()
    {
        for (auto it = hidden_.rbegin (); it != hidden_.rend (); ++it)
        {
            if (!IsWindow (it->hwnd))
                continue;                /* closed while the desktop was up */

            ShowWindow (it->hwnd, it->wasHidden ? SW_SHOW : SW_RESTORE);
        }

        hidden_.clear ();
        shown_ = false;
    }
};

gchar* get_executable_directory() { return win_executable_dir(); }

void create_directory_recursive(const gchar* path) {
    if (g_file_test(path, G_FILE_TEST_EXISTS)) {
        return;
    }
    
    gchar* parent = g_path_get_dirname(path);
    if (g_strcmp0(parent, path) != 0) {
        create_directory_recursive(parent);
    }
    g_free(parent);
    
    CreateDirectoryA(path, NULL);
}

void copy_file_with_directories(const gchar* src_path, const gchar* dest_path) {
    // Create destination directory if it doesn't exist
    gchar* dest_dir = g_path_get_dirname(dest_path);
    create_directory_recursive(dest_dir);
    g_free(dest_dir);
    
    // Copy the file
    CopyFileA(src_path, dest_path, FALSE);
}

void copy_directory_contents(const gchar* src_dir, const gchar* dest_dir) {
    GDir* dir = g_dir_open(src_dir, 0, NULL);
    if (!dir) return;
    
    const gchar* entry;
    while ((entry = g_dir_read_name(dir))) {
        gchar* src_path = g_build_filename(src_dir, entry, NULL);
        gchar* dest_path = g_build_filename(dest_dir, entry, NULL);
        
        if (g_file_test(src_path, G_FILE_TEST_IS_DIR)) {
            // Recursively copy subdirectory
            create_directory_recursive(dest_path);
            copy_directory_contents(src_path, dest_path);
        } else {
            // Copy file
            copy_file_with_directories(src_path, dest_path);
        }
        
        g_free(src_path);
        g_free(dest_path);
    }
    
    g_dir_close(dir);
}

void merge_start_menu_folders() {
    gchar* exe_dir = get_executable_directory();
    gchar* local_programs_dir = g_build_filename(exe_dir, "Programs", NULL);
    
    // Create the local Programs directory
    create_directory_recursive(local_programs_dir);
    
    // Copy system-wide programs
    gchar programdata_path[MAX_PATH];
    if (GetEnvironmentVariableA("ProgramData", programdata_path, MAX_PATH)) {
        gchar* system_start_menu = g_build_filename(programdata_path, "Microsoft", "Windows", "Start Menu", "Programs", NULL);
        if (g_file_test(system_start_menu, G_FILE_TEST_IS_DIR)) {
            copy_directory_contents(system_start_menu, local_programs_dir);
        }
        g_free(system_start_menu);
    }
    
    // Copy user-specific programs
    gchar* user_start_menu = g_build_filename(g_get_home_dir(), "AppData", "Roaming", "Microsoft", "Windows", "Start Menu", "Programs", NULL);
    if (g_file_test(user_start_menu, G_FILE_TEST_IS_DIR)) {
        copy_directory_contents(user_start_menu, local_programs_dir);
    }
    g_free(user_start_menu);
    
    g_free(exe_dir);
    g_free(local_programs_dir);
}


gboolean on_menuitem_button_press(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    if (event->type == GDK_BUTTON_PRESS && event->button == 3) { // Right-click
        const gchar *link_path = (const gchar *)g_object_get_data(G_OBJECT(widget), "link_path");
        if (!link_path) return FALSE;

        GtkWidget *menu = gtk_menu_new();
        GtkWidget *pin_item = gtk_menu_item_new_with_label("Pin to Desktop");
        GtkWidget *pin_fav_item = gtk_menu_item_new_with_label("Pin to Favorites");

        g_signal_connect(pin_item, "activate", G_CALLBACK(+[] (GtkMenuItem*, gpointer user_data) {
            const gchar *src = (const gchar*)user_data;
            std::string desktop = get_user_desktop_path();
            if (!desktop.empty()) {
                gchar *filename = g_path_get_basename(src);
                gchar *dest_path = g_build_filename(desktop.c_str(), filename, NULL);
                CopyFileA(src, dest_path, FALSE);
                g_free(dest_path);
                g_free(filename);
            }
        }), (gpointer)link_path);


        g_signal_connect(pin_fav_item, "activate", G_CALLBACK(+[] (GtkMenuItem*, gpointer user_data) {
            const gchar *src = (const gchar*)user_data;
            char userPath[MAX_PATH];
            if (SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, userPath) == S_OK) {
                std::string favlinks = std::string(userPath) + "\\FavLinks";
                CreateDirectoryA(favlinks.c_str(), NULL); // ensure exists
                gchar *filename = g_path_get_basename(src);
                gchar *dest_path = g_build_filename(favlinks.c_str(), filename, NULL);
                CopyFileA(src, dest_path, FALSE);
                g_free(dest_path);
                g_free(filename);
            }
        }), (gpointer)link_path);

 gtk_widget_add_events(pin_item, GDK_BUTTON_PRESS_MASK); // Add event mask
 gtk_widget_add_events(pin_fav_item, GDK_BUTTON_PRESS_MASK);

        gtk_menu_shell_append(GTK_MENU_SHELL(menu), pin_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), pin_fav_item);

        // Popped up menus belong to nobody: destroy them once they close, or
        // every right click on a Start menu entry leaked the whole menu.
        g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
        gtk_widget_show_all(menu);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent*)event);
        return TRUE;
    }
    return FALSE;
}


// TaskBar class modifications
class TaskBar {
private:
    GtkWidget *window;
    GtkWidget *box;
    GtkWidget *start_button;   // #applicationmenu-button, like the Xfce app menu
    GtkWidget *start_menu;     // the popup behind that button
    GtkWidget *tasklist_box;   // .tasklist, holds the window buttons
    WindowManager winManager;
    std::vector<GtkWidget*> buttons;
    bool contextMenuOpen;  // New flag
    GtkWidget *clock_label;  // New member for clock
    GtkWidget *clock_event_box;  // Click target around the clock label
    GtkWidget *calendar_popover;
    GtkWidget *calendar;
    GtkWidget *calendar_heading;
    GtkWidget *show_desktop_button;
    ShowDesktop show_desktop;
    GtkWidget *clock_box;      // the clock, so the settings can hide it

    /* Taskbar options, the same four Windows 95 offered in its properties
     * sheet.  Written to %APPDATA%\shellbar\taskbar.conf. */
    struct TaskbarSettings {
        bool always_on_top;
        bool auto_hide;
        int icon_mode;      // 0 = normal (24 px), 1 = small (16 px), 2 = none
        bool show_clock;
    };
    TaskbarSettings settings;
    bool auto_hidden;
    bool properties_open;
    GtkWidget *properties_dialog;

    /* AppBar registration. Windows keeps maximised windows clear of the
     * taskbar only if the bar announces its edge through SHAppBarMessage();
     * without it, maximised windows size themselves to the whole screen and
     * end up hidden behind this window. */
    APPBARDATA appbar;
    bool appbar_registered;

    /* AppBar callback. The shell sends ABN_* notifications to the registered
     * window; GTK does not know that message, so the window procedure is
     * subclassed and everything except this one message is passed on. */
    UINT appbar_message;
    WNDPROC original_wndproc;
    bool wndproc_subclassed;
    bool appbar_reapply_pending;
    bool hidden_for_fullscreen;
    bool layout_update_pending;
    bool layout_handlers_installed;

    static inline TaskBar *s_instance = NULL;

    /* WinEvent hooks: the shell reports window creation, destruction, showing
     * and foreground changes, instead of the bar asking for the whole window
     * list 20 times a second. */
    HWINEVENTHOOK window_hook;
    HWINEVENTHOOK foreground_hook;

    static inline TaskBar *s_hooked = NULL;
    static inline gint s_windows_dirty = 0;
    static inline gint s_foreground_dirty = 0;
    static inline gint s_update_scheduled = 0;

    HWND native_window_handle() {
        GdkWindow *gdk_window = gtk_widget_get_window(window);
        if (!gdk_window)
            return NULL;
        return (HWND)gdk_win32_window_get_handle(gdk_window);
    }

    /* Reserve the strip along the bottom of the monitor the bar lives on.
     * ABM_QUERYPOS lets the shell adjust the rectangle around bars already on
     * that edge; the result is pinned back to the bottom because this bar
     * replaces the taskbar instead of stacking next to it. */
    /* Current height of the bar in GTK coordinates. Taken from the preferred
     * height rather than a hardcoded 30 so a DPI or scale change is followed;
     * the allocation can still be stale when this runs right after realize. */
    int bar_height() {
        int natural = 0;
        gtk_widget_get_preferred_height(window, NULL, &natural);
        if (natural <= 0)
            natural = 30;
        return natural;
    }

    void appbar_update_position() {
        if (!appbar_registered)
            return;

        HWND hwnd = native_window_handle();
        if (!hwnd)
            return;

        const int height = bar_height();

        RECT rc = {0, 0, GetSystemMetrics(SM_CXSCREEN), GetSystemMetrics(SM_CYSCREEN)};
        MONITORINFO monitor_info;
        monitor_info.cbSize = sizeof(MONITORINFO);
        HMONITOR monitor = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
        if (monitor && GetMonitorInfoW(monitor, &monitor_info))
            rc = monitor_info.rcMonitor;

        /* Auto hidden: only the two pixels that stay on screen are reserved,
           so maximised windows use the space. */
        const int reserved = auto_hidden ? 2 : height;
        rc.top = rc.bottom - reserved;

        appbar.cbSize = sizeof(APPBARDATA);
        appbar.hWnd = hwnd;
        appbar.uEdge = ABE_BOTTOM;
        appbar.rc = rc;
        SHAppBarMessage(ABM_QUERYPOS, &appbar);
        appbar.rc.top = appbar.rc.bottom - reserved;
        SHAppBarMessage(ABM_SETPOS, &appbar);

        /* Move through GTK so its cached geometry follows the Win32 window.
           The window keeps its full height while hidden; only its position
           changes, so its buttons stay laid out. */
        gtk_window_resize(GTK_WINDOW(window),
                          appbar.rc.right - appbar.rc.left, height);
        gtk_window_move(GTK_WINDOW(window), appbar.rc.left,
                        auto_hidden ? appbar.rc.bottom - 2 : appbar.rc.top);
    }

    void appbar_register() {
        if (appbar_registered)
            return;

        HWND hwnd = native_window_handle();
        if (!hwnd)
            return;

        /* Without a callback message the shell has no way to report a moved
         * work area, a state change or a fullscreen app. */
        appbar_message = WM_APP + 101;
        install_appbar_wndproc(hwnd);

        appbar = {};
        appbar.cbSize = sizeof(APPBARDATA);
        appbar.hWnd = hwnd;
        appbar.uCallbackMessage = appbar_message;

        if (!SHAppBarMessage(ABM_NEW, &appbar)) {
            std::cerr << "SHAppBarMessage(ABM_NEW) failed" << std::endl;
            remove_appbar_wndproc();
            return;
        }

        appbar_registered = true;
        appbar_update_position();
    }

    void appbar_remove() {
        remove_appbar_wndproc();

        if (!appbar_registered)
            return;

        appbar.cbSize = sizeof(APPBARDATA);
        SHAppBarMessage(ABM_REMOVE, &appbar);
        appbar_registered = false;
    }

    /* Subclassing keeps the AppBar notification on the real window: Windows
     * identifies an AppBar by its window, and this way the shell's messages
     * arrive here instead of being dropped by GTK's window procedure. */
    bool install_appbar_wndproc(HWND hwnd) {
        if (wndproc_subclassed)
            return true;

        SetLastError(0);
        LONG_PTR previous = SetWindowLongPtrW(hwnd, GWLP_WNDPROC,
                                             (LONG_PTR)appbar_window_proc);
        if (previous == 0 && GetLastError() != 0) {
            std::cerr << "SetWindowLongPtrW(GWLP_WNDPROC) failed: "
                      << GetLastError() << std::endl;
            return false;
        }

        original_wndproc = (WNDPROC)previous;
        wndproc_subclassed = true;
        return true;
    }

    void remove_appbar_wndproc() {
        if (!wndproc_subclassed)
            return;

        HWND hwnd = native_window_handle();
        if (hwnd && IsWindow(hwnd) && original_wndproc)
            SetWindowLongPtrW(hwnd, GWLP_WNDPROC, (LONG_PTR)original_wndproc);

        original_wndproc = NULL;
        wndproc_subclassed = false;
    }

    static LRESULT CALLBACK appbar_window_proc(HWND hwnd, UINT message,
                                               WPARAM wparam, LPARAM lparam) {
        TaskBar *taskbar = s_instance;

        if (taskbar && taskbar->wndproc_subclassed && message == taskbar->appbar_message) {
            /* wParam is the notification code, lParam carries its state. */
            switch (wparam) {
            case ABN_POSCHANGED:
            case ABN_STATECHANGE:
                taskbar->schedule_appbar_reapply();
                break;
            case ABN_FULLSCREENAPP:
                taskbar->on_fullscreen_app(lparam != 0);
                break;
            default:
                break;
            }
            return 0;
        }

        /* Everything else belongs to GTK; dropping it would freeze the bar. */
        if (taskbar && taskbar->original_wndproc)
            return CallWindowProcW(taskbar->original_wndproc, hwnd, message,
                                   wparam, lparam);
        return DefWindowProcW(hwnd, message, wparam, lparam);
    }

    /* The callback runs inside GTK's message dispatch, so the actual move is
     * deferred to the main loop instead of calling SetWindowPos from there. */
    void schedule_appbar_reapply() {
        if (appbar_reapply_pending)
            return;
        appbar_reapply_pending = true;
        g_idle_add(apply_appbar_reapply, this);
    }

    static gboolean apply_appbar_reapply(gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        if (taskbar) taskbar->appbar_reapply_pending = false;
        if (!taskbar || taskbar != s_instance)
            return G_SOURCE_REMOVE;
        taskbar->appbar_update_position();
        return G_SOURCE_REMOVE;
    }

    /* Explorer hides the bar while an application is fullscreen and brings it
     * back when it leaves fullscreen; the reservation stays in place either
     * way, so maximised windows keep their work area. */
    void on_fullscreen_app(bool fullscreen) {
        if (fullscreen) {
            if (!hidden_for_fullscreen) {
                hidden_for_fullscreen = true;
                gtk_widget_hide(window);
            }
            return;
        }

        if (hidden_for_fullscreen) {
            hidden_for_fullscreen = false;
            gtk_widget_show_all(window);
            schedule_appbar_reapply();
        }
    }


    static void on_window_destroyed(GtkWidget *widget, gpointer user_data) {
        (void)widget;
        TaskBar *taskbar = static_cast<TaskBar *>(user_data);
        if (taskbar) {
            taskbar->remove_event_hooks();
            taskbar->appbar_remove();
            if (s_instance == taskbar)
                s_instance = NULL;
        }
        /* Nothing is left to show.  Without this the timers keep running
           against destroyed widgets. */
        gtk_main_quit();
    }

    /* Monitor layout and DPI changes move the reserved strip and change its
     * pixel height. The screen handlers are connected with this window as the
     * ``gobject``, so they disconnect themselves when the bar dies. */
    void install_layout_handlers() {
        if (layout_handlers_installed)
            return;
        layout_handlers_installed = true;

        /* The handlers are connected with the window as their gobject, so they
           need a way back to the bar from that window. */
        g_object_set_data(G_OBJECT(window), "taskbar", this);

        GdkScreen *screen = gtk_widget_get_screen(window);
        if (screen) {
            g_signal_connect_object(screen, "monitors-changed",
                                    G_CALLBACK(on_layout_changed), window, G_CONNECT_AFTER);
            g_signal_connect_object(screen, "size-changed",
                                    G_CALLBACK(on_layout_changed), window, G_CONNECT_AFTER);
        }
        g_signal_connect_object(window, "notify::scale-factor",
                                G_CALLBACK(on_layout_changed), window, G_CONNECT_AFTER);
    }

    static void on_layout_changed(GObject *object, GParamSpec *pspec, gpointer user_data) {
        (void)object;
        (void)pspec;
        GtkWidget *window_widget = GTK_WIDGET(user_data);
        TaskBar *taskbar = (TaskBar*)g_object_get_data(G_OBJECT(window_widget), "taskbar");
        if (taskbar)
            taskbar->schedule_layout_update();
    }

    void schedule_layout_update() {
        if (layout_update_pending)
            return;
        layout_update_pending = true;
        g_idle_add(apply_layout_update, this);
    }

    static gboolean apply_layout_update(gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        if (taskbar) taskbar->layout_update_pending = false;
        if (!taskbar || taskbar != s_instance)
            return G_SOURCE_REMOVE;

        /* Full width of the monitor the bar ended up on, then the AppBar
         * reservation for the new height and position. */
        int screen_width = 0;
        gtkui_screen_size(&screen_width, NULL);
        if (screen_width > 0)
            gtk_window_resize(GTK_WINDOW(taskbar->window), screen_width,
                              taskbar->bar_height());

        taskbar->appbar_update_position();
        return G_SOURCE_REMOVE;
    }


    /* Hooks need the message loop of the thread that installs them, not a
     * window handle, but they are installed next to the AppBar registration in
     * show() so both start together. */
    void install_event_hooks() {
        if (window_hook || foreground_hook)
            return;

        s_hooked = this;

        /* CREATE, DESTROY, SHOW and HIDE are consecutive values, so one range
         * hook covers all four. HIDE is included because a window can be
         * hidden without being destroyed and would otherwise linger in the
         * list. The events also fire for child objects (menus, buttons); the
         * callback filters those. */
        window_hook = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_HIDE,
                                      NULL, on_win_event, 0, 0,
                                      WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
        foreground_hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND,
                                          NULL, on_win_event, 0, 0,
                                          WINEVENT_OUTOFCONTEXT);

        if (!window_hook && !foreground_hook) {
            std::cerr << "SetWinEventHook failed" << std::endl;
            s_hooked = NULL;
        }
    }

    void remove_event_hooks() {
        remove_appbar_wndproc();

        if (window_hook) {
            UnhookWinEvent(window_hook);
            window_hook = NULL;
        }
        if (foreground_hook) {
            UnhookWinEvent(foreground_hook);
            foreground_hook = NULL;
        }
        if (s_hooked == this)
            s_hooked = NULL;
    }

    /* Out-of-context callbacks arrive while GTK dispatches Windows messages;
     * creating or destroying widgets there is not safe. They only raise a flag
     * and let the GTK main loop do the work through an idle source. */
    static void CALLBACK on_win_event(HWINEVENTHOOK hook, DWORD event, HWND hwnd,
                                      LONG id_object, LONG id_child,
                                      DWORD id_thread, DWORD event_time) {
        (void)hook;
        (void)id_thread;
        (void)event_time;

        if (event == EVENT_SYSTEM_FOREGROUND) {
            g_atomic_int_set(&s_foreground_dirty, 1);
            schedule_update();
            return;
        }

        /* Only an unowned top-level window gets a taskbar button. */
        if (id_object != OBJID_WINDOW || id_child != CHILDID_SELF)
            return;
        if (!hwnd || !IsWindow(hwnd) || GetAncestor(hwnd, GA_ROOT) != hwnd)
            return;

        g_atomic_int_set(&s_windows_dirty, 1);
        schedule_update();
    }

    /* Window changes usually arrive as a burst; one pending idle source is
     * enough to fold them into a single refresh. */
    static void schedule_update() {
        if (!g_atomic_int_compare_and_exchange(&s_update_scheduled, 0, 1))
            return;
        g_idle_add(update_from_events, NULL);
    }

    static gboolean update_from_events(gpointer user_data) {
        (void)user_data;
        g_atomic_int_set(&s_update_scheduled, 0);

        TaskBar *taskbar = s_hooked;
        if (!taskbar)
            return G_SOURCE_REMOVE;

        const bool windows_dirty =
            g_atomic_int_compare_and_exchange(&s_windows_dirty, 1, 0) != 0;
        const bool foreground_dirty =
            g_atomic_int_compare_and_exchange(&s_foreground_dirty, 1, 0) != 0;

        if (taskbar->contextMenuOpen) {
            /* The menu owns the buttons right now; put the flags back so the
             * next event or the safety timer retries. */
            if (windows_dirty)
                g_atomic_int_set(&s_windows_dirty, 1);
            if (foreground_dirty)
                g_atomic_int_set(&s_foreground_dirty, 1);
            return G_SOURCE_REMOVE;
        }

        taskbar->apply_window_changes(windows_dirty);
        return G_SOURCE_REMOVE;
    }


    /* --- Clock calendar ------------------------------------------------- */

    void update_calendar_heading() {
        if (!calendar || !calendar_heading)
            return;

        guint year = 0, month = 0, day = 0;
        gtk_calendar_get_date(GTK_CALENDAR(calendar), &year, &month, &day);

        static const char *const names[] = {
            "January", "February", "March", "April", "May", "June",
            "July", "August", "September", "October", "November", "December"
        };

        char buffer[64];
        g_snprintf(buffer, sizeof(buffer), "%s %u", names[month % 12], year);
        gtk_label_set_text(GTK_LABEL(calendar_heading), buffer);
    }

    void shift_calendar_month(int delta) {
        if (!calendar)
            return;

        guint year = 0, month = 0, day = 0;
        gtk_calendar_get_date(GTK_CALENDAR(calendar), &year, &month, &day);

        int m = (int)month + delta;
        int y = (int)year;
        while (m < 0)  { m += 12; y--; }
        while (m > 11) { m -= 12; y++; }

        gtk_calendar_select_month(GTK_CALENDAR(calendar), (guint)m, (guint)y);
        update_calendar_heading();
    }

    void set_calendar_to_today() {
        if (!calendar)
            return;

        time_t raw_time;
        time(&raw_time);
        struct tm *now = localtime(&raw_time);
        if (!now)
            return;

        gtk_calendar_select_month(GTK_CALENDAR(calendar), (guint)now->tm_mon,
                                  (guint)(now->tm_year + 1900));
        gtk_calendar_select_day(GTK_CALENDAR(calendar), (guint)now->tm_mday);
        update_calendar_heading();
    }

    static void on_calendar_shift_clicked(GtkButton *button, gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        if (!taskbar)
            return;

        const int delta = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(button), "delta"));
        taskbar->shift_calendar_month(delta);
    }

    static gboolean on_calendar_key_press(GtkWidget *widget, GdkEventKey *event,
                                          gpointer user_data) {
        (void)widget;
        TaskBar *taskbar = (TaskBar*)user_data;
        if (taskbar && taskbar->calendar_popover && event->keyval == GDK_KEY_Escape) {
            gtk_popover_popdown(GTK_POPOVER(taskbar->calendar_popover));
            return TRUE;
        }
        return FALSE;
    }

    void build_calendar_popover(GtkWidget *anchor) {
        calendar_popover = gtk_popover_new(anchor);
        gtk_popover_set_position(GTK_POPOVER(calendar_popover), GTK_POS_TOP);
        gtk_popover_set_modal(GTK_POPOVER(calendar_popover), FALSE);

        GtkWidget *content = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(content), 6);
        gtk_container_add(GTK_CONTAINER(calendar_popover), content);

        GtkWidget *nav = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        GtkWidget *previous = gtk_button_new_with_label("<");
        GtkWidget *next = gtk_button_new_with_label(">");
        gtk_widget_set_size_request(previous, 28, -1);
        gtk_widget_set_size_request(next, 28, -1);
        gtk_widget_set_tooltip_text(previous, "Previous month");
        gtk_widget_set_tooltip_text(next, "Next month");

        calendar_heading = gtk_label_new("");
        gtk_widget_set_hexpand(calendar_heading, TRUE);

        g_object_set_data(G_OBJECT(previous), "delta", GINT_TO_POINTER(-1));
        g_object_set_data(G_OBJECT(next), "delta", GINT_TO_POINTER(1));
        g_signal_connect(previous, "clicked", G_CALLBACK(on_calendar_shift_clicked), this);
        g_signal_connect(next, "clicked", G_CALLBACK(on_calendar_shift_clicked), this);

        gtk_box_pack_start(GTK_BOX(nav), previous, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(nav), calendar_heading, TRUE, TRUE, 0);
        gtk_box_pack_end(GTK_BOX(nav), next, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(content), nav, FALSE, FALSE, 0);

        calendar = gtk_calendar_new();
        /* No heading: the label and arrows above replace the built-in ones,
           so there is exactly one way to change the month. */
        gtk_calendar_set_display_options(GTK_CALENDAR(calendar),
                                         (GtkCalendarDisplayOptions)
                                         (GTK_CALENDAR_SHOW_DAY_NAMES |
                                          GTK_CALENDAR_SHOW_WEEK_NUMBERS));
        gtk_box_pack_start(GTK_BOX(content), calendar, TRUE, TRUE, 0);

        gtk_widget_add_events(calendar, GDK_KEY_PRESS_MASK);
        g_signal_connect(calendar, "key-press-event", G_CALLBACK(on_calendar_key_press), this);

        gtk_widget_show_all(content);
    }

    void toggle_calendar(GtkWidget *anchor) {
        if (calendar_popover && gtk_widget_get_visible(calendar_popover)) {
            gtk_popover_popdown(GTK_POPOVER(calendar_popover));
            return;
        }

        if (!calendar_popover)
            build_calendar_popover(anchor);

        set_calendar_to_today();
        gtk_popover_popup(GTK_POPOVER(calendar_popover));
    }

    static gboolean on_clock_clicked(GtkWidget *widget, GdkEventButton *event,
                                     gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        if (!taskbar || event->button != 1)
            return FALSE;

        taskbar->toggle_calendar(widget);
        return TRUE;
    }

    static gboolean update_clock(gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        time_t raw_time;
        struct tm *time_info;
        char buffer[32];

        time(&raw_time);
        time_info = localtime(&raw_time);
        strftime(buffer, sizeof(buffer), "%I:%M %p", time_info);

        gtk_label_set_text(GTK_LABEL(taskbar->clock_label), buffer);
        return G_SOURCE_CONTINUE;
    }

    
    // Every handler below reads the target window from the widget itself, so no
    // per-button / per-menu-item heap allocation is involved (and none can leak).

    static HWND window_from_widget(GtkWidget *widget) {
        return (HWND)g_object_get_data(G_OBJECT(widget), "hwnd");
    }

    static void on_maximize_clicked(GtkMenuItem *menuitem, gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)g_object_get_data(G_OBJECT(menuitem), "taskbar");
        if (!taskbar) return;
        taskbar->winManager.maximizeWindow(window_from_widget(GTK_WIDGET(menuitem)));
    }

    static void on_minimize_clicked(GtkMenuItem *menuitem, gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)g_object_get_data(G_OBJECT(menuitem), "taskbar");
        if (!taskbar) return;
        taskbar->winManager.minimizeWindow(window_from_widget(GTK_WIDGET(menuitem)));
    }

    static void on_close_clicked(GtkMenuItem *menuitem, gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)g_object_get_data(G_OBJECT(menuitem), "taskbar");
        if (!taskbar || !IsWindow(window_from_widget(GTK_WIDGET(menuitem)))) return;
        taskbar->winManager.closeWindow(window_from_widget(GTK_WIDGET(menuitem)));
    }

    static gboolean on_button_press_event(GtkWidget *widget, GdkEventButton *event, gpointer user_data) {
    TaskBar *taskbar = (TaskBar*)g_object_get_data(G_OBJECT(widget), "taskbar");
    HWND hwnd = window_from_widget(widget);
    if (!taskbar || !hwnd) return FALSE;

    if (event->button == 3) { // Right click
        taskbar->show_context_menu(widget, event, hwnd);
        return TRUE; // Consume the event
    } else if (event->button == 1) { // Left click
        ShowWindow(hwnd, SW_RESTORE); // Restore if minimized
        SetForegroundWindow(hwnd); // Bring to front
        /* Keep the toggle in step with the window: the press may have
         * unchecked a button that stays focused. */
        if (GTK_IS_TOGGLE_BUTTON(widget))
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(widget), TRUE);
        return TRUE; // Consume the event
    }
    return FALSE; // Not consumed
}

 static void on_menu_deactivate(GtkMenuShell *menushell, gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        if (taskbar) {
            taskbar->contextMenuOpen = false;
            // The menu itself is destroyed by the "selection-done" handler;
            // refresh right away instead of waiting for the safety timer.
            TaskBar::schedule_update();
        }
    }


     void show_context_menu(GtkWidget *widget, GdkEventButton *event, HWND hwnd) {
        contextMenuOpen = true;  // Set flag when menu opens
        
        GtkWidget *menu = gtk_menu_new();
        
        GtkWidget *minimize_item = gtk_menu_item_new_with_label("Minimize");
        GtkWidget *maximize_item = gtk_menu_item_new_with_label("Maximize");
        GtkWidget *close_item = gtk_menu_item_new_with_label("Close");
        
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), minimize_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), maximize_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), close_item);
        
        GtkWidget *items[] = { minimize_item, maximize_item, close_item };
        for (GtkWidget *item : items) {
            g_object_set_data(G_OBJECT(item), "taskbar", this);
            g_object_set_data(G_OBJECT(item), "hwnd", hwnd);
        }
        
        g_signal_connect(minimize_item, "activate", G_CALLBACK(on_minimize_clicked), NULL);
        g_signal_connect(maximize_item, "activate", G_CALLBACK(on_maximize_clicked), NULL);
        g_signal_connect(close_item, "activate", G_CALLBACK(on_close_clicked), NULL);
        
        g_signal_connect(menu, "deactivate", G_CALLBACK(on_menu_deactivate), this);
        // A popped up menu is not owned by anything, so it has to be destroyed
        // once it closes; otherwise every right click leaked a GtkMenu and its
        // three GtkMenuItems for the lifetime of the shell.
        g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);

        gtk_widget_show_all(menu);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent*)event);
    }

    /* Brings the buttons in line with the window list. full_refresh == false
     * means "only the focus moved", which skips the EnumWindows pass. Only a
     * changed set of windows needs new buttons (and new icon extraction); a
     * focus change just re-tags the existing ones. */
    void apply_window_changes(bool full_refresh) {
        if (contextMenuOpen) return;

        if (full_refresh && winManager.windowsChanged()) {
            refreshButtons();
            return;
        }
        if (winManager.activeWindowChanged()) {
            updateActiveButton();
        }
    }

    /* Safety net only: the WinEvent hooks do the real work. A hook that Windows
     * stops delivering (shell restart, session change) would otherwise leave
     * stale buttons behind. */
    static gboolean update_list(gpointer user_data) {
        TaskBar *taskbar = (TaskBar*)user_data;
        if (taskbar) taskbar->apply_window_changes(true);
        return G_SOURCE_CONTINUE;
    }

    // Previous button_clicked and other callback implementations remain the same

    void launch_link_file(const gchar *file_path) {
        SHELLEXECUTEINFOW info = {0};
        info.cbSize = sizeof(info);
        info.fMask = SEE_MASK_NOASYNC;
        info.hwnd = NULL;
        info.lpVerb = L"open";
        info.lpFile = (LPCWSTR)g_utf8_to_utf16(file_path, -1, NULL, NULL, NULL);
        info.lpParameters = NULL;
        info.lpDirectory = NULL;
        info.nShow = SW_SHOWNORMAL;
        ShellExecuteExW(&info);
        g_free((gpointer) info.lpFile);
    }

    static void on_menu_item_activated(GtkMenuItem *menuitem, gpointer user_data) {
        // "link_path" is owned by the menu item (set with a g_free notify), so
        // the handler needs no copy of its own.
        const gchar *link_file_path = (const gchar *)g_object_get_data(G_OBJECT(menuitem), "link_path");
        TaskBar* taskbar = (TaskBar*)g_object_get_data(G_OBJECT(menuitem), "taskbar");
        if (taskbar && link_file_path) taskbar->launch_link_file(link_file_path);
    }

void add_shortcut_to_menu(GtkWidget *submenu, const gchar *link_file_path) {
    gchar *link_name = g_path_get_basename(link_file_path);
    gchar *display_name = g_strndup(link_name, strlen(link_name) - 4);

    // Extract icon
    GdkPixbuf *icon = extract_shell_icon(link_file_path);
    GtkWidget *image = gtk_image_new_from_pixbuf(icon);

    // Create item with icon and label
    GtkWidget *menu_item = gtkui_menu_item_with_image(display_name, image);

    g_object_set_data(G_OBJECT(menu_item), "taskbar", this);
    g_object_set_data_full(G_OBJECT(menu_item), "link_path", g_strdup(link_file_path), g_free);  // ❗ Needed!


 // Activate on left-click
    g_signal_connect(menu_item, "activate", G_CALLBACK(on_menu_item_activated), NULL);

 // Right-click context menu
    g_signal_connect(menu_item, "button-press-event", G_CALLBACK(on_menuitem_button_press), NULL);
    gtk_widget_add_events(menu_item, GDK_BUTTON_PRESS_MASK);

    gtk_menu_shell_append(GTK_MENU_SHELL(submenu), menu_item);
    gtk_widget_show(menu_item);

    g_free(link_name);
    g_free(display_name);
    if (icon) g_object_unref(icon);

}

gboolean create_submenu_for_folder(GtkWidget *menu, const gchar *folder_path,
                                   int depth = 0) {
    /* A junction or symlink can point back up the tree; stop the recursion
       before it can overflow the stack. */
    if (depth > 8) return FALSE;

    GDir *dir = g_dir_open(folder_path, 0, NULL);
    if (!dir) return FALSE;

    const gchar *entry;
    GtkWidget *submenu = gtk_menu_new();
    gboolean has_items = FALSE;

    // Extract folder icon
    GdkPixbuf *folder_icon = extract_shell_icon(folder_path);
    GtkWidget *folder_image = gtk_image_new_from_pixbuf(folder_icon);

    // Create menu item with icon
    gchar *folder_name = g_path_get_basename(folder_path);
    GtkWidget *menu_item = gtkui_menu_item_with_image(folder_name, folder_image);
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(menu_item), submenu);

    while ((entry = g_dir_read_name(dir))) {
        gchar *entry_path = g_build_filename(folder_path, entry, NULL);
        if (g_file_test(entry_path, G_FILE_TEST_IS_DIR)) {
            if (create_submenu_for_folder(submenu, entry_path, depth + 1)) {
                has_items = TRUE;
            }
        } else if (g_str_has_suffix(entry_path, ".lnk")) {
            add_shortcut_to_menu(submenu, entry_path);
            has_items = TRUE;
        }
        g_free(entry_path);
    }

    g_dir_close(dir);

    if (has_items) {
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), menu_item);
        gtk_widget_show(submenu);
        gtk_widget_show(menu_item);
        if (folder_icon) g_object_unref(folder_icon);
        return TRUE;
    } else {
        /* The submenu belongs to the item once it is set, so destroying the
           item destroys the menu too.  Destroying both is a double free. */
        gtk_widget_destroy(menu_item);
        if (folder_icon) g_object_unref(folder_icon);
        return FALSE;
    }
}

static void on_shutdown_clicked(GtkMenuItem *menuitem, gpointer user_data) {
    HANDLE hToken;
    TOKEN_PRIVILEGES tkp;

    // Get a token for this process
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &hToken))
        return;

    // Get the LUID for the shutdown privilege
    LookupPrivilegeValue(NULL, SE_SHUTDOWN_NAME, &tkp.Privileges[0].Luid);

    tkp.PrivilegeCount = 1;
    tkp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;

    // Get the shutdown privilege for this process
    BOOL adjusted = AdjustTokenPrivileges(hToken, FALSE, &tkp, 0,
                                          (PTOKEN_PRIVILEGES)NULL, 0);
    DWORD adjust_error = adjusted ? GetLastError() : ERROR_ACCESS_DENIED;

    CloseHandle(hToken);

    if (!adjusted || adjust_error != ERROR_SUCCESS)
        return;

    // Shut down the system
    ExitWindowsEx(EWX_SHUTDOWN | EWX_FORCE, SHTDN_REASON_MAJOR_APPLICATION);
}

static void on_logout_clicked(GtkMenuItem *menuitem, gpointer user_data) {
    ExitWindowsEx(EWX_LOGOFF | EWX_FORCE, SHTDN_REASON_MAJOR_APPLICATION);
}

/* The Applications menu button, styled the way Whisker Menu and the Xfce
 * application menu do it: a flat button named #applicationmenu-button with the
 * start.png icon, and a popup menu under it.  The picture already carries the
 * label, so the button adds no text and no arrow.  There is no GtkMenuBar any
 * more, so panel themes can style the button directly. */
static void on_start_button_clicked(GtkButton *button, gpointer user_data) {
    TaskBar *taskbar = (TaskBar *)user_data;
    if (!taskbar || !taskbar->start_menu) return;

    gtk_widget_show_all(taskbar->start_menu);
    gtk_menu_popup_at_widget(GTK_MENU(taskbar->start_menu), GTK_WIDGET(button),
                             GDK_GRAVITY_SOUTH_WEST, GDK_GRAVITY_NORTH_WEST, NULL);
}

/* --- Cabinet Shell programs in the Start menu ------------------------- */

/* One .lnk per program, written into Programs\Cabinet Shell.  The existing
 * folder reader turns them into menu items, so the Start menu shows the same
 * shortcuts Explorer would.  A shortcut that is already there is left alone:
 * the user may have moved or renamed it. */
struct ShellApp {
    const char *name;
    const char *exe;
};

static constexpr ShellApp shell_apps[] = {
    { "Cabinet File Browser", "cabinet.exe" },
    { "Run...",               "run.exe" },
    { "Find...",              "find.exe" },
    { "Task Manager",         "taskman.exe" },
    { "Control Panel",        "control-panel.exe" },
    { "Theme Switcher",       "theme.exe" },
    { "Monitor Settings",     "monitor-settings.exe" },
    { "Text Editor",          "textpad.exe" },
    { "Paint",                "paint.exe" },
    { "Calculator",           "calculator.exe" },
    { "Character Map",        "charmap.exe" },
    { "Volume Control",       "soundcontrol.exe" },
    { "Archive Manager",      "archiver.exe" },
    { "Image Viewer",         "imageviewer.exe" },
    { "Minesweeper",          "mines.exe" },
    { "Lint",                 "lint.exe" },
    { "Uninstall",            "uninstall.exe" },
    { "Close Cabinet Shell",  "killshell.exe" }
};

static void write_app_shortcut(const gchar *folder, const gchar *exe_dir,
                               const ShellApp &app) {
    gchar *link_name = g_strdup_printf("%s.lnk", app.name);
    gchar *link_path = g_build_filename(folder, link_name, NULL);
    g_free(link_name);

    if (g_file_test(link_path, G_FILE_TEST_EXISTS)) {
        g_free(link_path);
        return;
    }

    gchar *target = g_build_filename(exe_dir, app.exe, NULL);
    if (!g_file_test(target, G_FILE_TEST_EXISTS)) {
        g_free(target);
        g_free(link_path);
        return;
    }

    wchar_t *wide_target = win_utf8_to_wide(target);
    wchar_t *wide_link = win_utf8_to_wide(link_path);
    wchar_t *wide_dir = win_utf8_to_wide(exe_dir);

    gboolean saved = FALSE;

    if (wide_target && wide_link) {
        IShellLinkW *link = NULL;
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                       IID_IShellLinkW, (void **)&link)) && link) {
            IPersistFile *file = NULL;
            link->SetPath(wide_target);
            if (wide_dir) link->SetWorkingDirectory(wide_dir);
            link->SetIconLocation(wide_target, 0);

            if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void **)&file)) && file) {
                saved = SUCCEEDED(file->Save(wide_link, TRUE));
                file->Release();
            }
            link->Release();
        }
    }

    /* A failed save can leave an empty file behind.  The exists test above
       would then skip this program on every later start, so remove it. */
    if (!saved && wide_link)
        DeleteFileW(wide_link);

    g_free(wide_target);
    g_free(wide_link);
    g_free(wide_dir);
    g_free(target);
    g_free(link_path);
}

static void ensure_cabshell_shortcuts(const gchar *exe_dir) {
    gchar *programs = g_build_filename(exe_dir, "Programs", NULL);
    gchar *folder = g_build_filename(programs, "Cabinet Shell", NULL);
    g_mkdir_with_parents(folder, 0755);

    HRESULT hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    for (size_t i = 0; i < G_N_ELEMENTS(shell_apps); i++)
        write_app_shortcut(folder, exe_dir, shell_apps[i]);
    if (SUCCEEDED(hr)) CoUninitialize();

    g_free(folder);
    g_free(programs);
}

GtkWidget* create_start_button() {
    // Create single Applications menu
    GtkWidget *apps_menu = gtk_menu_new();
    start_menu = apps_menu;

    // Try to load the start.png image next to the executable. gtk_image_new_*
    // always returns a GtkImage, so the old GTK_IS_IMAGE() test never fell back
    // and a missing image left an empty Start button.
    GtkWidget *image = NULL;
    gchar *start_exe_dir = get_executable_directory();
    gchar *start_image_path = g_build_filename(start_exe_dir, "start.png", NULL);
    if (g_file_test(start_image_path, G_FILE_TEST_EXISTS)) {
        image = gtk_image_new_from_file(start_image_path);
    }
    g_free(start_image_path);
    g_free(start_exe_dir);

    // Use the local merged Programs folder instead of system folders
    gchar* exe_dir = get_executable_directory();
    gchar* local_programs_path = g_build_filename(exe_dir, "Programs", NULL);
    
    // Check if the merged folder exists, if not create it
    if (!g_file_test(local_programs_path, G_FILE_TEST_IS_DIR)) {
        merge_start_menu_folders();
    }
    
    /* The shell's own programs go in as real shortcuts, so the Start menu
       lists them beside the Windows programs. */
    ensure_cabshell_shortcuts(exe_dir);

    // Add the merged programs to the menu
    if (g_file_test(local_programs_path, G_FILE_TEST_IS_DIR)) {
        create_submenu_for_folder(apps_menu, local_programs_path);
    }
    
    g_free(exe_dir);
    g_free(local_programs_path);

 // --- Add Favorites inside Start menu ---
    char userProfile[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, userProfile))) {
        std::string favlinks_path = std::string(userProfile) + "\\FavLinks";

        if (!PathFileExistsA(favlinks_path.c_str())) {
            CreateDirectoryA(favlinks_path.c_str(), NULL);
        }

        if (PathFileExistsA(favlinks_path.c_str()) &&
            g_file_test(favlinks_path.c_str(), G_FILE_TEST_IS_DIR)) {

            GtkWidget *fav_submenu = gtk_menu_new();
           GDir *fav_dir = g_dir_open(favlinks_path.c_str(), 0, NULL);
gboolean has_favorites = FALSE;
if (fav_dir) {
    const gchar *entry;
    while ((entry = g_dir_read_name(fav_dir))) {
        gchar *entry_path = g_build_filename(favlinks_path.c_str(), entry, NULL);
        if (g_file_test(entry_path, G_FILE_TEST_IS_DIR)) {
            // Keep real subfolders nested, but don't add a wrapper for FavLinks itself.
           if (create_submenu_for_folder(fav_submenu, entry_path))
                has_favorites = TRUE;
        } else if (g_str_has_suffix(entry_path, ".lnk")) {
            add_shortcut_to_menu(fav_submenu, entry_path);
            has_favorites = TRUE;
        }
        g_free(entry_path);
    }
    g_dir_close(fav_dir);
}
if (has_favorites) {
     GtkWidget *fav_item = gtk_menu_item_new_with_label("★ Favorites");
     gtk_menu_item_set_submenu(GTK_MENU_ITEM(fav_item), fav_submenu);
     gtk_menu_shell_append(GTK_MENU_SHELL(apps_menu), fav_item);
     gtk_widget_show(fav_item);
} else {
    gtk_widget_destroy(fav_submenu);
            }
        }
    }


    // Run... opens the shell's command line box, as on Windows 95.
    GtkWidget *run_item;
    {
        HICON run_icon = NULL;
        HINSTANCE run_shell = LoadLibraryA("shell32.dll");
        if (run_shell) run_icon = LoadIconA(run_shell, MAKEINTRESOURCEA(24));
        if (!run_icon) run_icon = LoadIcon(NULL, IDI_APPLICATION);

        GdkPixbuf *run_pixbuf = shell_hicon_to_pixbuf(run_icon, ICON_SIZE, ICON_SIZE);
        run_item = gtkui_menu_item_with_image("Run...",
                                              gtk_image_new_from_pixbuf(run_pixbuf));
        if (run_pixbuf) g_object_unref(run_pixbuf);
        if (run_shell) FreeLibrary(run_shell);
    }
    g_object_set_data(G_OBJECT(run_item), "taskbar", this);
    g_signal_connect(run_item, "activate", G_CALLBACK(on_run_clicked), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(apps_menu), run_item);

    // Settings -> Taskbar..., the route Windows 95 used for its properties.
    {
        GtkWidget *settings_submenu = gtk_menu_new();
        GtkWidget *settings_item = gtk_menu_item_new_with_label("Settings");
        GtkWidget *properties_item = gtk_menu_item_new_with_label("Taskbar...");
        GtkWidget *themes_item = gtk_menu_item_new_with_label("Theme Settings...");
        GtkWidget *control_item = gtk_menu_item_new_with_label("Control Panel...");
        GtkWidget *monitor_item = gtk_menu_item_new_with_label("Monitor Settings...");

        g_signal_connect(themes_item, "activate",
                         G_CALLBACK(on_theme_settings_clicked), NULL);
        g_signal_connect(control_item, "activate",
                         G_CALLBACK(on_control_panel_clicked), NULL);
        g_signal_connect(monitor_item, "activate",
                         G_CALLBACK(on_monitor_settings_clicked), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(settings_submenu), themes_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(settings_submenu), control_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(settings_submenu), monitor_item);
        gtk_menu_shell_append(GTK_MENU_SHELL(settings_submenu),
                              gtk_separator_menu_item_new());

        g_object_set_data(G_OBJECT(properties_item), "taskbar", this);
        g_signal_connect(properties_item, "activate",
                         G_CALLBACK(on_taskbar_properties_clicked), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(settings_submenu), properties_item);

        gtk_menu_item_set_submenu(GTK_MENU_ITEM(settings_item), settings_submenu);
        gtk_menu_shell_append(GTK_MENU_SHELL(apps_menu), settings_item);
    }

    // Add separator
    GtkWidget *separator = gtk_separator_menu_item_new();
    gtk_menu_shell_append(GTK_MENU_SHELL(apps_menu), separator);

    // Add Logout option
    GtkWidget *logout_item;
HICON hIcon = LoadIcon(NULL, IDI_APPLICATION); // fallback icon

// Try to get native logoff icon from shell32.dll
HINSTANCE hShell32 = LoadLibrary("shell32.dll");
if (hShell32) {
    // Index 325 is usually the logoff icon, but may vary by Windows version
    hIcon = LoadIcon(hShell32, MAKEINTRESOURCE(325)); 
}

// Convert HICON to GdkPixbuf (the DIB plumbing lives in libicons).
GdkPixbuf *pixbuf = shell_hicon_to_pixbuf(hIcon, ICON_SIZE, ICON_SIZE);

// Create menu item with icon
GtkWidget *logout_image = gtk_image_new_from_pixbuf(pixbuf);
logout_item = gtkui_menu_item_with_image("Log Out", logout_image);

if (pixbuf) g_object_unref(pixbuf);
if (hShell32) FreeLibrary(hShell32);


    gtk_menu_shell_append(GTK_MENU_SHELL(apps_menu), logout_item);
    g_signal_connect(G_OBJECT(logout_item), "activate", G_CALLBACK(on_logout_clicked), NULL);

    // Add Shutdown option
GtkWidget *shutdown_item;
HICON hShutdownIcon = LoadIcon(NULL, IDI_APPLICATION); // fallback

// Try to load a shutdown-style icon from shell32.dll
HINSTANCE hShell = LoadLibrary("shell32.dll");
if (hShell) {
    // Index 329 is commonly used for shutdown power icons
    hShutdownIcon = LoadIcon(hShell, MAKEINTRESOURCE(329));
}

// Convert HICON to GdkPixbuf (the DIB plumbing lives in libicons).
GdkPixbuf *shutdown_pixbuf = shell_hicon_to_pixbuf(hShutdownIcon, ICON_SIZE, ICON_SIZE);

// Create menu item with shutdown icon
GtkWidget *shutdown_image = gtk_image_new_from_pixbuf(shutdown_pixbuf);
shutdown_item = gtkui_menu_item_with_image("Shut Down", shutdown_image);

if (shutdown_pixbuf) g_object_unref(shutdown_pixbuf);
if (hShell) FreeLibrary(hShell);
    gtk_menu_shell_append(GTK_MENU_SHELL(apps_menu), shutdown_item);
    g_signal_connect(G_OBJECT(shutdown_item), "activate", G_CALLBACK(on_shutdown_clicked), NULL);

    /* Panel button: the start.png picture only.  #applicationmenu-button is
     * the Xfce application menu, #whiskermenu-button its Whisker equivalent;
     * themes name one or both, so set the id and the flat class both. */
    GtkWidget *start = gtk_button_new();
    gtk_widget_set_name(start, "applicationmenu-button");
    GtkStyleContext *start_ctx = gtk_widget_get_style_context(start);
    gtk_style_context_add_class(start_ctx, "flat");

    /* start.png holds the text of the button, so no label and no arrow go
     * beside it.  A missing file falls back to a themed icon, never to an
     * empty button. */
    GtkWidget *start_content = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    /* A missing or damaged file leaves an empty image; use the themed icon
       then, so the button is never blank. */
    if (image == NULL ||
        gtk_image_get_storage_type(GTK_IMAGE(image)) == GTK_IMAGE_EMPTY) {
        if (image) gtk_widget_destroy(image);
        image = gtk_image_new_from_icon_name("start-here", GTK_ICON_SIZE_BUTTON);
    }
    gtk_box_pack_start(GTK_BOX(start_content), image, FALSE, FALSE, 0);
    gtk_container_add(GTK_CONTAINER(start), start_content);

    g_signal_connect(start, "clicked", G_CALLBACK(on_start_button_clicked), this);
    /* The picture has no text for a screen reader, so the button needs a
       name of its own. */
    gtk_widget_set_tooltip_text(start, "Start menu");
    atk_object_set_name(gtk_widget_get_accessible(start), "Start menu");

    return start;
}

    /* --- Taskbar settings --------------------------------------------- */

    static gchar *settings_file_path() {
        char appdata[MAX_PATH];
        if (!SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_APPDATA, NULL, 0, appdata)))
            return NULL;

        gchar *dir = g_build_filename(appdata, "shellbar", NULL);
        g_mkdir_with_parents(dir, 0755);
        gchar *path = g_build_filename(dir, "taskbar.conf", NULL);
        g_free(dir);
        return path;
    }

    void load_settings() {
        gchar *path = settings_file_path();
        if (!path)
            return;

        GKeyFile *key_file = g_key_file_new();
        if (g_key_file_load_from_file(key_file, path, G_KEY_FILE_NONE, NULL)) {
            GError *error = NULL;

            gboolean on_top = g_key_file_get_boolean(key_file, "taskbar",
                                                     "always_on_top", &error);
            if (!error) settings.always_on_top = on_top != FALSE;
            g_clear_error(&error);

            gboolean hide = g_key_file_get_boolean(key_file, "taskbar",
                                                   "auto_hide", &error);
            if (!error) settings.auto_hide = hide != FALSE;
            g_clear_error(&error);

            gboolean clock = g_key_file_get_boolean(key_file, "taskbar",
                                                    "show_clock", &error);
            if (!error) settings.show_clock = clock != FALSE;
            g_clear_error(&error);

            gint mode = g_key_file_get_integer(key_file, "taskbar",
                                               "icon_mode", &error);
            if (!error && mode >= 0 && mode <= 2) settings.icon_mode = mode;
            g_clear_error(&error);
        }
        g_key_file_free(key_file);
        g_free(path);
    }

    void save_settings() {
        gchar *path = settings_file_path();
        if (!path)
            return;

        GKeyFile *key_file = g_key_file_new();
        g_key_file_set_boolean(key_file, "taskbar", "always_on_top", settings.always_on_top);
        g_key_file_set_boolean(key_file, "taskbar", "auto_hide", settings.auto_hide);
        g_key_file_set_boolean(key_file, "taskbar", "show_clock", settings.show_clock);
        g_key_file_set_integer(key_file, "taskbar", "icon_mode", settings.icon_mode);

        gsize length = 0;
        gchar *data = g_key_file_to_data(key_file, &length, NULL);
        if (data) {
            g_file_set_contents(path, data, (gssize)length, NULL);
            g_free(data);
        }
        g_key_file_free(key_file);
        g_free(path);
    }

    /* Push the four options into the widgets.  The AppBar is updated as well,
       because auto hide changes how much of the screen the bar reserves. */
    void apply_settings(bool rebuild_buttons = true) {
        gtk_window_set_keep_above(GTK_WINDOW(window),
                                  settings.always_on_top ? TRUE : FALSE);

        HWND hwnd = native_window_handle();
        if (hwnd) {
            SetWindowPos(hwnd, settings.always_on_top ? HWND_TOPMOST : HWND_NOTOPMOST,
                         0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        }

        if (clock_box)
            gtk_widget_set_visible(clock_box, settings.show_clock ? TRUE : FALSE);

        if (!settings.auto_hide && auto_hidden)
            set_auto_hidden(false);
        else if (settings.auto_hide)
            appbar_update_position();

        if (rebuild_buttons)
            refreshButtons();
    }

    /* Slid down: the bar keeps two pixels on screen as the strip that brings
       it back, and reserves only those two pixels, so a maximised window gets
       the rest of the space.  The window keeps its full height, only its
       position changes, so the buttons do not have to be rebuilt. */
    void set_auto_hidden(bool hidden) {
        if (auto_hidden == hidden)
            return;
        auto_hidden = hidden;
        appbar_update_position();

        if (!appbar_registered) {
            int screen_width = 0, screen_height = 0;
            gtkui_screen_size(&screen_width, &screen_height);
            gtk_window_move(GTK_WINDOW(window), 0,
                            hidden ? screen_height - 2
                                   : screen_height - bar_height());
        }
    }

    static gboolean auto_hide_tick(gpointer user_data) {
        TaskBar *taskbar = (TaskBar *)user_data;
        if (!taskbar || taskbar != s_instance)
            return G_SOURCE_REMOVE;

        if (!taskbar->settings.auto_hide) {
            taskbar->set_auto_hidden(false);
            return G_SOURCE_CONTINUE;
        }

        /* Never slide away while one of the bar's own menus or dialogs is
           open, or while a menu holds the pointer grab. */
        if (taskbar->properties_open || taskbar->contextMenuOpen)
            return G_SOURCE_CONTINUE;
        if (taskbar->calendar_popover &&
            gtk_widget_get_visible(taskbar->calendar_popover))
            return G_SOURCE_CONTINUE;
        if (gtk_grab_get_current())
            return G_SOURCE_CONTINUE;

        POINT pointer;
        if (!GetCursorPos(&pointer))
            return G_SOURCE_CONTINUE;

        HMONITOR monitor = MonitorFromPoint(pointer, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO info;
        info.cbSize = sizeof(MONITORINFO);
        if (!monitor || !GetMonitorInfoW(monitor, &info))
            return G_SOURCE_CONTINUE;

        const RECT screen = info.rcMonitor;
        const bool over_bottom_edge =
            pointer.x >= screen.left && pointer.x < screen.right &&
            pointer.y >= screen.bottom - 2;

        if (taskbar->auto_hidden) {
            if (over_bottom_edge)
                taskbar->set_auto_hidden(false);
        } else if (pointer.y < screen.bottom - taskbar->bar_height()) {
            taskbar->set_auto_hidden(true);
        }

        return G_SOURCE_CONTINUE;
    }

    /* --- Taskbar properties -------------------------------------------- */

    static void on_taskbar_properties_clicked(GtkMenuItem *item, gpointer user_data) {
        TaskBar *taskbar = (TaskBar *)g_object_get_data(G_OBJECT(item), "taskbar");
        if (!taskbar)
            taskbar = (TaskBar *)user_data;
        if (taskbar)
            taskbar->open_taskbar_properties();
    }

    static void on_property_dialog_response(GtkDialog *dialog, gint response,
                                            gpointer user_data) {
        TaskBar *taskbar = (TaskBar *)user_data;
        if (!taskbar)
            return;

        if (response == GTK_RESPONSE_OK || response == GTK_RESPONSE_APPLY) {
            GtkToggleButton *always = GTK_TOGGLE_BUTTON(
                g_object_get_data(G_OBJECT(dialog), "always_on_top"));
            GtkToggleButton *autohide = GTK_TOGGLE_BUTTON(
                g_object_get_data(G_OBJECT(dialog), "auto_hide"));
            GtkToggleButton *clock = GTK_TOGGLE_BUTTON(
                g_object_get_data(G_OBJECT(dialog), "show_clock"));
            GtkToggleButton *normal = GTK_TOGGLE_BUTTON(
                g_object_get_data(G_OBJECT(dialog), "icons_normal"));
            GtkToggleButton *none = GTK_TOGGLE_BUTTON(
                g_object_get_data(G_OBJECT(dialog), "icons_none"));

            taskbar->settings.always_on_top = gtk_toggle_button_get_active(always) != FALSE;
            taskbar->settings.auto_hide = gtk_toggle_button_get_active(autohide) != FALSE;
            taskbar->settings.show_clock = gtk_toggle_button_get_active(clock) != FALSE;
            taskbar->settings.icon_mode =
                gtk_toggle_button_get_active(none) ? 2
                : (gtk_toggle_button_get_active(normal) ? 0 : 1);

            taskbar->save_settings();
            taskbar->apply_settings();
        }

        if (response == GTK_RESPONSE_OK || response == GTK_RESPONSE_CANCEL ||
            response == GTK_RESPONSE_DELETE_EVENT) {
            taskbar->properties_open = false;
            taskbar->properties_dialog = NULL;
            gtk_widget_destroy(GTK_WIDGET(dialog));
        }
    }

    void open_taskbar_properties() {
        if (properties_open && properties_dialog) {
            gtk_window_present(GTK_WINDOW(properties_dialog));
            return;
        }
        properties_open = true;

        GtkWidget *dialog = gtk_dialog_new_with_buttons(
            "Taskbar Properties", GTK_WINDOW(window),
            (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
            "OK", GTK_RESPONSE_OK, "Cancel", GTK_RESPONSE_CANCEL,
            "Apply", GTK_RESPONSE_APPLY, NULL);
        properties_dialog = dialog;

        gtk_window_set_resizable(GTK_WINDOW(dialog), FALSE);
        gtk_window_set_position(GTK_WINDOW(dialog), GTK_WIN_POS_CENTER);
        gtk_window_set_skip_taskbar_hint(GTK_WINDOW(dialog), TRUE);
        /* The bar is topmost; the sheet has to be as well. */
        gtk_window_set_keep_above(GTK_WINDOW(dialog), TRUE);

        GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
        gtk_container_set_border_width(GTK_CONTAINER(content), 10);
        gtk_box_set_spacing(GTK_BOX(content), 8);

        GtkWidget *taskbar_frame = gtk_frame_new("Taskbar");
        GtkWidget *taskbar_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(taskbar_box), 8);

        GtkWidget *always = gtk_check_button_new_with_label("Always on top");
        GtkWidget *autohide = gtk_check_button_new_with_label("Auto hide");
        GtkWidget *clock = gtk_check_button_new_with_label("Show the clock");
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(always), settings.always_on_top);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(autohide), settings.auto_hide);
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(clock), settings.show_clock);

        gtk_box_pack_start(GTK_BOX(taskbar_box), always, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(taskbar_box), autohide, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(taskbar_box), clock, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(taskbar_frame), taskbar_box);
        gtk_box_pack_start(GTK_BOX(content), taskbar_frame, FALSE, FALSE, 0);

        GtkWidget *icon_frame = gtk_frame_new("Icons in task buttons");
        GtkWidget *icon_box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
        gtk_container_set_border_width(GTK_CONTAINER(icon_box), 8);

        GtkWidget *normal = gtk_radio_button_new_with_label(NULL, "Normal");
        GtkWidget *small = gtk_radio_button_new_with_label_from_widget(
            GTK_RADIO_BUTTON(normal), "Small");
        GtkWidget *none = gtk_radio_button_new_with_label_from_widget(
            GTK_RADIO_BUTTON(normal), "None");

        if (settings.icon_mode == 0)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(normal), TRUE);
        else if (settings.icon_mode == 2)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(none), TRUE);
        else
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(small), TRUE);

        gtk_box_pack_start(GTK_BOX(icon_box), normal, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(icon_box), small, FALSE, FALSE, 0);
        gtk_box_pack_start(GTK_BOX(icon_box), none, FALSE, FALSE, 0);
        gtk_container_add(GTK_CONTAINER(icon_frame), icon_box);
        gtk_box_pack_start(GTK_BOX(content), icon_frame, FALSE, FALSE, 0);

        g_object_set_data(G_OBJECT(dialog), "always_on_top", always);
        g_object_set_data(G_OBJECT(dialog), "auto_hide", autohide);
        g_object_set_data(G_OBJECT(dialog), "show_clock", clock);
        g_object_set_data(G_OBJECT(dialog), "icons_normal", normal);
        g_object_set_data(G_OBJECT(dialog), "icons_small", small);
        g_object_set_data(G_OBJECT(dialog), "icons_none", none);

        g_signal_connect(dialog, "response",
                         G_CALLBACK(on_property_dialog_response), this);
        gtk_widget_show_all(dialog);
    }

    /* Right click on the bar's free space, as in Windows 95, where the bar's
       context menu carried the properties entry. */
    static gboolean on_bar_button_press(GtkWidget *widget, GdkEventButton *event,
                                        gpointer user_data) {
        (void)widget;
        TaskBar *taskbar = (TaskBar *)user_data;
        if (!taskbar || event->type != GDK_BUTTON_PRESS || event->button != 3)
            return FALSE;

        GtkWidget *menu = gtk_menu_new();
        GtkWidget *properties_item = gtk_menu_item_new_with_label("Properties");
        g_object_set_data(G_OBJECT(properties_item), "taskbar", taskbar);
        g_signal_connect(properties_item, "activate",
                         G_CALLBACK(on_taskbar_properties_clicked), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), properties_item);

        taskbar->contextMenuOpen = true;
        g_signal_connect(menu, "deactivate", G_CALLBACK(on_menu_deactivate), taskbar);
        g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);

        gtk_widget_show_all(menu);
        gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
        return TRUE;
    }

    static void on_run_clicked(GtkMenuItem *item, gpointer user_data) {
        TaskBar *taskbar = (TaskBar *)user_data;
        if (!taskbar)
            taskbar = (TaskBar *)g_object_get_data(G_OBJECT(item), "taskbar");
        show_run_dialog(taskbar ? GTK_WINDOW(taskbar->window) : NULL);
    }

    static void on_show_desktop_clicked(GtkButton *button, gpointer user_data)
    {
        (void)user_data;

        TaskBar *taskbar = (TaskBar *)g_object_get_data(G_OBJECT(button), "taskbar");
        if (!taskbar)
            return;

        taskbar->show_desktop.toggle();
        gtk_widget_set_tooltip_text(GTK_WIDGET(button),
                                    taskbar->show_desktop.isShown()
                                        ? "Restore Windows" : "Show Desktop");
    }

public:
TaskBar() : contextMenuOpen(false),
              clock_event_box(NULL), calendar_popover(NULL), calendar(NULL),
              calendar_heading(NULL), clock_box(NULL),
              settings{true, false, 1, true}, auto_hidden(false),
              properties_open(false), properties_dialog(NULL),
              appbar_registered(false),
              appbar_message(0), original_wndproc(NULL), wndproc_subclassed(false),
              appbar_reapply_pending(false), hidden_for_fullscreen(false),
              layout_update_pending(false), layout_handlers_installed(false),
              window_hook(NULL), foreground_hook(NULL) {
        s_instance = this;
        load_settings();
        // The Start menu folders are merged by create_start_button() below, and only
        // when the local Programs folder does not exist yet. Copying the whole
        // Start Menu tree on every launch was pure startup disk I/O.

        // Create window
        window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
        gtk_window_set_title(GTK_WINDOW(window), "Task Bar");
        gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
        gtk_window_set_type_hint(GTK_WINDOW(window), GDK_WINDOW_TYPE_HINT_DOCK);

        /* The names the Xfce panel uses, so the theme's own xfce4-panel rules
         * apply without any taskbar.css of ours.  #XfcePanelWindow is the
         * toplevel id; .xfce4-panel, .panel, .background and .horizontal are
         * the classes the panel window carries in Xfce. */
        gtk_widget_set_name(window, "XfcePanelWindow");
        {
            GtkStyleContext *window_ctx = gtk_widget_get_style_context(window);
            gtk_style_context_add_class(window_ctx, "xfce4-panel");
            gtk_style_context_add_class(window_ctx, "panel");
            gtk_style_context_add_class(window_ctx, "background");
            gtk_style_context_add_class(window_ctx, "horizontal");
        }

        /* Give the AppBar registration back when the bar goes away. */
        g_signal_connect(window, "destroy", G_CALLBACK(on_window_destroyed), this);

        /* Right click on the bar's free space opens its context menu. Clicks
           on a button or the Start menu are handled by those children first. */
        gtk_widget_add_events(window, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(window, "button-press-event",
                         G_CALLBACK(on_bar_button_press), this);

        gtk_window_set_default_size(GTK_WINDOW(window), -1, 28);

        // Create horizontal box
        /* Spacing is a multiple of 4 so buttons stay on the grid (see
           refreshButtons). */
        box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        
        /* The panel draws its own edge; a border here would cut the theme
         * background short. */
        gtk_style_context_add_class(gtk_widget_get_style_context(box),
                                    "horizontal");

        gtk_container_add(GTK_CONTAINER(window), box);
        gtk_container_set_border_width(GTK_CONTAINER(window), 0);

        // Applications menu button, as in Xfce / Whisker Menu
        start_button = create_start_button();
        gtk_box_pack_start(GTK_BOX(box), start_button, FALSE, FALSE, 0);

        /* Window buttons live in their own .tasklist box, the way the Xfce
         * tasklist plugin does it, so .xfce4-panel .tasklist .toggle applies. */
        tasklist_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
        gtk_style_context_add_class(gtk_widget_get_style_context(tasklist_box),
                                    "tasklist");
        gtk_box_pack_start(GTK_BOX(box), tasklist_box, TRUE, TRUE, 0);

// Create clock container (right-aligned box)
        clock_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
        gtk_widget_set_margin_end(clock_box, 8); // Add some right margin
        
        // Create clock label
        clock_label = gtk_label_new("");
        gtk_widget_set_size_request(clock_label, 80, -1); // Fixed width for clock
        
        /* A label has no window of its own, so the click is caught on an event
           box that draws nothing and looks exactly like the bare label. */
        clock_event_box = gtk_event_box_new();
        gtk_event_box_set_visible_window(GTK_EVENT_BOX(clock_event_box), FALSE);
        gtk_widget_set_tooltip_text(clock_event_box, "Calendar");
        /* The Xfce clock plugin's id, so themes can style the clock alone. */
        gtk_widget_set_name(clock_event_box, "clock-button");
        gtk_container_add(GTK_CONTAINER(clock_event_box), clock_label);
        gtk_widget_add_events(clock_event_box, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(clock_event_box, "button-press-event",
                         G_CALLBACK(on_clock_clicked), this);

        // Add clock to its container
        gtk_box_pack_start(GTK_BOX(clock_box), clock_event_box, FALSE, FALSE, 0);
        
        // Pack clock box at the end of main box
        gtk_box_pack_end(GTK_BOX(box), clock_box, FALSE, FALSE, 0);

        /* Show Desktop, immediately left of the clock. The desktop and this bar
           are the shell, so the toggle never touches them - see ShowDesktop. */
        show_desktop_button = gtk_button_new();
        {
            gtk_widget_set_name(show_desktop_button, "showdesktop-button");
            gtk_style_context_add_class(
                gtk_widget_get_style_context(show_desktop_button), "flat");

            GtkWidget *image = gtk_image_new_from_icon_name("user-desktop",
                                                            GTK_ICON_SIZE_SMALL_TOOLBAR);
            gtk_button_set_image(GTK_BUTTON(show_desktop_button), image);
            gtk_widget_set_size_request(show_desktop_button, 28, -1);
            gtk_widget_set_tooltip_text(show_desktop_button, "Show Desktop");
            g_object_set_data(G_OBJECT(show_desktop_button), "taskbar", this);
            g_signal_connect(show_desktop_button, "clicked",
                             G_CALLBACK(on_show_desktop_clicked), NULL);
            gtk_box_pack_end(GTK_BOX(box), show_desktop_button, FALSE, FALSE, 0);
        }

        /* The saved options decide what the bar looks like before it is
           shown, so the clock does not flash in and out at startup. */
        apply_settings(false);

        /* Auto hide is driven by the pointer position.  Windows 95 polls for
           this as well; there is no notification when the pointer reaches a
           screen edge. */
        g_timeout_add(150, auto_hide_tick, this);

        // Set up clock update timer (update every second)
        g_timeout_add(1000, update_clock, this);
        
        // Initial clock update
        update_clock(this);

        /* No stylesheet of our own: the bar carries the Xfce panel widget
         * names and classes, so themes\current\gtk.css (loaded once by
         * gtk_load_default_css) styles it like a real xfce4-panel. */

        // Safety net for the WinEvent hooks above, not the main update path:
        // once a second instead of every 50 ms.
        g_timeout_add(1000, update_list, this);
    }


     std::string truncate_text(const std::string& text, int max_width) {
         // Create a temporary button to measure text width
         GtkWidget *temp_button = gtk_button_new_with_label(text.c_str());
         gtk_widget_show(temp_button);
         gtk_box_pack_start(GTK_BOX(box), temp_button, FALSE, FALSE, 0);

         // Measure the width
         GdkRectangle allocation;
         gtk_widget_get_allocation(temp_button, &allocation);
         int text_width = allocation.width;

         // Truncate text if it exceeds the max width
         std::string truncated_text = text;
         if (text_width > max_width) {
             truncated_text = text.substr(0, text.length() - 3) + "..."; // Add ellipsis
         }

         // Cleanup
         gtk_widget_destroy(temp_button);
         return truncated_text;
     }


 void show() {
        // Get screen size for positioning
        int screen_width = 0, screen_height = 0;
        gtkui_screen_size(&screen_width, &screen_height);

        // Set the window size to full width and fixed height
        gtk_window_set_default_size(GTK_WINDOW(window), screen_width, 28); // Assuming height is 28
        gtk_window_set_decorated(GTK_WINDOW(window), FALSE);


        // Show the window
        gtk_widget_show_all(window);

        // Move the window to the bottom of the screen
        gtk_window_move(GTK_WINDOW(window), 0, screen_height - 30); // Assuming height is 28

        // Make the window always on top
        gtk_window_set_keep_above(GTK_WINDOW(window), settings.always_on_top ? TRUE : FALSE);

        // Announce the reserved strip to the shell. This needs the native
        // handle, so it has to run after the window is realized, and it also
        // moves the bar onto the rectangle the shell handed back.
        // The bar already sits on the bottom edge from the move above, so if
        // the shell refuses the registration it simply stays there.
        appbar_register();

        // From here on the shell tells the bar when the window list or the
        // foreground window changes.
        install_event_hooks();

        // Follow monitor layout and DPI changes instead of staying at the
        // geometry of the monitor that was current at startup.
        install_layout_handlers();
    }

    /* Withdraw the reserved strip. Windows forgets an AppBar when its window is
     * destroyed, but removing it explicitly keeps the work area correct for as
     * long as this process is still alive. */
    void shutdown() {
        remove_event_hooks();
        appbar_remove();
    }

/* Task buttons sit on a fixed grid: one shared width per refresh, snapped
 * down to a multiple of 8 px within [40, 200], and a height that is a multiple
 * of 4. The box spacing is a multiple of 4 as well, so every button lands on
 * the same grid and the edges line up across refreshes. */
static int snap_button_width(int width) {
    width = std::max(40, std::min(200, width));
    return (width / 8) * 8;
}

static int snap_button_height(int height) {
    height = std::max(20, height);
    return (height / 4) * 4;
}

void refreshButtons() {
    if (contextMenuOpen) return;

    for (GtkWidget* button : buttons) {
        gtk_widget_destroy(button);
    }
    buttons.clear();

    HWND activeWin = winManager.getActiveWindow();

    int screen_width = 0;
    gtkui_screen_size(&screen_width, NULL);

    GtkAllocation start_allocation;
    gtk_widget_get_allocation(start_button, &start_allocation);
    int menu_width = start_allocation.width;

    int available_width = (screen_width - menu_width) * 0.8;

    std::vector<std::tuple<ULONGLONG, std::string, HWND>> window_data;
    for (size_t i = 0; i < winManager.getCount(); ++i) {
        std::string title = winManager.getWindowTitle(i);
        if (title.empty()) continue;

        // Clean up the title
        title.erase(title.begin(), std::find_if(title.begin(), title.end(), [](unsigned char ch) {
            return !std::isspace(ch);
        }));
        title.erase(std::find_if(title.rbegin(), title.rend(), [](unsigned char ch) {
            return !std::isspace(ch);
        }).base(), title.end());

        bool isEmpty = title.empty() || title.length() < 3 ||
                       std::all_of(title.begin(), title.end(), [](unsigned char ch) {
                           return !std::isprint(ch);
                       }) ||
                        title == "Task Bar" || title == "shellbar.exe" ||
               title.find("Task Bar") != std::string::npos ||
               title == "Desktop Files" || 
               title.find("Desktop Files") != std::string::npos;

        if (isEmpty) continue;

        HWND hwnd = winManager.getWindow(i);
        if (!hwnd) continue;
        // 64-bit creation time: a DWORD truncated the FILETIME, which wrapped
        // roughly every seven minutes and made the button order arbitrary.
        ULONGLONG timestamp = winManager.fetchWindowTimestamp(hwnd);
        window_data.emplace_back(timestamp, title, hwnd);
    }

    /* Newest first, but ties break on title and then handle: without that,
     * equal creation times came back in EnumWindows order and buttons swapped
     * places between two refreshes. */
    std::sort(window_data.begin(), window_data.end(),
              [](const auto& a, const auto& b) {
                  if (std::get<0>(a) != std::get<0>(b))
                      return std::get<0>(a) > std::get<0>(b);

                  const int by_title = g_ascii_strcasecmp(std::get<1>(a).c_str(),
                                                          std::get<1>(b).c_str());
                  if (by_title != 0)
                      return by_title < 0;

                  return (uintptr_t)std::get<2>(a) < (uintptr_t)std::get<2>(b);
              });

    const int num_windows = (int)window_data.size();
    if (num_windows == 0) return;

    const int button_width = snap_button_width(available_width / num_windows);
    const int button_height = snap_button_height(28);

    gtk_widget_freeze_child_notify(tasklist_box);

    for (const auto& [timestamp, title, hwnd] : window_data) {
        std::string display_title = title;
        if (display_title.length() > 27) {
            display_title = display_title.substr(0, 24) + "...";
        }

        /* Xfce tasklist buttons are toggle buttons with the "toggle" class;
         * the theme draws the focused window with :checked. */
        GtkWidget *button = gtk_toggle_button_new();
        gtk_widget_set_tooltip_text(button, title.empty() ? " " : title.c_str());
        gtk_widget_set_size_request(button, button_width, button_height);

        GtkWidget *btn_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);

        // Icon extraction; the properties sheet picks the size or none at all.
        if (settings.icon_mode != 2) {
            const int icon_size = settings.icon_mode == 0 ? 24 : 16;
            GdkPixbuf *icon = get_window_icon(hwnd, icon_size);
            if (icon) {
                GtkWidget *img = gtk_image_new_from_pixbuf(icon);
                gtk_box_pack_start(GTK_BOX(btn_box), img, FALSE, FALSE, 0);
                g_object_unref(icon);
            }
        }

        GtkWidget *label = gtk_label_new(display_title.empty() ? " " : display_title.c_str());
        gtk_label_set_xalign(GTK_LABEL(label), 0.0);
        gtk_box_pack_start(GTK_BOX(btn_box), label, TRUE, TRUE, 0);

        gtk_container_add(GTK_CONTAINER(button), btn_box);
        gtk_box_pack_start(GTK_BOX(tasklist_box), button, FALSE, FALSE, 0);

        // The window handle lives on the widget itself: no "new", nothing to
        // free when the button is destroyed, and no stale list index.
        g_object_set_data(G_OBJECT(button), "taskbar", this);
        g_object_set_data(G_OBJECT(button), "hwnd", hwnd);
        g_signal_connect(button, "button-press-event", G_CALLBACK(on_button_press_event), NULL);
        gtk_widget_add_events(button, GDK_BUTTON_PRESS_MASK);

        GtkStyleContext *context = gtk_widget_get_style_context(button);
        gtk_style_context_add_class(context, "toggle");  // match Xfce tasklist button style
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), hwnd == activeWin);

        buttons.push_back(button);
        gtk_widget_show_all(button);
    }

    gtk_widget_thaw_child_notify(tasklist_box);
}

// Re-tag the existing buttons instead of destroying and rebuilding them: a
// plain focus change used to throw every button (and its icon) away 20 times a
// second while the window list had not actually changed.
void updateActiveButton() {
    if (contextMenuOpen) return;

    HWND activeWin = winManager.getActiveWindow();
    for (GtkWidget *button : buttons) {
        HWND hwnd = (HWND)g_object_get_data(G_OBJECT(button), "hwnd");
        /* :checked is what Xfce themes paint; no extra CSS class needed. */
        gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(button), hwnd == activeWin);
    }
}


     
 };

 int main(int argc, char *argv[]) {
     gtk_init(&argc, &argv);
     gtk_load_default_css();

     TaskBar taskbar;
     taskbar.show();

     gtk_main();
     taskbar.shutdown();
     return 0;
 }
