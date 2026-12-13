#include "winutil.h"
#include "icons.h"
#include "gtkui.h"

// g++ desktop-patched.cpp -o desk_viewer -mwindows `pkg-config --cflags --libs gtk+-3.0` -lole32 -luuid -lcomdlg32 -lshlwapi
#include <gtk/gtk.h>
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <filesystem>
#include <string>
#include <gdk/gdkwin32.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <propvarutil.h>
#include <propkey.h>
#include <vector>
#include <iostream>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <cairo.h>
#include <glib/gstdio.h>
#include <cstring>
#include <propkey.h>  

#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <map>
#include <shlwapi.h>

struct RemoveData {
    GtkIconView *icon_view;
    GtkListStore *store;
    char *filepath;
};

gchar* get_executable_dir() { return win_executable_dir(); }

void load_custom_css() { gtk_load_default_css(); }

static std::wstring utf8_to_wide(const std::string& value) {
    wchar_t* wide = win_utf8_to_wide(value.c_str());
    std::wstring result(wide ? wide : L"");
    g_free(wide);
    return result;
}

namespace fs = std::filesystem;
const int ICON_SIZE = 48;

/* Defined after extract_shell_icon(): the single refresh path shared by the
 * first paint, the startup refresh and the directory watcher. */
static gboolean repopulate_desktop(GtkIconView *icon_view, GtkListStore *store, gboolean force);

#ifndef PKEY_Description
#define PKEY_Description {0xF29F85E0, 0x4FF9, 0x1068, {0xAB, 0x91, 0x08, 0x00, 0x2B, 0x27, 0xB3, 0xD9}, 2}
#endif

// ---------------------------------------------------------------------------
// Desktop wallpaper host (WorkerW) discovery and reparenting
//
// The desktop is a small window hierarchy, not a single window:
//
//   Progman ("Program Manager")
//     +-- SHELLDLL_DefView        (the desktop icon view, classic layout)
//     |     +-- SysListView32     (the icon list itself)
//     +-- WorkerW                 (may also host SHELLDLL_DefView on Windows
//                                  10/11, depending on the build)
//
// The window that actually draws the wallpaper is a WorkerW *without* a
// SHELLDLL_DefView child. Depending on the Windows version it is either a
// top-level sibling of the icon host or a child of Progman, and it only
// exists after Progman has been asked to create it (undocumented message
// 0x052C, whose arguments differ between Windows versions). Every step below
// therefore enumerates and validates the hierarchy instead of trusting the
// first window it meets.
// ---------------------------------------------------------------------------

struct DesktopHostInfo {
    HWND self;             // our own window, never a valid host
    HWND progman;
    HWND icon_host;        // Progman or WorkerW that owns SHELLDLL_DefView
    HWND def_view;         // the SHELLDLL_DefView window itself
    HWND icon_list;        // SysListView32 inside the DefView, if any
    HWND wallpaper_worker; // validated WorkerW without SHELLDLL_DefView
    int workerw_count;
};

struct WindowState {
    HWND parent;
    LONG_PTR style;
    LONG_PTR ex_style;
    bool valid;
};

static bool window_class_is(HWND hwnd, const wchar_t *name) {
    if (!hwnd || !IsWindow(hwnd))
        return false;

    wchar_t class_name[128] = {0};
    if (!GetClassNameW(hwnd, class_name, (int)(sizeof(class_name) / sizeof(class_name[0]))))
        return false;

    return wcscmp(class_name, name) == 0;
}

// One line of hierarchy diagnostics: handle, class, screen rectangle, and
// whether the window is currently visible.
static std::string window_description(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd))
        return "(none)";

    wchar_t class_name[128] = {0};
    GetClassNameW(hwnd, class_name, (int)(sizeof(class_name) / sizeof(class_name[0])));
    char *class_utf8 = win_wide_to_utf8(class_name);

    RECT rect = {0, 0, 0, 0};
    GetWindowRect(hwnd, &rect);

    std::string description = std::to_string((unsigned long long)(ULONG_PTR)hwnd);
    description += " ";
    description += class_utf8 ? class_utf8 : "?";
    description += " [";
    description += std::to_string(rect.left) + "," + std::to_string(rect.top) + " ";
    description += std::to_string(rect.right - rect.left) + "x" +
                   std::to_string(rect.bottom - rect.top) + "]";
    if (!IsWindowVisible(hwnd))
        description += " hidden";

    g_free(class_utf8);
    return description;
}

// A window may only be used as wallpaper host if it really is a desktop
// WorkerW: right class, no icons inside it, part of the desktop hierarchy,
// with a real area, and never our own window.
static bool workerw_is_usable(HWND candidate, HWND hwnd_self) {
    if (!candidate || !IsWindow(candidate))
        return false;
    if (candidate == hwnd_self)
        return false;
    if (!window_class_is(candidate, L"WorkerW"))
        return false;
    if (FindWindowExW(candidate, NULL, L"SHELLDLL_DefView", NULL))
        return false;

    HWND parent = GetAncestor(candidate, GA_PARENT);
    if (parent != GetDesktopWindow() && !window_class_is(parent, L"Progman"))
        return false;

    RECT rect = {0, 0, 0, 0};
    if (!GetWindowRect(candidate, &rect))
        return false;

    return rect.right > rect.left && rect.bottom > rect.top;
}

static BOOL CALLBACK enum_desktop_hosts_proc(HWND hwnd, LPARAM lparam) {
    DesktopHostInfo *info = reinterpret_cast<DesktopHostInfo *>(lparam);

    if (!window_class_is(hwnd, L"WorkerW"))
        return TRUE;

    info->workerw_count++;

    HWND def_view = FindWindowExW(hwnd, NULL, L"SHELLDLL_DefView", NULL);
    if (def_view) {
        // A WorkerW hosting the icons; it may override the classic Progman
        // layout, but never another WorkerW found earlier.
        if (!info->icon_host || info->icon_host == info->progman) {
            info->icon_host = hwnd;
            info->def_view = def_view;
            info->icon_list = FindWindowExW(def_view, NULL, L"SysListView32", NULL);
        }
    } else if (!info->wallpaper_worker && workerw_is_usable(hwnd, info->self)) {
        info->wallpaper_worker = hwnd;
    }

    return TRUE;
}

// Function to find the WorkerW window to reparent to
// This finds the WorkerW that does NOT contain SHELLDLL_DefView (the one behind icons)
HWND GetWorkerW(HWND hwnd_self) {
    DesktopHostInfo info = {};

    info.self = hwnd_self;
    info.progman = FindWindowW(L"Progman", L"Program Manager");
    if (!info.progman) {
        std::cerr << "Failed to find Progman window" << std::endl;
        return NULL;
    }

    // 0x052C is an undocumented message that triggers WorkerW creation.
    // Windows 7/8 expect (0, 0), Windows 10 also accepts (0xD, 0) and some
    // Windows 11 builds need (0xD, 1), so try every known variant.
    SendMessageTimeout(info.progman, 0x052C, 0, 0, SMTO_NORMAL, 1000, NULL);
    SendMessageTimeout(info.progman, 0x052C, 0xD, 0, SMTO_NORMAL, 1000, NULL);
    SendMessageTimeout(info.progman, 0x052C, 0xD, 1, SMTO_NORMAL, 1000, NULL);

    // Classic layout: Progman itself hosts the icon view.
    HWND progman_def_view = FindWindowExW(info.progman, NULL, L"SHELLDLL_DefView", NULL);
    if (progman_def_view) {
        info.icon_host = info.progman;
        info.def_view = progman_def_view;
        info.icon_list = FindWindowExW(progman_def_view, NULL, L"SysListView32", NULL);
    }

    // Full pass over the top-level windows ...
    EnumWindows(enum_desktop_hosts_proc, reinterpret_cast<LPARAM>(&info));
    // ... plus Progman's descendants, where some builds keep their WorkerW.
    EnumChildWindows(info.progman, enum_desktop_hosts_proc, reinterpret_cast<LPARAM>(&info));

    // When the icons live in a WorkerW, the wallpaper window is normally the
    // next WorkerW sibling of that icon host.
    if (info.icon_host && info.icon_host != info.progman) {
        HWND sibling = FindWindowExW(GetParent(info.icon_host), info.icon_host, L"WorkerW", NULL);
        if (workerw_is_usable(sibling, hwnd_self))
            info.wallpaper_worker = sibling;
        else if (sibling)
            std::cerr << "WorkerW after the icon host is not usable: "
                      << window_description(sibling) << std::endl;
    }

    std::cout << "Desktop hierarchy:" << std::endl
              << "  Progman:            " << window_description(info.progman) << std::endl
              << "  icon host:          " << window_description(info.icon_host) << std::endl
              << "  SHELLDLL_DefView:   " << window_description(info.def_view) << std::endl
              << "  icon list:          " << window_description(info.icon_list) << std::endl
              << "  WorkerW windows:    " << info.workerw_count << std::endl
              << "  wallpaper WorkerW:  " << window_description(info.wallpaper_worker) << std::endl;

    if (!workerw_is_usable(info.wallpaper_worker, hwnd_self)) {
        std::cerr << "No valid wallpaper WorkerW in the desktop hierarchy" << std::endl;
        return NULL;
    }

    return info.wallpaper_worker;
}

// The area the desktop covers: the whole virtual screen, so every monitor,
// not just the primary one.
static RECT virtual_screen_rect() {
    RECT rect;
    rect.left = GetSystemMetrics(SM_XVIRTUALSCREEN);
    rect.top = GetSystemMetrics(SM_YVIRTUALSCREEN);
    rect.right = rect.left + GetSystemMetrics(SM_CXVIRTUALSCREEN);
    rect.bottom = rect.top + GetSystemMetrics(SM_CYVIRTUALSCREEN);

    // Metrics can be unavailable in a session without a desktop; fall back to
    // the primary monitor instead of sizing the window to nothing.
    if (rect.right <= rect.left || rect.bottom <= rect.top) {
        rect.left = 0;
        rect.top = 0;
        rect.right = GetSystemMetrics(SM_CXSCREEN);
        rect.bottom = GetSystemMetrics(SM_CYSCREEN);
    }

    return rect;
}

// Put back the styles and the parent saved before reparenting.
static void restore_window_state(HWND hwnd, const WindowState &saved) {
    if (!saved.valid)
        return;

    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, saved.ex_style);
    SetWindowLongPtrW(hwnd, GWL_STYLE, saved.style);
    if (saved.parent)
        SetParent(hwnd, saved.parent);

    SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// Function to properly reparent GTK window to WorkerW
void reparent_to_workerw(GtkWidget *window) {
    GdkWindow *gdk_window = gtk_widget_get_window(window);
    if (!gdk_window) {
        std::cerr << "Window not realized yet" << std::endl;
        return;
    }

    HWND hwnd = (HWND)gdk_win32_window_get_handle(gdk_window);
    if (!hwnd) {
        std::cerr << "Failed to get Win32 handle" << std::endl;
        return;
    }

    HWND hWorkerW = GetWorkerW(hwnd);
    if (!hWorkerW) {
        std::cerr << "Failed to find WorkerW, falling back to bottom window" << std::endl;
        // Fallback: just keep it at bottom
        SetWindowPos(hwnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
        return;
    }

    std::cout << "Found WorkerW: " << window_description(hWorkerW) << std::endl;

    if (GetParent(hwnd) == hWorkerW) {
        std::cout << "Window is already parented to the wallpaper WorkerW" << std::endl;
        return;
    }

    // Remember the original parent and styles so a failed reparent can be
    // undone exactly.
    WindowState saved;
    saved.parent = GetParent(hwnd);
    saved.style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    saved.ex_style = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    saved.valid = true;

    // Turn the top-level GTK window into a borderless child of the desktop.
    // WS_POPUP and WS_CHILD are mutually exclusive, so the popup bit has to go.
    LONG_PTR style = saved.style;
    style &= ~(WS_CAPTION | WS_THICKFRAME | WS_SYSMENU | WS_MAXIMIZEBOX |
               WS_MINIMIZEBOX | WS_POPUP);
    style |= WS_CHILD;
    SetWindowLongPtrW(hwnd, GWL_STYLE, style);

    // Extended styles: no taskbar button, never take focus.
    LONG_PTR ex_style = saved.ex_style;
    ex_style |= WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE;
    ex_style &= ~WS_EX_APPWINDOW;
    SetWindowLongPtrW(hwnd, GWL_EXSTYLE, ex_style);

    // Let Windows rebuild the non-client area for the new style before the
    // window changes parent.
    SetWindowPos(hwnd, NULL, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE |
                 SWP_NOZORDER | SWP_NOACTIVATE);

    SetParent(hwnd, hWorkerW);
    if (GetParent(hwnd) != hWorkerW) {
        DWORD error = GetLastError();
        std::cerr << "SetParent() to the wallpaper WorkerW failed (error "
                  << error << "), restoring the previous window state" << std::endl;
        restore_window_state(hwnd, saved);
        return;
    }

    // Cover every monitor. A child window's coordinates are relative to its
    // parent's client area, so the virtual screen rectangle is shifted by the
    // WorkerW's client origin instead of assuming the two coincide.
    RECT screen = virtual_screen_rect();
    POINT parent_origin = {0, 0};
    ClientToScreen(hWorkerW, &parent_origin);

    SetWindowPos(hwnd, HWND_TOP,
                 screen.left - parent_origin.x,
                 screen.top - parent_origin.y,
                 screen.right - screen.left,
                 screen.bottom - screen.top,
                 SWP_FRAMECHANGED | SWP_SHOWWINDOW | SWP_NOACTIVATE);

    RECT placed = {0, 0, 0, 0};
    GetWindowRect(hwnd, &placed);
    std::cout << "Reparented desktop window: " << window_description(hwnd)
              << ", virtual screen [" << screen.left << "," << screen.top << " "
              << (screen.right - screen.left) << "x"
              << (screen.bottom - screen.top) << "]" << std::endl;
}

std::string get_link_description(const std::string& filepath) {

    std::wstring wide_path = utf8_to_wide(filepath);
    IShellLink* pShellLink = nullptr;
    IPersistFile* pPersistFile = nullptr;
    IPropertyStore* pProps = nullptr;
    std::string result = "";

    HRESULT hr = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IShellLink, (void**)&pShellLink);
    if (SUCCEEDED(hr)) {
        hr = pShellLink->QueryInterface(IID_IPersistFile, (void**)&pPersistFile);
        if (SUCCEEDED(hr)) {
            hr = pPersistFile->Load(wide_path.c_str(), STGM_READ);
            if (SUCCEEDED(hr)) {
                hr = pShellLink->QueryInterface(IID_IPropertyStore, (void**)&pProps);
                if (SUCCEEDED(hr)) {
                    PROPVARIANT description;
                    PropVariantInit(&description);
                    hr = pProps->GetValue(PKEY_Description, &description);
                    if (SUCCEEDED(hr) && description.vt == VT_LPWSTR && description.pwszVal) {
                        int size = WideCharToMultiByte(CP_UTF8, 0, description.pwszVal, -1,
                                                        nullptr, 0, nullptr, nullptr);
                        if (size > 0) {
                            std::vector<char> buffer(size);
                            WideCharToMultiByte(CP_UTF8, 0, description.pwszVal, -1,
                                                buffer.data(), size, nullptr, nullptr);
                            result = buffer.data();
                        }
                    }
                    PropVariantClear(&description);
                }
            }
        }
    }

    if (pProps) pProps->Release();
    if (pPersistFile) pPersistFile->Release();
    if (pShellLink) pShellLink->Release();

    return result;
}

std::string get_link_name(const std::string& filepath) {
    std::wstring wide_path = utf8_to_wide(filepath);
    IShellLink* pShellLink = nullptr;
    IPersistFile* pPersistFile = nullptr;
    IPropertyStore* pProps = nullptr;
    std::string result = "";

    HRESULT hr = CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                 IID_IShellLink, (void**)&pShellLink);
    if (SUCCEEDED(hr)) {
        hr = pShellLink->QueryInterface(IID_IPersistFile, (void**)&pPersistFile);
        if (SUCCEEDED(hr)) {
            hr = pPersistFile->Load(wide_path.c_str(), STGM_READ);
            if (SUCCEEDED(hr)) {
                hr = pShellLink->QueryInterface(IID_IPropertyStore, (void**)&pProps);
                if (SUCCEEDED(hr)) {
                    PROPVARIANT title;
                    PropVariantInit(&title);
                    hr = pProps->GetValue(PKEY_Title, &title);
                    if (SUCCEEDED(hr) && title.vt == VT_LPWSTR && title.pwszVal) {
                        int size = WideCharToMultiByte(CP_UTF8, 0, title.pwszVal, -1,
                                                      nullptr, 0, nullptr, nullptr);
                        if (size > 0) {
                            std::vector<char> buffer(size);
                            WideCharToMultiByte(CP_UTF8, 0, title.pwszVal, -1,
                                              buffer.data(), size, nullptr, nullptr);
                            result = buffer.data();
                        }
                    }
                    PropVariantClear(&title);
                }
            }
        }
    }

    if (pProps) pProps->Release();
    if (pPersistFile) pPersistFile->Release();
    if (pShellLink) pShellLink->Release();

    return result;
}

std::string get_desktop_path() {
    gchar* path = win_desktop_dir();
    std::string result(path ? path : "");
    g_free(path);
    return result;
}

void open_file(const std::string& path) { win_open_path(path.c_str()); }

GdkPixbuf* extract_shell_icon(const std::string& filepath) { return shell_icon_for_path(filepath.c_str(), ICON_SIZE); }

/* --- shell system icons ------------------------------------------------
 * "My Computer" and "Recycle Bin" are shell namespace objects, not files in
 * the desktop folder.  They are listed as two fixed rows in front of the
 * folder's own items and carry "::" pseudo paths, which keeps them out of
 * every file operation. */
#define SYSTEM_MY_COMPUTER "::mycomputer"
#define SYSTEM_RECYCLE_BIN "::recyclebin"

static bool is_system_entry(const char *path) {
    return path && g_str_has_prefix(path, "::");
}

/* Open one of the shell levels in Cabinet, from the copy that ships next to
 * this desktop. */
static void launch_cabinet_view(const char *argument) {
    gchar *exe_dir = get_executable_dir();
    gchar *cabinet = g_build_filename(exe_dir, "cabinet.exe", NULL);
    ShellExecuteA(NULL, "open", cabinet, argument, NULL, SW_SHOWNORMAL);
    g_free(cabinet);
    g_free(exe_dir);
}


/* ---------------------------------------------------------------------------
 * Desktop refresh
 *
 * The desktop used to carry three copies of "scan the folder, ask the shell for
 * an icon, resolve every shortcut, refill the model": the first paint, a second
 * rebuild one second later, and the watcher's rebuild. A desktop with shortcuts
 * therefore resolved everything twice at startup, briefly held two complete
 * icon sets in memory, and repeated the same COM work for a single file change.
 *
 * One scanner now feeds all three, icons come from the shared memoised
 * extractor, shortcut titles are cached on path + modification time, and a
 * refresh whose listing is unchanged (watchers fire in bursts) does nothing.
 * ------------------------------------------------------------------------ */

struct DesktopEntry {
    std::string path;
    std::string name;
    guint64 modified;
    gboolean is_dir;
};

static bool desktop_populated = false;
static std::string desktop_signature;
static std::map<std::string, std::string> link_name_cache;

static std::string utf16_to_utf8_string(const WCHAR *text) {
    gchar *utf8 = g_utf16_to_utf8((const gunichar2 *)text, -1, NULL, NULL, NULL);
    if (!utf8) return std::string();
    std::string result(utf8);
    g_free(utf8);
    return result;
}

/* A shortcut's title lives in its property store, i.e. a COM round trip per
 * shortcut per rebuild; remember it unless the file itself changed. */
static std::string desktop_display_name(const std::string &path, const std::string &filename,
                                        guint64 modified, bool is_link) {
    if (!is_link)
        return filename;

    const std::string key = path + "|" + std::to_string(modified);
    auto it = link_name_cache.find(key);
    if (it != link_name_cache.end())
        return it->second;

    std::string name = get_link_description(path);
    if (name.empty())
        name = get_link_name(path);

    if (name.empty()) {
        const size_t slash = path.find_last_of("\\/");
        const size_t start = slash == std::string::npos ? 0 : slash + 1;
        const size_t dot = path.find_last_of('.');
        name = (dot != std::string::npos && dot > start)
             ? path.substr(start, dot - start)
             : filename;
    }

    if (link_name_cache.size() >= 256)
        link_name_cache.clear();
    link_name_cache[key] = name;
    return name;
}

/* One directory listing per refresh, plus a fingerprint of the names and times
 * so an unchanged folder costs a FindFirstFile pass and nothing else. */
static void scan_desktop(std::vector<DesktopEntry> &entries, std::string &signature) {
    entries.clear();
    signature.clear();

    const std::string desktop_path = get_desktop_path();
    if (desktop_path.empty())
        return;

    std::wstring directory = utf8_to_wide(desktop_path);
    if (directory.empty())
        return;
    if (directory.back() != L'\\' && directory.back() != L'/')
        directory += L'\\';

    WIN32_FIND_DATAW fd;
    HANDLE find = FindFirstFileW((directory + L"*").c_str(), &fd);
    if (find == INVALID_HANDLE_VALUE)
        return;

    do {
        /* FindFirstFile also reports "." and ".."; the filesystem iterator this
         * replaces never showed them, and neither should the desktop. */
        if (fd.cFileName[0] == L'.')
            continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DEVICE)
            continue;

        DesktopEntry entry;
        entry.name = utf16_to_utf8_string(fd.cFileName);
        entry.path = utf16_to_utf8_string((directory + fd.cFileName).c_str());
        entry.is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        entry.modified = ((guint64)fd.ftLastWriteTime.dwHighDateTime << 32) |
                         (guint64)fd.ftLastWriteTime.dwLowDateTime;

        signature += entry.name;
        signature += '|';
        signature += std::to_string(entry.modified);
        signature += entry.is_dir ? "|d;" : "|f;";

        entries.push_back(entry);
    } while (FindNextFileW(find, &fd));

    FindClose(find);
}

/* Rescan and rebuild when the folder actually changed (or when forced for the
 * first paint). Returns TRUE when the model was rebuilt. */
static gboolean repopulate_desktop(GtkIconView *icon_view, GtkListStore *store, gboolean force) {
    std::vector<DesktopEntry> entries;
    std::string signature;
    scan_desktop(entries, signature);

    if (!force && desktop_populated && signature == desktop_signature)
        return FALSE;

    gtk_list_store_clear(store);

    GtkTreeIter iter;

    /* My Computer and the Recycle Bin come first, like Explorer's desktop.
     * Their icons are the shell's own artwork for the namespace objects. */
    static const struct { const char *path, *name, *clsid; } system_entries[] = {
        { SYSTEM_MY_COMPUTER, "My Computer", "::{20D04FE0-3AEA-1069-A2D8-08002B30309D}" },
        { SYSTEM_RECYCLE_BIN, "Recycle Bin", "::{645FF040-5081-101B-9F08-00AA002F954E}" },
    };

    for (guint i = 0; i < G_N_ELEMENTS(system_entries); i++) {
        GdkPixbuf *icon = shell_icon_cached(system_entries[i].clsid, TRUE, ICON_SIZE);

        gtk_list_store_append(store, &iter);
        gtk_list_store_set(store, &iter,
                           0, icon,
                           1, system_entries[i].name,
                           2, system_entries[i].path,
                           -1);

        if (icon) g_object_unref(icon);
    }

    for (const DesktopEntry &entry : entries) {
        const bool is_link = entry.path.size() > 4 &&
            g_ascii_strcasecmp(entry.path.c_str() + entry.path.size() - 4, ".lnk") == 0;

        std::string name = desktop_display_name(entry.path, entry.name, entry.modified, is_link);
        if (name.empty())
            name = entry.name;

        /* Shared, memoised extraction: the same .exe or folder icon used to be
         * built again for every row and every refresh. */
        GdkPixbuf *icon = shell_icon_cached(entry.path.c_str(), entry.is_dir, ICON_SIZE);

        gtk_list_store_append(store, &iter);
        gtk_list_store_set(store, &iter,
                           0, icon,
                           1, name.c_str(),
                           2, entry.path.c_str(),
                           -1);

        if (icon) g_object_unref(icon);
    }

    desktop_signature = signature;
    desktop_populated = true;
    gtk_icon_view_set_model(icon_view, GTK_TREE_MODEL(store));
    return TRUE;
}

static void open_desktop_entry(const gchar *filepath) {
    if (!filepath) return;

    /* The two shell objects are not paths; Cabinet knows their levels. */
    if (is_system_entry(filepath)) {
        launch_cabinet_view(g_strcmp0(filepath, SYSTEM_RECYCLE_BIN) == 0
                                ? "--bin" : "--drives");
        return;
    }

    if (g_file_test(filepath, G_FILE_TEST_IS_DIR)) {
        // Start the file manager that ships next to us, wherever the shell
        // itself was started from.
        gchar *exe_dir = get_executable_dir();
        gchar *cabinet = g_build_filename(exe_dir, "cabinet.exe", NULL);
        ShellExecuteA(NULL, "open", cabinet, filepath, NULL, SW_SHOWNORMAL);
        g_free(cabinet);
        g_free(exe_dir);
    } else {
        open_file(filepath);
    }
}

void item_activated(GtkIconView *icon_view, GtkTreePath *path, gpointer data) {
    GtkTreeModel *model = gtk_icon_view_get_model(icon_view);
    GtkTreeIter iter;
    gtk_tree_model_get_iter(model, &iter, path);

    gchar *filepath;
    gtk_tree_model_get(model, &iter, 2, &filepath, -1);
    open_desktop_entry(filepath);
    g_free(filepath);
}

bool is_shortcut(const std::string& filepath) {
    return filepath.substr(filepath.find_last_of(".") + 1) == "lnk";
}

void copy_file_to_clipboard(const char* filepath) { win_clipboard_copy_file(filepath); }

/* The shell's own Properties sheet, for a file, folder or shortcut. */
static void show_properties(const char *filepath) {
    if (!filepath) return;

    wchar_t *wide_path = win_utf8_to_wide(filepath);
    if (!wide_path) return;

    SHELLEXECUTEINFOW sei = {0};
    sei.cbSize = sizeof(SHELLEXECUTEINFOW);
    sei.lpVerb = L"properties";
    sei.lpFile = wide_path;
    sei.nShow = SW_SHOW;
    sei.fMask = SEE_MASK_INVOKEIDLIST;

    ShellExecuteExW(&sei);
    g_free(wide_path);
}

void delete_file(const char* filepath, GtkIconView *icon_view, GtkListStore *store) {
    if (!filepath) return;

    int size = MultiByteToWideChar(CP_UTF8, 0, filepath, -1, NULL, 0);
    std::vector<WCHAR> wide_path(size + 2);
    MultiByteToWideChar(CP_UTF8, 0, filepath, -1, wide_path.data(), size);
    wide_path[size] = 0;
    wide_path[size + 1] = 0;

    SHFILEOPSTRUCTW file_op = {0};
    file_op.wFunc = FO_DELETE;
    file_op.pFrom = wide_path.data();
    file_op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION;

    int result = SHFileOperationW(&file_op);

    if (result == 0) {
        /* The shared refresh rescans; deleting the file also changed the
         * folder's fingerprint, so the model is rebuilt once, not twice. */
        repopulate_desktop(icon_view, store, FALSE);
    } else {
        g_warning("File deletion failed with code: %d", result);
    }
}

void refresh_icon_view(GtkIconView *icon_view, GtkListStore *store) {
    gtk_icon_view_set_model(icon_view, GTK_TREE_MODEL(store));
}

static void free_remove_data(gpointer pointer) {
    RemoveData *data = static_cast<RemoveData*>(pointer);
    g_free(data->filepath);
    g_free(data);
}

void on_remove_dialog_response(GtkDialog *dialog, int response_id, RemoveData *data) {
    if (response_id == GTK_RESPONSE_YES) {
        delete_file(data->filepath, data->icon_view, data->store);
    }
    // The data hangs off the dialog (see on_remove_item_activate), so it is
    // released with the widget even when the dialog is dismissed by the window
    // manager instead of a button.
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

void on_remove_item_activate(GtkMenuItem *menuitem, gpointer user_data) {
    const char* filepath = (const char*)g_object_get_data(G_OBJECT(menuitem), "filepath");
    GtkIconView* icon_view = GTK_ICON_VIEW(g_object_get_data(G_OBJECT(menuitem), "icon-view"));
    if (!filepath || !icon_view) return;
    GtkListStore* store = GTK_LIST_STORE(gtk_icon_view_get_model(icon_view));
    if (!store) return;
    
    RemoveData *data = g_new(RemoveData, 1);
    data->icon_view = icon_view;
    data->store = store;
    data->filepath = g_strdup(filepath);

    GtkWidget *dialog = gtk_message_dialog_new(NULL,
                                             GTK_DIALOG_DESTROY_WITH_PARENT,
                                             GTK_MESSAGE_QUESTION,
                                             GTK_BUTTONS_YES_NO,
                                             "Are you sure you want to move %s to the Recycle Bin?", 
                                             filepath);
    gtk_window_set_title(GTK_WINDOW(dialog), "Delete to Recycle Bin");
    g_object_set_data_full(G_OBJECT(dialog), "remove-data", data, free_remove_data);
    g_signal_connect(dialog, "response", G_CALLBACK(on_remove_dialog_response), data);
    gtk_widget_show(dialog);
}

// ---------------------------------------------------------------------------
// Desktop context menu
//
// Right-clicking an icon offers Open / Copy / Rename / Delete to the Recycle
// Bin / Properties. Right-clicking the empty desktop offers New (folder or
// text document) and Properties. Both menus are built here; the path and the
// icon view hang off the menu items and are freed with the menu.
// ---------------------------------------------------------------------------

struct RenameData {
    GtkWidget *dialog;
    GtkWidget *entry;
    GtkIconView *icon_view;
    GtkListStore *store;
    gchar *filepath;
};

static void free_rename_data(gpointer pointer) {
    RenameData *data = static_cast<RenameData *>(pointer);
    g_free(data->filepath);
    g_free(data);
}

static gboolean valid_new_name(const gchar *name) {
    if (!name || !*name) return FALSE;
    if (strchr(name, '\\') || strchr(name, '/')) return FALSE;
    if (g_strcmp0(name, ".") == 0 || g_strcmp0(name, "..") == 0) return FALSE;
    return TRUE;
}

static void show_name_error(GtkWindow *parent) {
    GtkWidget *error = gtk_message_dialog_new(
        parent, GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR,
        GTK_BUTTONS_OK, "A name cannot be empty or contain \\ or /.");
    g_signal_connect(error, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show(error);
}

static void on_rename_response(GtkDialog *dialog, int response, RenameData *data) {
    if (response == GTK_RESPONSE_OK) {
        gchar *name = g_strstrip(g_strdup(gtk_entry_get_text(GTK_ENTRY(data->entry))));

        if (!valid_new_name(name)) {
            show_name_error(GTK_WINDOW(dialog));
            g_free(name);
            return; // keep the dialog open so the name can be corrected
        }

        gchar *directory = g_path_get_dirname(data->filepath);
        gchar *new_path = g_build_filename(directory, name, NULL);

        if (g_strcmp0(new_path, data->filepath) != 0) {
            wchar_t *from = win_utf8_to_wide(data->filepath);
            wchar_t *to = win_utf8_to_wide(new_path);
            const gboolean renamed = from && to && MoveFileW(from, to);
            g_free(from);
            g_free(to);

            if (!renamed) {
                GtkWidget *error = gtk_message_dialog_new(
                    GTK_WINDOW(dialog), GTK_DIALOG_DESTROY_WITH_PARENT,
                    GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
                    "Could not rename \"%s\".", name);
                g_signal_connect(error, "response", G_CALLBACK(gtk_widget_destroy), NULL);
                gtk_widget_show(error);
                g_free(directory);
                g_free(new_path);
                g_free(name);
                return;
            }

            repopulate_desktop(data->icon_view, data->store, FALSE);
        }

        g_free(directory);
        g_free(new_path);
        g_free(name);
    }

    gtk_widget_destroy(GTK_WIDGET(dialog));
}

/* A rename dialog with the current name in the entry. Like Explorer, only the
 * part before the extension is selected by default. */
static void start_rename(const gchar *filepath, GtkIconView *icon_view,
                         GtkListStore *store) {
    if (!filepath) return;

    gchar *base = g_path_get_basename(filepath);
    gchar *select_part = g_strdup(base);

    if (!g_file_test(filepath, G_FILE_TEST_IS_DIR)) {
        gchar *dot = g_strrstr(select_part, ".");
        if (dot && dot != select_part)
            *dot = '\0';
    }

    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Rename", NULL, GTK_DIALOG_DESTROY_WITH_PARENT,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Rename", GTK_RESPONSE_OK, NULL);
    gtk_window_set_default_size(GTK_WINDOW(dialog), 320, -1);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_OK);

    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), base);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);

    GtkWidget *content = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(content), 8);
    gtk_box_pack_start(GTK_BOX(content), entry, FALSE, FALSE, 0);
    gtk_widget_show_all(content);

    RenameData *data = g_new0(RenameData, 1);
    data->dialog = dialog;
    data->entry = entry;
    data->icon_view = icon_view;
    data->store = store;
    data->filepath = g_strdup(filepath);
    g_object_set_data_full(G_OBJECT(dialog), "rename-data", data, free_rename_data);

    g_signal_connect(dialog, "response", G_CALLBACK(on_rename_response), data);

    gtk_widget_show(dialog);
    gtk_widget_grab_focus(entry);
    gtk_editable_select_region(GTK_EDITABLE(entry), 0, (gint) strlen(select_part));

    g_free(base);
    g_free(select_part);
}

/* "New Folder", "New Folder (2)", ... — never overwrite an existing entry. */
static std::string unique_desktop_name(const char *base, const char *extension) {
    gchar *desktop = win_desktop_dir();
    std::string name = std::string(base) + extension;

    for (int copy = 2;; copy++) {
        gchar *full = g_build_filename(desktop, name.c_str(), NULL);
        const bool exists = g_file_test(full, G_FILE_TEST_EXISTS);
        g_free(full);
        if (!exists) break;
        name = std::string(base) + " (" + std::to_string(copy) + ")" + extension;
    }

    g_free(desktop);
    return name;
}

static void create_desktop_entry(bool is_folder, GtkIconView *icon_view,
                                 GtkListStore *store) {
    const std::string name = unique_desktop_name(
        is_folder ? "New Folder" : "New Text Document",
        is_folder ? "" : ".txt");

    gchar *desktop = win_desktop_dir();
    gchar *path = g_build_filename(desktop, name.c_str(), NULL);
    g_free(desktop);

    const gboolean created = is_folder
        ? g_mkdir(path, 0777) == 0
        : g_file_set_contents(path, "", 0, NULL);

    if (!created) {
        g_warning("Could not create %s", path);
        g_free(path);
        return;
    }

    repopulate_desktop(icon_view, store, FALSE);

    /* Explorer creates the item and leaves the name selected for typing. */
    start_rename(path, icon_view, store);
    g_free(path);
}

static void open_display_properties(void) {
    gchar *exe_dir = get_executable_dir();
    gchar *settings = g_build_filename(exe_dir, "monitor-settings.exe", NULL);
    const gboolean have_settings = g_file_test(settings, G_FILE_TEST_EXISTS);
    g_free(exe_dir);

    if (have_settings)
        ShellExecuteA(NULL, "open", settings, NULL, NULL, SW_SHOWNORMAL);
    else
        ShellExecuteW(NULL, L"open", L"control.exe", L"desk.cpl", NULL, SW_SHOWNORMAL);

    g_free(settings);
}

static GtkIconView *menu_icon_view(GtkMenuItem *item) {
    return GTK_ICON_VIEW(g_object_get_data(G_OBJECT(item), "icon-view"));
}

static const gchar *menu_filepath(GtkMenuItem *item) {
    return (const gchar *)g_object_get_data(G_OBJECT(item), "filepath");
}

static GtkWidget *menu_item_with_path(const char *label, const gchar *filepath,
                                      GtkIconView *icon_view, GCallback callback) {
    GtkWidget *item = gtk_menu_item_new_with_label(label);

    if (filepath)
        g_object_set_data_full(G_OBJECT(item), "filepath", g_strdup(filepath), g_free);
    if (icon_view)
        g_object_set_data(G_OBJECT(item), "icon-view", icon_view);

    g_signal_connect(item, "activate", callback, NULL);
    return item;
}

static void on_open_item_activate(GtkMenuItem *item, gpointer) {
    open_desktop_entry(menu_filepath(item));
}

static void on_rename_item_activate(GtkMenuItem *item, gpointer) {
    GtkIconView *icon_view = menu_icon_view(item);
    if (!icon_view) return;

    start_rename(menu_filepath(item), icon_view,
                 GTK_LIST_STORE(gtk_icon_view_get_model(icon_view)));
}

static void on_properties_item_activate(GtkMenuItem *item, gpointer) {
    show_properties(menu_filepath(item));
}

/* ---------------------------------------------------------------------------
 * Drag & drop and cut / copy / paste
 *
 * Dragging an icon offers its path as text/uri-list, so it can be dropped into
 * Explorer or into a folder window. A drop onto the desktop copies (or moves)
 * the files into the Desktop folder. The same transfer helper backs Ctrl+C /
 * Ctrl+X / Ctrl+V and the two context menus. A drop of a desktop file onto the
 * desktop itself is a no-op instead of a file copied onto its own name.
 * ------------------------------------------------------------------------ */

/* The selected paths, one newly allocated string each. Free with
 * free_path_list(). */
static GList *selected_paths(GtkIconView *icon_view) {
    GList *paths = NULL;
    GtkTreeModel *model = gtk_icon_view_get_model(icon_view);
    if (!model) return NULL;

    GList *items = gtk_icon_view_get_selected_items(icon_view);
    for (GList *l = items; l; l = l->next) {
        GtkTreeIter iter;
        gchar *filepath = NULL;

        if (gtk_tree_model_get_iter(model, &iter, (GtkTreePath *)l->data)) {
            gtk_tree_model_get(model, &iter, 2, &filepath, -1);
            if (filepath && !is_system_entry(filepath))
                paths = g_list_prepend(paths, filepath);
            else
                g_free(filepath);
        }
        gtk_tree_path_free((GtkTreePath *)l->data);
    }
    g_list_free(items);

    return g_list_reverse(paths);
}

static void free_path_list(GList *paths) {
    g_list_free_full(paths, g_free);
}

/* Windows paths are case-insensitive, so the parent directory is compared
 * without case. */
static bool parent_is(const gchar *path, const gchar *directory) {
    gchar *parent = g_path_get_dirname(path);
    gchar *canon_parent = g_canonicalize_filename(parent, NULL);
    gchar *canon_dir = g_canonicalize_filename(directory, NULL);
    const bool same = g_ascii_strcasecmp(canon_parent, canon_dir) == 0;

    g_free(parent);
    g_free(canon_parent);
    g_free(canon_dir);
    return same;
}

/* TRUE when `path` is `directory` or lies below it. Used to refuse a folder
 * dropped into its own subtree. */
static bool directory_contains(const gchar *directory, const gchar *path) {
    gchar *canon_dir = g_canonicalize_filename(directory, NULL);
    gchar *canon_path = g_canonicalize_filename(path, NULL);
    const size_t length = strlen(canon_dir);

    const bool inside = g_ascii_strncasecmp(canon_dir, canon_path, length) == 0 &&
                        (canon_path[length] == '\0' || canon_path[length] == '\\' ||
                         canon_path[length] == '/');

    g_free(canon_dir);
    g_free(canon_path);
    return inside;
}

/* "Name.ext" -> "Name (2).ext", "Folder" -> "Folder (2)"; never overwrites an
 * existing entry. Returns a newly allocated path, or NULL if no free name was
 * found (practically unreachable). */
static gchar *unique_path_in(const gchar *directory, const gchar *basename) {
    gchar *candidate = g_build_filename(directory, basename, NULL);
    if (!g_file_test(candidate, G_FILE_TEST_EXISTS)) return candidate;
    g_free(candidate);

    gchar *stem = g_strdup(basename);
    gchar *extension = g_strrstr(stem, ".");
    gchar *suffix = NULL;

    if (extension && extension != stem) {
        suffix = g_strdup(extension);
        *extension = '\0';
    }

    candidate = NULL;
    for (int copy = 2; copy < 10000; copy++) {
        gchar *name = suffix
            ? g_strdup_printf("%s (%d)%s", stem, copy, suffix)
            : g_strdup_printf("%s (%d)", stem, copy);

        candidate = g_build_filename(directory, name, NULL);
        g_free(name);

        if (!g_file_test(candidate, G_FILE_TEST_EXISTS)) break;
        g_free(candidate);
        candidate = NULL;
    }

    g_free(suffix);
    g_free(stem);
    return candidate;
}

static gboolean copy_or_move(const gchar *source, const gchar *target,
                             gboolean move, GError **error) {
    GFile *from = g_file_new_for_path(source);
    GFile *to = g_file_new_for_path(target);
    const GFileCopyFlags flags = G_FILE_COPY_NOFOLLOW_SYMLINKS;

    /* GIO copies folders recursively and falls back to copy + delete when a
     * move crosses volumes. */
    const gboolean done = move
        ? g_file_move(from, to, flags, NULL, NULL, NULL, error)
        : g_file_copy(from, to, flags, NULL, NULL, NULL, error);

    g_object_unref(from);
    g_object_unref(to);
    return done;
}

/* Copies or moves every source into `directory`. Entries already in the
 * Desktop folder and folders that contain it are skipped. One failure does not
 * stop the remaining files; the number of failures is returned. */
static int transfer_into_directory(GList *sources, const gchar *directory,
                                   gboolean move) {
    const std::string desktop = get_desktop_path();
    int failures = 0;

    for (GList *l = sources; l; l = l->next) {
        const gchar *source = (const gchar *)l->data;

        if (!source || !*source) continue;
        if (parent_is(source, desktop.c_str())) continue;
        if (g_file_test(source, G_FILE_TEST_IS_DIR) &&
            directory_contains(source, desktop.c_str())) continue;

        gchar *basename = g_path_get_basename(source);
        gchar *target = unique_path_in(directory, basename);
        g_free(basename);

        if (!target) {
            failures++;
            continue;
        }

        GError *error = NULL;
        if (!copy_or_move(source, target, move, &error)) {
            g_warning("Could not %s %s: %s", move ? "move" : "copy", source,
                      error ? error->message : "unknown error");
            g_clear_error(&error);
            failures++;
        }
        g_free(target);
    }

    return failures;
}

static void show_transfer_error(GtkWindow *parent, int failures) {
    GtkWidget *error = gtk_message_dialog_new(
        parent, GTK_DIALOG_DESTROY_WITH_PARENT, GTK_MESSAGE_ERROR,
        GTK_BUTTONS_OK,
        failures == 1
            ? "One item could not be copied or moved."
            : "%d items could not be copied or moved.", failures);

    g_signal_connect(error, "response", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show(error);
}

/* Cut / copy always use the whole selection, not just the clicked icon. */
static void clipboard_from_selection(GtkIconView *icon_view, gboolean cut) {
    GList *paths = selected_paths(icon_view);
    if (paths) win_clipboard_copy_files(paths, cut);
    free_path_list(paths);
}

static void paste_clipboard(GtkIconView *icon_view, GtkListStore *store) {
    GList *sources = win_clipboard_read_files();
    if (!sources) return;

    const gboolean move = win_clipboard_prefers_move();
    const std::string desktop = get_desktop_path();
    const int failures = transfer_into_directory(sources, desktop.c_str(), move);
    free_path_list(sources);

    repopulate_desktop(icon_view, store, FALSE);
    if (failures > 0) show_transfer_error(NULL, failures);
}

/* --- GTK drag & drop ---------------------------------------------------- */

static void on_drag_data_get(GtkWidget *widget, GdkDragContext *context,
                             GtkSelectionData *data, guint info, guint time,
                             gpointer user_data) {
    (void)context;
    (void)time;
    (void)user_data;

    GList *paths = selected_paths(GTK_ICON_VIEW(widget));
    if (!paths) return;

    if (info == 0) {
        gchar **uris = g_new0(gchar *, g_list_length(paths) + 1);
        guint count = 0;

        for (GList *l = paths; l; l = l->next)
            uris[count++] = g_filename_to_uri((const gchar *)l->data, NULL, NULL);

        gtk_selection_data_set_uris(data, uris);

        for (guint i = 0; i < count; i++) g_free(uris[i]);
        g_free(uris);
    } else {
        GString *text = g_string_new(NULL);

        for (GList *l = paths; l; l = l->next) {
            if (text->len) g_string_append_c(text, '\n');
            g_string_append(text, (const gchar *)l->data);
        }

        gtk_selection_data_set_text(data, text->str, -1);
        g_string_free(text, TRUE);
    }

    free_path_list(paths);
}

/* text/uri-list first; a plain newline separated path list as a fallback for
 * sources that offer nothing else. */
static GList *paths_from_selection_data(GtkSelectionData *data) {
    GList *paths = NULL;
    gchar **uris = gtk_selection_data_get_uris(data);

    if (uris) {
        for (int i = 0; uris[i]; i++) {
            gchar *path = g_filename_from_uri(uris[i], NULL, NULL);
            if (path) paths = g_list_prepend(paths, path);
        }
        g_strfreev(uris);
    }

    if (!paths) {
        const guchar *text = gtk_selection_data_get_text(data);

        if (text) {
            gchar **lines = g_strsplit((const gchar *)text, "\n", -1);
            for (int i = 0; lines[i]; i++) {
                gchar *line = g_strstrip(lines[i]);
                if (*line) paths = g_list_prepend(paths, g_strdup(line));
            }
            g_strfreev(lines);
        }
    }

    return g_list_reverse(paths);
}

static void on_drag_data_received(GtkWidget *widget, GdkDragContext *context,
                                  gint x, gint y, GtkSelectionData *data,
                                  guint info, guint time, gpointer user_data) {
    (void)x;
    (void)y;
    (void)info;
    (void)user_data;

    GtkIconView *icon_view = GTK_ICON_VIEW(widget);
    GList *sources = paths_from_selection_data(data);
    const gboolean move = gdk_drag_context_get_selected_action(context) == GDK_ACTION_MOVE;
    int failures = 0;

    if (sources) {
        const std::string desktop = get_desktop_path();
        failures = transfer_into_directory(sources, desktop.c_str(), move);
        free_path_list(sources);

        /* The refresh is cheap when the folder did not change: a desktop icon
         * dropped onto the desktop ends here without copying anything. */
        repopulate_desktop(icon_view,
                           GTK_LIST_STORE(gtk_icon_view_get_model(icon_view)), FALSE);

        if (failures > 0) show_transfer_error(NULL, failures);
    }

    /* The source keeps its files either way; a move already deleted them
     * itself, so delete_data stays FALSE. */
    gtk_drag_finish(context, failures == 0, FALSE, time);
}

static gboolean on_desktop_key_press(GtkWidget *widget, GdkEventKey *event,
                                     gpointer user_data) {
    (void)widget;
    if (!(event->state & GDK_CONTROL_MASK)) return FALSE;

    GtkIconView *icon_view = GTK_ICON_VIEW(user_data);
    if (!icon_view) return FALSE;

    const guint key = gdk_keyval_to_lower(event->keyval);

    if (key == GDK_KEY_c) {
        clipboard_from_selection(icon_view, FALSE);
        return TRUE;
    }
    if (key == GDK_KEY_x) {
        clipboard_from_selection(icon_view, TRUE);
        return TRUE;
    }
    if (key == GDK_KEY_v) {
        paste_clipboard(icon_view,
                        GTK_LIST_STORE(gtk_icon_view_get_model(icon_view)));
        return TRUE;
    }

    return FALSE;
}

static void on_copy_item_activate(GtkMenuItem *item, gpointer) {
    GtkIconView *icon_view = menu_icon_view(item);

    if (icon_view) {
        clipboard_from_selection(icon_view, FALSE);
    } else if (menu_filepath(item)) {
        /* Kept for callers that only pass a path. */
        copy_file_to_clipboard(menu_filepath(item));
    }
}

static void on_cut_item_activate(GtkMenuItem *item, gpointer) {
    GtkIconView *icon_view = menu_icon_view(item);
    if (icon_view) clipboard_from_selection(icon_view, TRUE);
}

static void on_paste_item_activate(GtkMenuItem *item, gpointer) {
    GtkIconView *icon_view = menu_icon_view(item);
    if (!icon_view) return;

    paste_clipboard(icon_view,
                    GTK_LIST_STORE(gtk_icon_view_get_model(icon_view)));
}

static void on_new_item_activate(GtkMenuItem *item, gpointer user_data) {
    GtkIconView *icon_view = menu_icon_view(item);
    if (!icon_view) return;

    create_desktop_entry(GPOINTER_TO_INT(user_data), icon_view,
                         GTK_LIST_STORE(gtk_icon_view_get_model(icon_view)));
}

static void on_change_background_activate(GtkMenuItem *item, gpointer user_data);

static void on_display_properties_activate(GtkMenuItem *, gpointer) {    open_display_properties();
}

static void popup_menu(GtkWidget *menu, GdkEventButton *event) {
    /* A popped-up menu is owned by nobody, so destroy it when it closes. */
    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);
    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), (GdkEvent *)event);
}

static void show_item_menu(GtkIconView *icon_view, const gchar *filepath,
                           GdkEventButton *event) {
    GtkWidget *menu = gtk_menu_new();

    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Open", filepath, NULL,
                            G_CALLBACK(on_open_item_activate)));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Cut", filepath, icon_view,
                            G_CALLBACK(on_cut_item_activate)));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Copy", filepath, icon_view,
                            G_CALLBACK(on_copy_item_activate)));

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Rename", filepath, icon_view,
                            G_CALLBACK(on_rename_item_activate)));
    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Delete to Recycle Bin", filepath, icon_view,
                            G_CALLBACK(on_remove_item_activate)));

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Properties", filepath, NULL,
                            G_CALLBACK(on_properties_item_activate)));

    popup_menu(menu, event);
}

/* The Recycle Bin icon asks before it empties the bin, exactly like Cabinet's
 * own "Empty Recycle Bin" entry. */
static void empty_bin_response(GtkDialog *dialog, gint response, gpointer user_data) {
    (void) user_data;
    gtk_widget_destroy(GTK_WIDGET(dialog));
    if (response != GTK_RESPONSE_YES) return;
    SHEmptyRecycleBinW(NULL, NULL,
                       SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI | SHERB_NOSOUND);
}

static void on_empty_bin_activate(GtkMenuItem *item, gpointer user_data) {
    (void) item;
    (void) user_data;

    GtkWidget *dialog = gtk_message_dialog_new(NULL,
                                               GTK_DIALOG_DESTROY_WITH_PARENT,
                                               GTK_MESSAGE_QUESTION,
                                               GTK_BUTTONS_YES_NO,
                                               "Delete all items in the Recycle Bin?");
    gtk_window_set_title(GTK_WINDOW(dialog), "Empty Recycle Bin");
    g_signal_connect(dialog, "response", G_CALLBACK(empty_bin_response), NULL);
    gtk_widget_show(dialog);
}

static void show_system_item_menu(GtkIconView *icon_view, const gchar *filepath,
                                  GdkEventButton *event) {
    GtkWidget *menu = gtk_menu_new();

    gtk_menu_shell_append(GTK_MENU_SHELL(menu),
        menu_item_with_path("Open", filepath, icon_view,
                            G_CALLBACK(on_open_item_activate)));

    if (g_strcmp0(filepath, SYSTEM_RECYCLE_BIN) == 0) {
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

        GtkWidget *empty_item = gtk_menu_item_new_with_label("Empty Recycle Bin");
        g_signal_connect(empty_item, "activate",
                         G_CALLBACK(on_empty_bin_activate), NULL);
        gtk_menu_shell_append(GTK_MENU_SHELL(menu), empty_item);
    }

    popup_menu(menu, event);
}

static void show_desktop_menu(GtkIconView *icon_view, GdkEventButton *event) {
    GtkWidget *menu = gtk_menu_new();

    GtkWidget *new_item = gtk_menu_item_new_with_label("New");
    GtkWidget *new_menu = gtk_menu_new();

    GtkWidget *new_folder = gtk_menu_item_new_with_label("Folder");
    g_object_set_data(G_OBJECT(new_folder), "icon-view", icon_view);
    g_signal_connect(new_folder, "activate", G_CALLBACK(on_new_item_activate),
                     GINT_TO_POINTER(1));
    gtk_menu_shell_append(GTK_MENU_SHELL(new_menu), new_folder);

    GtkWidget *new_document = gtk_menu_item_new_with_label("Text Document");
    g_object_set_data(G_OBJECT(new_document), "icon-view", icon_view);
    g_signal_connect(new_document, "activate", G_CALLBACK(on_new_item_activate),
                     GINT_TO_POINTER(0));
    gtk_menu_shell_append(GTK_MENU_SHELL(new_menu), new_document);

    gtk_menu_item_set_submenu(GTK_MENU_ITEM(new_item), new_menu);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), new_item);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    /* Paste is disabled while the clipboard holds no files, like Explorer. */
    GtkWidget *paste_item = gtk_menu_item_new_with_label("Paste");
    g_object_set_data(G_OBJECT(paste_item), "icon-view", icon_view);
    gtk_widget_set_sensitive(paste_item, IsClipboardFormatAvailable(CF_HDROP));
    g_signal_connect(paste_item, "activate",
                     G_CALLBACK(on_paste_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), paste_item);

    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    GtkWidget *background_item = gtk_menu_item_new_with_label("Change Background...");
    g_signal_connect(background_item, "activate",
                     G_CALLBACK(on_change_background_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), background_item);

    GtkWidget *properties_item = gtk_menu_item_new_with_label("Properties");
    g_signal_connect(properties_item, "activate",
                     G_CALLBACK(on_display_properties_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), properties_item);

    popup_menu(menu, event);
}

gboolean on_button_press_event(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    if (event->button != 3) return FALSE;

    GtkIconView *icon_view = GTK_ICON_VIEW(widget);
    GtkTreePath *path = gtk_icon_view_get_path_at_pos(icon_view, event->x, event->y);

    if (!path) {
        /* Empty desktop: Windows clears the selection and shows the background
         * menu (New / Properties). */
        gtk_icon_view_unselect_all(icon_view);
        show_desktop_menu(icon_view, event);
        return TRUE;
    }

    gtk_icon_view_select_path(icon_view, path);

    GtkTreeModel *model = gtk_icon_view_get_model(icon_view);
    GtkTreeIter iter;
    gtk_tree_model_get_iter(model, &iter, path);

    gchar *filepath = NULL;
    gtk_tree_model_get(model, &iter, 2, &filepath, -1);

    if (filepath) {
        if (is_system_entry(filepath))
            show_system_item_menu(icon_view, filepath, event);
        else
            show_item_menu(icon_view, filepath, event);
        g_free(filepath);
    }

    gtk_tree_path_free(path);
    return TRUE;
}

// The wallpaper is decoded once per size instead of being scaled on every
// expose: a full screen bilinear scale per redraw allocated megabytes that were
// dropped again immediately, on the thread that has to keep the desktop
// responsive.
struct BackgroundPainter {
    gchar *path;
    GdkPixbuf *scaled;
    int scaled_width;
    int scaled_height;
    gint64 seen_mtime;   // stamp of the file the cached bitmap came from
    goffset seen_size;
};

gboolean on_draw(GtkWidget *widget, cairo_t *cr, gpointer user_data) {
    BackgroundPainter *painter = (BackgroundPainter *)user_data;
    if (!painter || !painter->path) return FALSE;

    GtkAllocation allocation;
    gtk_widget_get_allocation(widget, &allocation);
    const int window_width = allocation.width;
    const int window_height = allocation.height;
    if (window_width <= 0 || window_height <= 0) return FALSE;

    if (!painter->scaled ||
        painter->scaled_width != window_width ||
        painter->scaled_height != window_height) {
        // Decode straight to the window size; keeping the full resolution copy
        // around only to shrink it cost tens of megabytes for nothing.
        GdkPixbuf *scaled = gdk_pixbuf_new_from_file_at_scale(
            painter->path, window_width, window_height, FALSE, NULL);
        if (!scaled) return FALSE;

        if (painter->scaled) g_object_unref(painter->scaled);
        painter->scaled = scaled;
        painter->scaled_width = window_width;
        painter->scaled_height = window_height;
    }

    gdk_cairo_set_source_pixbuf(cr, painter->scaled, 0, 0);
    cairo_paint(cr);
    return FALSE;
}


/* ---------------------------------------------------------------------------
 * Changing the wallpaper
 *
 * The desktop menu opens the classic Windows "Open" dialog. Any image the
 * bundled gdk-pixbuf can decode (PNG, JPEG, BMP, GIF) is re-encoded and written
 * over background.png next to the .exe, so the desktop always starts from a PNG
 * and the choice survives a restart. On top of that only the decoded copy is
 * invalidated; on_draw() rescales the new file on the next repaint.
 * ------------------------------------------------------------------------ */

/* Both are set in main(); the menu handler needs the window to repaint and the
 * painter to drop the cached pixbuf. */
static GtkWidget *background_window = NULL;
static BackgroundPainter *background_painter = NULL;

static gchar *background_png_path(void)
{
    gchar *exe_dir = get_executable_dir();
    gchar *path = g_build_filename(exe_dir, "background.png", NULL);
    g_free(exe_dir);
    return path;
}

static void show_background_error(const gchar *detail)
{
    GtkWidget *dialog = gtk_message_dialog_new(
        NULL, GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
        "The background image could not be changed.");
    gtk_message_dialog_format_secondary_text(
        GTK_MESSAGE_DIALOG(dialog), "%s",
        detail ? detail : "The image could not be read or saved as PNG.");
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static gboolean background_save_png(const gchar *source, GError **error)
{
    GdkPixbuf *image = gdk_pixbuf_new_from_file(source, error);
    if (!image) return FALSE;

    gchar *target = background_png_path();
    gboolean saved = gdk_pixbuf_save(image, target, "png", error,
                                     "compression", "6", NULL);
    g_object_unref(image);
    g_free(target);
    return saved;
}

static void background_reload(void)
{
    if (background_painter) {
        if (background_painter->scaled) {
            g_object_unref(background_painter->scaled);
            background_painter->scaled = NULL;
        }
        background_painter->scaled_width = 0;
        background_painter->scaled_height = 0;
    }
    if (background_window) gtk_widget_queue_draw(background_window);
}

/* Another program can rewrite background.png while the desktop is running
 * (ImageViewer's "Set as Wallpaper", a drag-and-drop copy).  The stamp is
 * polled instead of using a file monitor, which would need its own message
 * loop for one file. */
static gboolean watch_background_file(gpointer data)
{
    BackgroundPainter *painter = (BackgroundPainter *)data;
    if (!painter || !painter->path) return G_SOURCE_CONTINUE;

    GStatBuf stamp;
    if (g_stat(painter->path, &stamp) != 0) return G_SOURCE_CONTINUE;

    if (stamp.st_mtime != painter->seen_mtime ||
        (goffset)stamp.st_size != painter->seen_size) {
        painter->seen_mtime = stamp.st_mtime;
        painter->seen_size = (goffset)stamp.st_size;
        background_reload();
    }
    return G_SOURCE_CONTINUE;
}

static void apply_background_file(const wchar_t *wide_path)
{
    gchar *path = win_wide_to_utf8(wide_path);
    if (!path) return;

    GError *error = NULL;
    const gboolean saved = background_save_png(path, &error);
    g_free(path);

    if (!saved) {
        show_background_error(error ? error->message : NULL);
        if (error) g_error_free(error);
        return;
    }
    background_reload();
}

static void on_change_background_activate(GtkMenuItem *, gpointer)
{
    wchar_t file[MAX_PATH] = {0};
    OPENFILENAMEW dialog;
    ZeroMemory(&dialog, sizeof(dialog));
    dialog.lStructSize = sizeof(dialog);
    dialog.hwndOwner = NULL;
    dialog.lpstrFile = file;
    dialog.nMaxFile = MAX_PATH;
    dialog.lpstrTitle = L"Change Desktop Background";
    static const wchar_t filter[] =
        L"Image Files\0*.png;*.jpg;*.jpeg;*.bmp;*.gif\0"
        L"PNG Image\0*.png\0"
        L"All Files\0*.*\0\0";
    dialog.lpstrFilter = filter;
    dialog.lpstrDefExt = L"png";
    dialog.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_EXPLORER |
                   OFN_HIDEREADONLY | OFN_NOCHANGEDIR;

    if (GetOpenFileNameW(&dialog)) apply_background_file(file);
}


static HANDLE desktop_watch_stop = NULL;
// At most one refresh may be queued: copying a file fires a burst of change
// notifications and each one used to rebuild the whole icon list (with a COM
// icon extraction per entry) on the main loop.
static std::atomic<bool> desktop_refresh_pending{false};
static gboolean refresh_desktop_from_watcher(gpointer data) {
   auto* widgets = static_cast<std::pair<GtkIconView*, GtkListStore*>*>(data);
    GtkIconView* icon_view = widgets->first;
    GtkListStore* store = widgets->second;
    desktop_refresh_pending = false;
    try {
        /* A copy fires a burst of notifications and each used to rebuild the
         * whole list; the fingerprint check turns the repeats into no-ops. */
        repopulate_desktop(icon_view, store, FALSE);
    } catch (const std::exception& error) {
        g_warning("Failed to refresh desktop after a filesystem change: %s", error.what());
     }
    g_object_unref(store);
    g_object_unref(icon_view);
    delete widgets;
    return G_SOURCE_REMOVE;
}
 
 static void watch_desktop_directory(GtkIconView *icon_view, GtkListStore *store) {
    const HRESULT com_result = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    const bool uninitialize_com = SUCCEEDED(com_result);
    const std::string path = get_desktop_path();
    HANDLE directory = CreateFileA(path.c_str(), FILE_LIST_DIRECTORY,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, NULL, OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, NULL);
    if (directory == INVALID_HANDLE_VALUE) {
        if (uninitialize_com) CoUninitialize();
        return;
    }
    HANDLE changed_event = CreateEventA(NULL, TRUE, FALSE, NULL);
    if (!changed_event) {
        CloseHandle(directory);
        if (uninitialize_com) CoUninitialize();
        return;
    }
    // Small buffers overflow on a burst of changes, which loses notifications.
    char buffer[32 * 1024];
    for (;;) {
        OVERLAPPED overlapped = {};
        overlapped.hEvent = changed_event;
        ResetEvent(changed_event);
        if (!ReadDirectoryChangesW(directory, buffer, sizeof(buffer), FALSE,
                FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE |
                    FILE_NOTIFY_CHANGE_LAST_WRITE,
                NULL, &overlapped, NULL)) break;
        HANDLE waits[] = { changed_event, desktop_watch_stop };
        DWORD wait_result = WaitForMultipleObjects(2, waits, FALSE, INFINITE);
        if (wait_result == WAIT_OBJECT_0 + 1) {
            CancelIoEx(directory, &overlapped);
            DWORD ignored = 0;
            GetOverlappedResult(directory, &overlapped, &ignored, TRUE);
            break;
        }
        if (wait_result != WAIT_OBJECT_0) break;
        // A failed completion means the change buffer overflowed and changes
        // were lost, so refresh anyway instead of skipping this notification.
        DWORD bytes_returned = 0;
        GetOverlappedResult(directory, &overlapped, &bytes_returned, FALSE);
        if (desktop_refresh_pending.exchange(true)) continue;
        auto* widgets = new std::pair<GtkIconView*, GtkListStore*>(
            GTK_ICON_VIEW(g_object_ref(icon_view)), GTK_LIST_STORE(g_object_ref(store)));
        if (g_idle_add(refresh_desktop_from_watcher, widgets) == 0) {
            desktop_refresh_pending = false;
            g_object_unref(widgets->first);
            g_object_unref(widgets->second);
            delete widgets;
        }
   }
    CloseHandle(changed_event);
    CloseHandle(directory);
    if (uninitialize_com) CoUninitialize();
 }
 

gboolean delayed_startup_refresh(gpointer data) {
    auto tup = static_cast<std::pair<GtkIconView*, GtkListStore*>*>(data);

    /* Second paint: normally a no-op now that the fingerprint is known. */
    repopulate_desktop(tup->first, tup->second, FALSE);

    delete tup;
    return G_SOURCE_REMOVE;
}

int main(int argc, char *argv[]) {
    gtk_init(&argc, &argv);
    load_custom_css();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    GtkWidget *window;
    GtkWidget *box;
    GtkListStore *store;
    GtkWidget *icon_view;

    // Create a POPUP window instead of TOPLEVEL - crucial for reparenting
    window = gtk_window_new(GTK_WINDOW_POPUP);
    gtk_window_set_title(GTK_WINDOW(window), "Desktop Files");

    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    
    // No decorations, full screen
    gtk_window_set_decorated(GTK_WINDOW(window), FALSE);
    gtk_window_fullscreen(GTK_WINDOW(window));

    GdkScreen *screen = gtk_window_get_screen(GTK_WINDOW(window));
    GdkVisual *visual = gdk_screen_get_rgba_visual(screen);
    if (visual != NULL && gdk_screen_is_composited(screen)) {
        gtk_widget_set_visual(window, visual);
    }
    gtk_widget_set_app_paintable(window, TRUE);

    box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(window), box);

    store = gtk_list_store_new(3, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING);

    icon_view = gtk_icon_view_new_with_model(GTK_TREE_MODEL(store));
    gtk_icon_view_set_text_column(GTK_ICON_VIEW(icon_view), 1);
    gtk_icon_view_set_pixbuf_column(GTK_ICON_VIEW(icon_view), 0);
    
    gtk_icon_view_set_item_width(GTK_ICON_VIEW(icon_view), ICON_SIZE);
    gtk_icon_view_set_spacing(GTK_ICON_VIEW(icon_view), 0);
    gtk_icon_view_set_margin(GTK_ICON_VIEW(icon_view), 0);

    GtkCssProvider *css_provider = gtk_css_provider_new();
    gtk_css_provider_load_from_data(css_provider, 
        "iconview { background-color: transparent; color: white; }"
        "iconview > *:selected { background-color: rgba(0,0,139,0.5); border-radius: 0px; }"
        "#selected-label { background-color: rgba(0,0,255,0.5); }", -1, NULL);
    gtk_style_context_add_provider_for_screen(
        gdk_screen_get_default(),
        GTK_STYLE_PROVIDER(css_provider),
        GTK_STYLE_PROVIDER_PRIORITY_USER
    );
    g_object_unref(css_provider);

    g_signal_connect(icon_view, "item-activated", G_CALLBACK(item_activated), NULL);
    g_signal_connect(icon_view, "button-press-event", G_CALLBACK(on_button_press_event), NULL);

    /* Drag icons out as text/uri-list, and accept files dropped onto the
     * desktop. The target info doubles as the data kind: 0 is uri-list,
     * 1 is a plain path list. */
    GtkTargetEntry drag_targets[] = {
        {(gchar *)"text/uri-list", 0, 0},
        {(gchar *)"text/plain", 0, 1}
    };
    /* GtkIconView only starts a drag once it was told it is a model drag
     * source; a plain gtk_drag_source_set() is never used by its own
     * button handling. The data still comes from our drag-data-get
     * handler, so the drag carries the whole selection. */
    gtk_icon_view_enable_model_drag_source(GTK_ICON_VIEW(icon_view),
                                           GDK_BUTTON1_MASK, drag_targets,
                                           G_N_ELEMENTS(drag_targets),
                                           (GdkDragAction)(GDK_ACTION_COPY | GDK_ACTION_MOVE));
    gtk_drag_dest_set(icon_view, GTK_DEST_DEFAULT_ALL, drag_targets,
                      G_N_ELEMENTS(drag_targets),
                      (GdkDragAction)(GDK_ACTION_COPY | GDK_ACTION_MOVE));

    g_signal_connect(icon_view, "drag-data-get",
                     G_CALLBACK(on_drag_data_get), NULL);
    g_signal_connect(icon_view, "drag-data-received",
                     G_CALLBACK(on_drag_data_received), NULL);
    g_signal_connect(window, "key-press-event",
                     G_CALLBACK(on_desktop_key_press), icon_view);
    gtk_widget_add_events(window, GDK_KEY_PRESS_MASK);
    gtk_box_pack_start(GTK_BOX(box), icon_view, TRUE, TRUE, 0);

    /* First paint through the same refresh the watcher uses, so the startup
     * pass is not repeated a second later with a second set of icons. */
    repopulate_desktop(GTK_ICON_VIEW(icon_view), store, TRUE);

    gchar *exe_dir = get_executable_dir();
    gchar *background_path = g_build_filename(exe_dir, "background.png", NULL);
    g_free(exe_dir);
    if (!g_file_test(background_path, G_FILE_TEST_EXISTS)) {
        g_warning("Failed to load background image: %s is missing", background_path);
    }

    // on_draw() decodes the wallpaper at the window size and caches it.
    BackgroundPainter *painter = g_new0(BackgroundPainter, 1);
    painter->path = background_path; // owned by the painter from here on
    background_window = window;
    background_painter = painter;

    GStatBuf background_stamp;
    if (g_stat(background_path, &background_stamp) == 0) {
        painter->seen_mtime = background_stamp.st_mtime;
        painter->seen_size = (goffset)background_stamp.st_size;
    }
    g_timeout_add_seconds(2, watch_background_file, painter);
    g_signal_connect(window, "draw", G_CALLBACK(on_draw), painter);

    gtk_widget_show_all(window);

    // CRITICAL: Reparent to WorkerW after window is realized
    // We use a timeout to ensure the window is fully realized
    g_timeout_add(100, (GSourceFunc)+[](gpointer data) -> gboolean {
        reparent_to_workerw(GTK_WIDGET(data));
        return G_SOURCE_REMOVE;
    }, window);

    g_timeout_add(1000, delayed_startup_refresh,
                  new std::pair<GtkIconView*, GtkListStore*>(
                      GTK_ICON_VIEW(icon_view), store));

desktop_watch_stop = CreateEventA(NULL, TRUE, FALSE, NULL);
   std::thread watcher;
    if (desktop_watch_stop)
        watcher = std::thread(watch_desktop_directory, GTK_ICON_VIEW(icon_view), store);
 
     gtk_main();
    if (desktop_watch_stop) {
        SetEvent(desktop_watch_stop);
        if (watcher.joinable()) watcher.join();
        CloseHandle(desktop_watch_stop);
        desktop_watch_stop = NULL;
    }


    CoUninitialize();

    background_painter = NULL;
    background_window = NULL;
    if (painter->scaled) g_object_unref(painter->scaled);
    g_free(painter->path);
    g_free(painter);
    
    return 0;
}
