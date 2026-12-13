/*
 * traybox - GTK notification-area view for Cabinet-Shell.
 *
 * trayhost.exe owns the Shell_TrayWnd endpoint and receives Shell_NotifyIcon
 * registrations.  It publishes a pointer-free snapshot (including copied
 * 32x32 RGBA icon pixels) through trayipc.h shared memory.  traybox.exe reads
 * that snapshot and displays the actual registered icons; it no longer walks
 * Explorer's UI Automation tree.
 *
 * trayhost.exe is started from this program's own folder when the window
 * opens (unless a Shell_TrayWnd endpoint is already running), and the list
 * refreshes as soon as the host publishes its first snapshot.
 *
 * Mouse and keyboard events on an item are translated into native tray
 * callback messages and sent to trayhost for delivery to the registered owner
 * window. The shared-memory channel is read-only; registrations remain in
 * trayhost.
 */

#include "winutil.h"
#include "icons.h"
#include "gtkui.h"
#include "trayipc.h"

#include <gtk/gtk.h>
#include <gdk/gdkkeysyms.h>
#include <windows.h>
#include <shellapi.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <iterator>
#include <string>
#include <utility>
#include <vector>

namespace
{

struct TrayIcon
{
    std::uint32_t token = 0;
    std::uint32_t uid = 0;
    DWORD pid = 0;
    HWND owner = nullptr;
    std::uint32_t version = 0;
    std::uint32_t state = 0;
    std::uint32_t stateMask = 0;
    std::string infoTitle;
    std::string info;
    std::string name;
    std::string executable;
    std::vector<guchar> rgba;
};

struct App
{
    GtkWidget* window = nullptr;
    GtkWidget* list = nullptr;
    GtkWidget* status = nullptr;
    HANDLE mapping = nullptr;
    HANDLE mutex = nullptr;
    const trayipc::Snapshot* snapshot = nullptr;
    std::vector<TrayIcon> icons;
    std::uint64_t generation = 0;
    std::uint32_t focusedToken = 0;
    bool connected = false;
    bool everConnected = false;
    gint64 lastStartAttempt = 0;
};

void close_ipc(App* app)
{
    if (!app)
        return;
    if (app->snapshot)
    {
        UnmapViewOfFile(const_cast<trayipc::Snapshot*>(app->snapshot));
        app->snapshot = nullptr;
    }
    if (app->mapping)
    {
        CloseHandle(app->mapping);
        app->mapping = nullptr;
    }
    if (app->mutex)
    {
        CloseHandle(app->mutex);
        app->mutex = nullptr;
    }
    app->connected = false;
}

bool connect_ipc(App* app)
{
    if (app->connected && app->snapshot && app->mutex)
        return true;

    close_ipc(app);
    app->mapping = OpenFileMappingW(FILE_MAP_READ, FALSE, trayipc::kMappingName);
    if (!app->mapping)
        return false;

    app->snapshot = static_cast<const trayipc::Snapshot*>(MapViewOfFile(
        app->mapping, FILE_MAP_READ, 0, 0, sizeof(trayipc::Snapshot)));
    if (!app->snapshot)
    {
        close_ipc(app);
        return false;
    }

    app->mutex = OpenMutexW(SYNCHRONIZE | MUTEX_MODIFY_STATE, FALSE,
                            trayipc::kMutexName);
    if (!app->mutex)
    {
        close_ipc(app);
        return false;
    }

    app->connected = true;
    return true;
}

std::string wide_to_utf8(const WCHAR* value)
{
    if (!value || !*value)
        return {};
    char* converted = win_wide_to_utf8(reinterpret_cast<const wchar_t*>(value));
    std::string result = converted ? converted : "";
    g_free(converted);
    return result;
}

std::string executable_label(const std::string& path)
{
    if (path.empty())
        return "Notification icon";
    const std::size_t slash = path.find_last_of("\\/");
    return slash == std::string::npos ? path : path.substr(slash + 1);
}

bool read_snapshot(App* app, std::vector<TrayIcon>& output,
                   std::uint64_t& generation, std::uint32_t& focusedToken)
{
    if (!connect_ipc(app))
        return false;

    const DWORD wait = WaitForSingleObject(app->mutex, 500);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED)
        return false;

    bool valid = app->snapshot->magic == trayipc::kMagic &&
                 app->snapshot->version == trayipc::kVersion &&
                 app->snapshot->count <= trayipc::kMaxIcons;

    if (valid)
    {
        generation = app->snapshot->generation;
        focusedToken = app->snapshot->focusedToken;
        output.clear();
        output.reserve(app->snapshot->count);

        for (std::uint32_t i = 0; i < app->snapshot->count; ++i)
        {
            const trayipc::Icon& source = app->snapshot->icons[i];
            TrayIcon icon;
            icon.token = source.token;
            icon.uid = source.uid;
            icon.pid = source.ownerPid;
            icon.owner = reinterpret_cast<HWND>(
                static_cast<UINT_PTR>(source.ownerWindow));
            icon.version = source.version;
            icon.state = source.state;
            icon.stateMask = source.stateMask;
            icon.infoTitle = wide_to_utf8(source.infoTitle);
            icon.info = wide_to_utf8(source.info);
            icon.executable = wide_to_utf8(source.executable);
            icon.name = wide_to_utf8(source.tip);
            if (icon.name.empty())
                icon.name = executable_label(icon.executable);
            icon.rgba.assign(source.rgba,
                             source.rgba + trayipc::kPixelBytes);
            if (!((icon.stateMask & NIS_HIDDEN) && (icon.state & NIS_HIDDEN)))
                output.push_back(std::move(icon));
        }
    }

    ReleaseMutex(app->mutex);
    return valid;
}

HWND trayhost_window()
{
    return FindWindowW(trayipc::kWindowClass, nullptr);
}

/* Folder this program was started from; trayhost.exe is expected next to it. */
std::wstring executable_directory()
{
    wchar_t path[MAX_PATH * 4] = {};
    const DWORD length = GetModuleFileNameW(nullptr, path,
                                            static_cast<DWORD>(std::size(path)));
    if (!length || length >= std::size(path))
        return {};
    std::wstring full(path, length);
    const std::size_t slash = full.find_last_of(L"\\/");
    return slash == std::wstring::npos ? std::wstring() : full.substr(0, slash);
}

bool launch_trayhost()
{
    const std::wstring directory = executable_directory();
    if (directory.empty())
        return false;

    const std::wstring exe = directory + L"\\trayhost.exe";
    if (GetFileAttributesW(exe.c_str()) == INVALID_FILE_ATTRIBUTES)
        return false;

    std::wstring command = L"\"" + exe + L"\"";
    STARTUPINFOW startup{};
    startup.cb = sizeof(startup);
    PROCESS_INFORMATION process{};
    /* trayhost only owns a hidden message window, so it needs no console and
     * no visible window of its own. */
    const BOOL started = CreateProcessW(exe.c_str(), command.data(),
                                        nullptr, nullptr, FALSE,
                                        CREATE_NO_WINDOW, nullptr,
                                        directory.c_str(), &startup, &process);
    if (!started)
        return false;
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return true;
}

/* Start trayhost.exe once at window open, and keep retrying (at most every
 * three seconds) until the shared channel shows up.  Once it is connected we
 * leave the host alone: if it is shut down, the list reports it unavailable
 * instead of fighting the user's choice. */
void ensure_trayhost(App* app)
{
    if (app->everConnected || trayhost_window())
        return;
    const gint64 now = g_get_monotonic_time();
    if (app->lastStartAttempt &&
        now - app->lastStartAttempt < 3 * G_TIME_SPAN_SECOND)
        return;
    app->lastStartAttempt = now ? now : 1;
    launch_trayhost();
}

void clear_list(GtkWidget* list)
{
    GList* children = gtk_container_get_children(GTK_CONTAINER(list));
    for (GList* item = children; item; item = item->next)
        gtk_widget_destroy(GTK_WIDGET(item->data));
    g_list_free(children);
}

void free_pixbuf_pixels(guchar* pixels, gpointer)
{
    g_free(pixels);
}

GdkPixbuf* icon_pixbuf(const TrayIcon& icon)
{
    if (icon.rgba.size() != trayipc::kPixelBytes)
        return nullptr;
    bool hasVisiblePixel = false;
    for (std::size_t i = 3; i < icon.rgba.size(); i += 4)
        if (icon.rgba[i] != 0) { hasVisiblePixel = true; break; }
    if (!hasVisiblePixel)
        return nullptr;

    auto* pixels = static_cast<guchar*>(g_malloc(icon.rgba.size()));
    if (!pixels)
        return nullptr;
    std::memcpy(pixels, icon.rgba.data(), icon.rgba.size());

    GdkPixbuf* pixbuf = gdk_pixbuf_new_from_data(
        pixels, GDK_COLORSPACE_RGB, TRUE, 8,
        trayipc::kIconWidth, trayipc::kIconHeight,
        trayipc::kIconWidth * 4, free_pixbuf_pixels, nullptr);
    if (!pixbuf)
        g_free(pixels);
    return pixbuf;
}

void invoke_icon(const TrayIcon* icon, UINT eventMessage)
{
    if (!icon || !icon->token)
        return;
    HWND host = trayhost_window();
    if (!host)
        return;
    PostMessageW(host, trayipc::kInvokeMessage,
                 static_cast<WPARAM>(icon->token),
                 static_cast<LPARAM>(eventMessage));
}

gboolean on_row_press(GtkWidget* widget, GdkEventButton* event, gpointer)
{
    if (!event)
        return FALSE;
    const auto* icon = static_cast<const TrayIcon*>(
        g_object_get_data(G_OBJECT(widget), "tray-icon"));

    /* GTK emits GDK_2BUTTON_PRESS for the second press. Forward the native
     * double-click message as well as the surrounding down/up messages. */
    if (event->type == GDK_2BUTTON_PRESS && event->button == 1)
    {
        invoke_icon(icon, WM_LBUTTONDBLCLK);
        return TRUE;
    }
    if (event->type != GDK_BUTTON_PRESS)
        return FALSE;

    gtk_widget_grab_focus(widget);
    switch (event->button)
    {
    case 1: invoke_icon(icon, WM_LBUTTONDOWN); return TRUE;
    case 2: invoke_icon(icon, WM_MBUTTONDOWN); return TRUE;
    case 3: invoke_icon(icon, WM_RBUTTONDOWN); return TRUE;
    default: return FALSE;
    }
}

gboolean on_row_release(GtkWidget* widget, GdkEventButton* event, gpointer)
{
    if (!event || event->type != GDK_BUTTON_RELEASE)
        return FALSE;
    const auto* icon = static_cast<const TrayIcon*>(
        g_object_get_data(G_OBJECT(widget), "tray-icon"));
    switch (event->button)
    {
    case 1:
        /* trayhost translates NIN_SELECT to WM_LBUTTONUP for legacy clients. */
        invoke_icon(icon, NIN_SELECT);
        return TRUE;
    case 2:
        invoke_icon(icon, WM_MBUTTONUP);
        return TRUE;
    case 3:
        /* trayhost translates WM_CONTEXTMENU to WM_RBUTTONUP for legacy
         * clients; VERSION_4 clients receive WM_CONTEXTMENU. */
        invoke_icon(icon, WM_CONTEXTMENU);
        return TRUE;
    default:
        return FALSE;
    }
}

gboolean on_row_motion(GtkWidget* widget, GdkEventMotion*, gpointer)
{
    invoke_icon(static_cast<const TrayIcon*>(
        g_object_get_data(G_OBJECT(widget), "tray-icon")), WM_MOUSEMOVE);
    return FALSE;
}

gboolean on_row_key_press(GtkWidget* widget, GdkEventKey* event, gpointer data)
{
    if (!event)
        return FALSE;
    const auto* icon = static_cast<const TrayIcon*>(
        g_object_get_data(G_OBJECT(widget), "tray-icon"));
    if (event->keyval == GDK_KEY_Return || event->keyval == GDK_KEY_KP_Enter ||
        event->keyval == GDK_KEY_space)
    {
        invoke_icon(icon, NIN_KEYSELECT);
        return TRUE;
    }
    if (event->keyval == GDK_KEY_Menu ||
        (event->keyval == GDK_KEY_F10 && (event->state & GDK_SHIFT_MASK)))
    {
        invoke_icon(icon, WM_CONTEXTMENU);
        return TRUE;
    }
    if (event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_Left ||
        event->keyval == GDK_KEY_Down || event->keyval == GDK_KEY_Right)
    {
        App* app = static_cast<App*>(data);
        const GtkDirectionType direction =
            (event->keyval == GDK_KEY_Up || event->keyval == GDK_KEY_Left)
                ? GTK_DIR_TAB_BACKWARD : GTK_DIR_TAB_FORWARD;
        return gtk_widget_child_focus(app->list, direction);
    }
    return FALSE;
}

GtkWidget* make_row(const TrayIcon& icon)
{
    GtkWidget* row = gtk_event_box_new();
    GtkWidget* inner = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_event_box_set_visible_window(GTK_EVENT_BOX(row), TRUE);
    gtk_widget_set_can_focus(row, TRUE);
    gtk_style_context_add_class(gtk_widget_get_style_context(row), "tray-row");

    GdkPixbuf* pixbuf = icon_pixbuf(icon);
    if (!pixbuf && !icon.executable.empty())
        pixbuf = shell_icon_for_path(icon.executable.c_str(), 16);
    if (pixbuf)
    {
        GtkWidget* image = gtk_image_new_from_pixbuf(pixbuf);
        gtk_box_pack_start(GTK_BOX(inner), image, FALSE, FALSE, 0);
        g_object_unref(pixbuf);
    }

    GtkWidget* label = gtk_label_new(icon.name.c_str());
    gtk_label_set_xalign(GTK_LABEL(label), 0.0f);
    gtk_label_set_ellipsize(GTK_LABEL(label), PANGO_ELLIPSIZE_END);
    gtk_box_pack_start(GTK_BOX(inner), label, TRUE, TRUE, 0);
    gtk_container_add(GTK_CONTAINER(row), inner);
    std::string tooltip = icon.executable.empty() ? icon.name : icon.executable;
    if (!icon.infoTitle.empty() || !icon.info.empty())
    {
        tooltip += "\n";
        if (!icon.infoTitle.empty()) tooltip += icon.infoTitle;
        if (!icon.info.empty())
        {
            if (!icon.infoTitle.empty()) tooltip += "\n";
            tooltip += icon.info;
        }
    }
    gtk_widget_set_tooltip_text(row, tooltip.c_str());
    gtk_widget_set_has_tooltip(row, TRUE);
    return row;
}

void rebuild_list(App* app)
{
    clear_list(app->list);
    GtkWidget* focusRow = nullptr;

    if (app->icons.empty())
    {
        GtkWidget* empty = gtk_label_new(app->connected
            ? "No applications have registered notification icons"
            : "Waiting for trayhost.exe");
        gtk_label_set_line_wrap(GTK_LABEL(empty), TRUE);
        gtk_label_set_xalign(GTK_LABEL(empty), 0.5f);
        gtk_widget_set_sensitive(empty, FALSE);
        gtk_box_pack_start(GTK_BOX(app->list), empty, FALSE, FALSE, 12);
        gtk_widget_show(empty);
    }
    else
    {
        for (const TrayIcon& icon : app->icons)
        {
            GtkWidget* row = make_row(icon);
            g_object_set_data(G_OBJECT(row), "tray-icon",
                              const_cast<TrayIcon*>(&icon));
            if (icon.token == app->focusedToken)
                focusRow = row;
            g_signal_connect(row, "button-press-event",
                             G_CALLBACK(on_row_press), app);
            g_signal_connect(row, "button-release-event",
                             G_CALLBACK(on_row_release), app);
            g_signal_connect(row, "motion-notify-event",
                             G_CALLBACK(on_row_motion), app);
            g_signal_connect(row, "key-press-event",
                             G_CALLBACK(on_row_key_press), app);
            gtk_widget_add_events(row, GDK_BUTTON_PRESS_MASK |
                                       GDK_BUTTON_RELEASE_MASK |
                                       GDK_POINTER_MOTION_MASK |
                                       GDK_KEY_PRESS_MASK);
            gtk_box_pack_start(GTK_BOX(app->list), row, FALSE, FALSE, 0);
            gtk_widget_show_all(row);
        }
    }

    gtk_widget_show_all(app->list);
    if (focusRow)
        gtk_widget_grab_focus(focusRow);
}

void update_status(App* app)
{
    if (!app->connected)
    {
        gtk_label_set_text(GTK_LABEL(app->status), "Trayhost unavailable");
        return;
    }
    gchar* text = g_strdup_printf("%zu registered icon%s",
        app->icons.size(), app->icons.size() == 1 ? "" : "s");
    gtk_label_set_text(GTK_LABEL(app->status), text);
    g_free(text);
}

void refresh(App* app, bool force)
{
    std::vector<TrayIcon> fresh;
    std::uint64_t generation = app->generation;
    std::uint32_t focusedToken = 0;
    const bool available = read_snapshot(app, fresh, generation, focusedToken);

    if (!available)
    {
        const bool changed = app->connected || !app->icons.empty();
        close_ipc(app);
        app->icons.clear();
        if (changed || force)
            rebuild_list(app);
        update_status(app);
        return;
    }

    app->everConnected = true;

    if (!force && generation == app->generation)
        return;

    app->generation = generation;
    app->focusedToken = focusedToken;
    app->icons = std::move(fresh);
    rebuild_list(app);
    update_status(app);
}

gboolean on_tick(gpointer data)
{
    App* app = static_cast<App*>(data);
    ensure_trayhost(app);
    refresh(app, false);
    return G_SOURCE_CONTINUE;
}

void on_refresh_clicked(GtkButton*, gpointer data)
{
    App* app = static_cast<App*>(data);
    ensure_trayhost(app);
    refresh(app, true);
}

void on_destroy(GtkWidget*, gpointer data)
{
    App* app = static_cast<App*>(data);
    close_ipc(app);
    app->icons.clear();
}

gboolean on_delete(GtkWidget*, GdkEvent*, gpointer)
{
    gtk_main_quit();
    return TRUE;
}

} // namespace

int main(int argc, char* argv[])
{
    gtk_init(&argc, &argv);
    gtk_load_default_css();

    App app;
    app.window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(app.window), "Notification Area");
    gtk_window_set_default_size(GTK_WINDOW(app.window), 220, 240);
    gtk_container_set_border_width(GTK_CONTAINER(app.window), 4);

    GtkWidget* outer = gtk_box_new(GTK_ORIENTATION_VERTICAL, 4);
    gtk_container_add(GTK_CONTAINER(app.window), outer);

    GtkWidget* heading = gtk_label_new("Registered notification icons");
    gtk_widget_set_sensitive(heading, FALSE);
    gtk_label_set_xalign(GTK_LABEL(heading), 0.0f);
    gtk_box_pack_start(GTK_BOX(outer), heading, FALSE, FALSE, 0);

    GtkWidget* scroller = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroller),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    gtk_widget_set_size_request(scroller, -1, 150);
    gtk_box_pack_start(GTK_BOX(outer), scroller, TRUE, TRUE, 0);

    app.list = gtk_box_new(GTK_ORIENTATION_VERTICAL, 1);
    gtk_container_add(GTK_CONTAINER(scroller), app.list);

    GtkWidget* footer = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_box_pack_start(GTK_BOX(outer), footer, FALSE, FALSE, 0);
    app.status = gtk_label_new("Connecting to trayhost...");
    gtk_label_set_xalign(GTK_LABEL(app.status), 0.0f);
    gtk_box_pack_start(GTK_BOX(footer), app.status, TRUE, TRUE, 0);

    GtkWidget* refreshButton = gtk_button_new_with_label("Refresh");
    gtk_box_pack_end(GTK_BOX(footer), refreshButton, FALSE, FALSE, 0);

    g_signal_connect(refreshButton, "clicked",
                     G_CALLBACK(on_refresh_clicked), &app);
    g_signal_connect(app.window, "destroy", G_CALLBACK(on_destroy), &app);
    g_signal_connect(app.window, "delete-event", G_CALLBACK(on_delete), NULL);

    /* Load trayhost.exe first, then show whatever it already has.  The 200 ms
     * tick picks up the icons as soon as the host publishes its snapshot, and
     * is what makes the automatic refresh after startup happen. */
    ensure_trayhost(&app);
    refresh(&app, true);
    /* Keep callback/keyboard-focus updates responsive without rebuilding
     * widgets unless the shared generation actually changes. */
    g_timeout_add(200, on_tick, &app);
    gtk_widget_show_all(app.window);
    gtk_main();
    return 0;
}
