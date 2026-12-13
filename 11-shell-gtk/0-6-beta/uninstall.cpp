// uninstall.cpp - Full GTK3 C++ Windows Uninstaller with Icon Support (MSYS2 MinGW)

#include "icons.h"
#include "uninstall_list.h"
#include "winutil.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <windows.h>
#include <string>
#include <gdk-pixbuf/gdk-pixbuf.h>

static PtkUninstallEntry *uninstall_list = NULL;
static guint uninstall_count = 0;

GtkWidget *treeview;
GtkListStore *store;

static GdkPixbuf* load_icon_from_path(const wchar_t *icon_path) {
    if (!icon_path || !*icon_path) return nullptr;

    std::wstring path = icon_path;
    int icon_index = 0;

    // Parse comma index: "app.exe,0"
    size_t comma = path.find(L',');
    if (comma != std::wstring::npos) {
        icon_index = std::stoi(path.substr(comma + 1));
        path = path.substr(0, comma);
    }

    gchar *utf8_path = win_wide_to_utf8(path.c_str());
    GdkPixbuf *pixbuf = utf8_path
        ? shell_icon_from_file(utf8_path, icon_index, 0)
        : nullptr;
    g_free(utf8_path);
    return pixbuf;
}

void on_uninstall_clicked(GtkButton *, gpointer) {
    GtkTreeSelection *selection = gtk_tree_view_get_selection(GTK_TREE_VIEW(treeview));
    GtkTreeModel *model;
    GtkTreeIter iter;

    if (gtk_tree_selection_get_selected(selection, &model, &iter)) {
        gint index;
        gtk_tree_model_get(model, &iter, 2, &index, -1);

        const auto& entry = uninstall_list[index];
        STARTUPINFOW si = { sizeof(si) };
        PROCESS_INFORMATION pi;

        std::wstring command = entry.command;
        if (CreateProcessW(NULL, (LPWSTR)command.c_str(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
            CloseHandle(pi.hProcess);
            CloseHandle(pi.hThread);
        } else {
            MessageBoxW(NULL, L"Uninstall failed", L"Error", MB_OK | MB_ICONERROR);
        }
    }
}

void populate_tree(GtkWidget *treeview) {
    store = gtk_list_store_new(3, GDK_TYPE_PIXBUF, G_TYPE_STRING, G_TYPE_INT);
    gtk_tree_view_set_model(GTK_TREE_VIEW(treeview), GTK_TREE_MODEL(store));

    GtkCellRenderer *pix_renderer = gtk_cell_renderer_pixbuf_new();
    GtkCellRenderer *text_renderer = gtk_cell_renderer_text_new();

    GtkTreeViewColumn *col = gtk_tree_view_column_new();
    gtk_tree_view_column_set_title(col, "Installed Programs");
    gtk_tree_view_column_pack_start(col, pix_renderer, FALSE);
    gtk_tree_view_column_pack_start(col, text_renderer, TRUE);
    gtk_tree_view_column_add_attribute(col, pix_renderer, "pixbuf", 0);
    gtk_tree_view_column_add_attribute(col, text_renderer, "text", 1);
    gtk_tree_view_append_column(GTK_TREE_VIEW(treeview), col);

    for (guint i = 0; i < uninstall_count; ++i) {
        GtkTreeIter iter;
        gtk_list_store_append(store, &iter);

        GdkPixbuf *pixbuf = load_icon_from_path(uninstall_list[i].icon_path);
        gchar *utf8_name = g_utf16_to_utf8(reinterpret_cast<const gunichar2*>(uninstall_list[i].name), -1, NULL, NULL, NULL);

        gtk_list_store_set(store, &iter, 0, pixbuf, 1, utf8_name ? utf8_name : "(invalid)", 2, (int)i, -1);

        if (pixbuf) g_object_unref(pixbuf);
        g_free(utf8_name);
    }
}

int main(int argc, char *argv[]) {
    gtk_init(&argc, &argv);
    gtk_load_default_css();

    uninstall_list = ptk_uninstall_entries_read(&uninstall_count);

    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "Windows Uninstaller");
    gtk_window_set_default_size(GTK_WINDOW(window), 600, 400);
    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 5);
    gtk_container_add(GTK_CONTAINER(window), vbox);

    treeview = gtk_tree_view_new();
    populate_tree(treeview);

    GtkWidget *scroll = gtk_scrolled_window_new(NULL, NULL);
    gtk_container_add(GTK_CONTAINER(scroll), treeview);
    gtk_box_pack_start(GTK_BOX(vbox), scroll, TRUE, TRUE, 0);

    GtkWidget *button = gtk_button_new_with_label("Uninstall Selected");
    g_signal_connect(button, "clicked", G_CALLBACK(on_uninstall_clicked), NULL);
    gtk_box_pack_start(GTK_BOX(vbox), button, FALSE, FALSE, 0);

    gtk_widget_show_all(window);
    gtk_main();

    ptk_uninstall_entries_free(uninstall_list, uninstall_count);
    return 0;
}
