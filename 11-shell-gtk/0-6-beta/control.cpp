#include "winutil.h"
#include "icons.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <string>
#include <vector>
#include <gdk-pixbuf/gdk-pixbuf.h>

const int ICON_SIZE = 32;

struct ControlPanelItem {
    const char* label;
    const char* command;
    int iconIndex;
};

ControlPanelItem control_items[] = {
    {"Date/Time Properties", "control timedate.cpl", 167}, // Date/Time Properties
    {"Display Properties", "monitor-settings.exe", 15}, // Display Properties
    {"Internet Properties", "control inetcpl.cpl", 220}, // Internet Properties
    {"Game Controlers", "control joy.cpl", 200}, // Joystick Properties
    {"Keyboard Properties", "control main.cpl keyboard", 173}, // Keyboard Properties
    {"Mouse Properties", "control main.cpl", 100}, // Mouse Properties
    {"Printers", "control printers", 16}, // Printers
    {"Regional Settings", "control intl.cpl", 167}, // Regional Settings
    {"Scanners and Cameras", "control sticpl.cpl", 143}, // Scanners and Cameras
    {"Sound Properties", "control mmsys.cpl sounds", 119}, // Sound Properties
    {"System Properties", "control sysdm.cpl", 272}, // System Properties
    {"Character Map", "charmap.exe", 0}, // Zeichentabelle
    {"Volume Control", "soundcontrol.exe", 0}, // Lautstaerkeregler
    {"Archive Manager", "archiver.exe", 0}, // ZIP/RAR/7z/tar.gz
    {"Minesweeper", "mines.exe", 0}, // GNOME Mines
    {"Lint", "lint.exe", 0}, // Duplikate und Muell
};

GdkPixbuf* hicon_to_pixbuf(HICON hIcon) {
    GdkPixbuf* pixbuf = shell_hicon_to_pixbuf(hIcon, 0, 0);
    if (hIcon) DestroyIcon(hIcon);
    return pixbuf;
}

GdkPixbuf* load_shell_icon_by_index(int index) { return shell_icon_by_index(index, ICON_SIZE); }


void on_item_activated(GtkIconView* icon_view, GtkTreePath* path, gpointer) {
    GtkTreeModel* model = gtk_icon_view_get_model(icon_view);
    GtkTreeIter iter;
    gtk_tree_model_get_iter(model, &iter, path);

    gchar* command;
    gtk_tree_model_get(model, &iter, 2, &command, -1);

    if (command) {
        // Programs of the shell (monitor-settings.exe) sit next to this
        // launcher and are started directly; control.exe items go through
        // cmd, as the command line already contains their arguments.
        if (g_str_has_suffix(command, ".exe"))
            win_launch_next_to_exe(command);
        else
            ShellExecuteA(NULL, "open", "cmd.exe", (std::string("/c ") + command).c_str(), NULL, SW_HIDE);

        g_free(command);
    }
}

int main(int argc, char* argv[]) {
    gtk_init(&argc, &argv);
    gtk_load_default_css();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    GtkWidget* window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "Control Panel Launcher");
    gtk_window_set_default_size(GTK_WINDOW(window), 600, 400);
    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkListStore* store = gtk_list_store_new(3, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_STRING);
    GtkWidget* icon_view = gtk_icon_view_new_with_model(GTK_TREE_MODEL(store));
    gtk_icon_view_set_text_column(GTK_ICON_VIEW(icon_view), 1);
    gtk_icon_view_set_pixbuf_column(GTK_ICON_VIEW(icon_view), 0);
    gtk_icon_view_set_item_width(GTK_ICON_VIEW(icon_view), 100);

    GtkTreeIter iter;
    for (const auto& item : control_items) {
        /* Programs of the shell carry their own icon in the .exe; the
         * control.exe entries keep the shell32 index. */
        GdkPixbuf* icon = nullptr;
        if (g_str_has_suffix(item.command, ".exe")) {
            gchar* dir = win_executable_dir();
            gchar* exe_path = g_build_filename(dir, item.command, NULL);
            icon = shell_icon_from_file(exe_path, 0, ICON_SIZE);
            g_free(exe_path);
            g_free(dir);
        }
        if (!icon)
            icon = load_shell_icon_by_index(item.iconIndex);
        gtk_list_store_append(store, &iter);
        gtk_list_store_set(store, &iter,
                           0, icon,
                           1, item.label,
                           2, item.command,
                           -1);
        if (icon) g_object_unref(icon);
    }

    g_signal_connect(icon_view, "item-activated", G_CALLBACK(on_item_activated), NULL);

    GtkWidget* scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), icon_view);
    gtk_container_add(GTK_CONTAINER(window), scroll);

    gtk_widget_show_all(window);
    gtk_main();
    CoUninitialize();
    return 0;
}
