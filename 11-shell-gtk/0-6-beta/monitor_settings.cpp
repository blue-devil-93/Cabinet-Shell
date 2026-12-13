// main.cpp - GTK3 + Windows API Hybrid Monitor Manager

#include <gtk/gtk.h>
#include <gdk/gdk.h>
#include <string>
#include <vector>
#include <sstream>
#include <map>
#include <algorithm>
#include <iostream>

#include "gtkui.h"


#ifdef _WIN32
#include <windows.h>
#endif

struct MonitorInfo {
    int x, y, width, height;
    std::string name;
    double scale = 1.0;
};

#ifdef _WIN32
struct VideoMode {
    int width;
    int height;
    int bpp;
    int frequency;

    std::string toString() const {
        std::ostringstream oss;
        oss << width << "x" << height << " @ " << frequency << "Hz (" << bpp << "bpp)";
        return oss.str();
    }

    bool operator<(const VideoMode& other) const {
        return std::tie(width, height, bpp, frequency) < std::tie(other.width, other.height, other.bpp, other.frequency);
    }


    bool operator==(const VideoMode& other) const {
        return width == other.width &&
               height == other.height &&
               bpp == other.bpp &&
               frequency == other.frequency;
    }

};

void setDPIAwareness() {
    SetProcessDPIAware();
}

std::vector<VideoMode> getAvailableModes(const std::string& deviceName) {
    std::vector<VideoMode> modes;
    DEVMODEW dm;
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);
    std::wstring wDevice(deviceName.begin(), deviceName.end());

    for (int i = 0; EnumDisplaySettingsExW(wDevice.c_str(), i, &dm, EDS_RAWMODE); ++i) {
        VideoMode mode;
        mode.width = dm.dmPelsWidth;
        mode.height = dm.dmPelsHeight;
        mode.bpp = dm.dmBitsPerPel;
        mode.frequency = dm.dmDisplayFrequency;

        if (std::find(modes.begin(), modes.end(), mode) == modes.end()) {
            modes.push_back(mode);
        }
    }

    std::sort(modes.begin(), modes.end());
    return modes;
}

bool setResolution(const std::string& deviceName, const VideoMode& mode) {
    DEVMODEW dm;
    ZeroMemory(&dm, sizeof(dm));
    dm.dmSize = sizeof(dm);

    dm.dmPelsWidth = mode.width;
    dm.dmPelsHeight = mode.height;
    dm.dmBitsPerPel = mode.bpp;
    dm.dmDisplayFrequency = mode.frequency;
    dm.dmFields = DM_PELSWIDTH | DM_PELSHEIGHT | DM_BITSPERPEL | DM_DISPLAYFREQUENCY;

    std::wstring wDevice(deviceName.begin(), deviceName.end());
    LONG result = ChangeDisplaySettingsExW(wDevice.c_str(), &dm, NULL, CDS_UPDATEREGISTRY | CDS_GLOBAL, NULL);
    return result == DISP_CHANGE_SUCCESSFUL;
}
#else
void setDPIAwareness() {}
#endif

std::vector<MonitorInfo> getMonitors(std::vector<std::string>& deviceNames) {
    std::vector<MonitorInfo> monitors;
    deviceNames.clear();

    GdkDisplay *display = gdk_display_get_default();
    int count = gdk_display_get_n_monitors(display);

    for (int i = 0; i < count; ++i) {
        GdkMonitor *monitor = gdk_display_get_monitor(display, i);
        GdkRectangle geo;
        gdk_monitor_get_geometry(monitor, &geo);
        double scale = gdk_monitor_get_scale_factor(monitor);

        MonitorInfo info;
        info.x = geo.x;
        info.y = geo.y;
        info.width = geo.width;
        info.height = geo.height;
        info.scale = scale;

#ifdef _WIN32
        MONITORINFOEXW mi;
        mi.cbSize = sizeof(mi);

        POINT pt = { geo.x + 1, geo.y + 1 };
        HMONITOR hMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);

        if (GetMonitorInfoW(hMon, &mi)) {
            wchar_t *wname = mi.szDevice;
            char name[64];
            WideCharToMultiByte(CP_UTF8, 0, wname, -1, name, sizeof(name), nullptr, nullptr);
            info.name = name;
            deviceNames.push_back(name);
        } else {
            info.name = "Unknown";
            deviceNames.push_back("");
        }
#else
        info.name = "Monitor " + std::to_string(i + 1);
        deviceNames.push_back(info.name);
#endif
        monitors.push_back(info);
    }
    return monitors;
}

GtkWidget *combo_monitor;
GtkWidget *combo_resolution;
GtkTextBuffer *textbuffer;
std::map<std::string, std::vector<VideoMode>> modeMap;
std::vector<std::string> deviceNames;

void updateMonitorInfo() {
    std::vector<MonitorInfo> monitors = getMonitors(deviceNames);
    std::ostringstream oss;

    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(combo_monitor));

    for (size_t i = 0; i < monitors.size(); ++i) {
        const auto &m = monitors[i];
        oss << "Monitor " << i + 1 << ": " << m.name << "\n"
            << "  Resolution: " << m.width << "x" << m.height << "\n"
            << "  Position: (" << m.x << ", " << m.y << ")\n"
            << "  Scale: " << m.scale << "\n\n";

        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo_monitor), m.name.c_str());

#ifdef _WIN32
        auto modes = getAvailableModes(deviceNames[i]);
        modeMap[m.name] = modes;

        // Log available modes
        std::cout << "Available modes for " << m.name << ":\n";
        for (const auto &mode : modes) {
            std::cout << mode.toString() << "\n";
        }
#endif
    }

    gtk_text_buffer_set_text(textbuffer, oss.str().c_str(), -1);
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo_monitor), 0);
}

void onMonitorChanged(GtkComboBox *widget, gpointer user_data) {
    // get_active_text() hands out a new string each call; the old code dropped
    // it on every selection change.
    gchar *selected = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo_monitor));
    gtk_combo_box_text_remove_all(GTK_COMBO_BOX_TEXT(combo_resolution));

    if (!selected) return;

#ifdef _WIN32
    for (const auto &mode : modeMap[selected]) {
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo_resolution), mode.toString().c_str());
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(combo_resolution), 0);
#endif

    g_free(selected);
}

void onApplyClicked(GtkButton *button, gpointer user_data) {
#ifdef _WIN32
    gchar *monitor = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo_monitor));
    gchar *modeStr = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo_resolution));
    if (!monitor || !modeStr) {
        g_free(monitor);
        g_free(modeStr);
        return;
    }

    for (const auto &mode : modeMap[monitor]) {
        if (mode.toString() == modeStr) {
            if (setResolution(monitor, mode)) {
                gtk_text_buffer_set_text(textbuffer, "Resolution changed successfully.\n", -1);
            } else {
                gtk_text_buffer_set_text(textbuffer, "Failed to change resolution.\n", -1);
            }
            // updateMonitorInfo() refills modeMap, so leave the loop bound to
            // the old vector before it does.
            updateMonitorInfo();
            break;
        }
    }

    g_free(modeStr);
    g_free(monitor);
#endif
}

void activate(GtkApplication *app, gpointer user_data) {
    gtk_load_default_css();

    GtkWidget *window = gtk_application_window_new(app);
    gtk_window_set_title(GTK_WINDOW(window), "Monitor Manager");
    gtk_window_set_default_size(GTK_WINDOW(window), 600, 500);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_container_add(GTK_CONTAINER(window), vbox);

    combo_monitor = gtk_combo_box_text_new();
    gtk_box_pack_start(GTK_BOX(vbox), combo_monitor, FALSE, FALSE, 0);
    g_signal_connect(combo_monitor, "changed", G_CALLBACK(onMonitorChanged), NULL);

    combo_resolution = gtk_combo_box_text_new();
    gtk_box_pack_start(GTK_BOX(vbox), combo_resolution, FALSE, FALSE, 0);

    GtkWidget *apply_btn = gtk_button_new_with_label("Apply Resolution");
    gtk_box_pack_start(GTK_BOX(vbox), apply_btn, FALSE, FALSE, 0);
    g_signal_connect(apply_btn, "clicked", G_CALLBACK(onApplyClicked), NULL);

    GtkWidget *scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_widget_set_vexpand(scrolled, TRUE);
    gtk_box_pack_start(GTK_BOX(vbox), scrolled, TRUE, TRUE, 0);

    GtkWidget *textview = gtk_text_view_new();
    gtk_text_view_set_editable(GTK_TEXT_VIEW(textview), FALSE);
    gtk_text_view_set_cursor_visible(GTK_TEXT_VIEW(textview), FALSE);
    gtk_container_add(GTK_CONTAINER(scrolled), textview);

    textbuffer = gtk_text_view_get_buffer(GTK_TEXT_VIEW(textview));

    updateMonitorInfo();

    gtk_widget_show_all(window);
}

int main(int argc, char **argv) {
    setDPIAwareness();
#if GLIB_CHECK_VERSION(2, 74, 0)
    GtkApplication *app = gtk_application_new("com.example.MonitorManager", G_APPLICATION_DEFAULT_FLAGS);
#else
    GtkApplication *app = gtk_application_new("com.example.MonitorManager", G_APPLICATION_FLAGS_NONE);
#endif
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}