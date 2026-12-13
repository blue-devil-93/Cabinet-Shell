// cabapp.c - GTK3 sample toolbar app using cab-res.dll

#include <gtk/gtk.h>
#include "pngdll.h"   // from your DLL helper (includes resources.h)

// Helper: wrap dll loader
static GtkToolItem* make_tool_button(const char *res_name, const char *label, GCallback cb, gpointer user_data) {
    GdkPixbuf *pix = pngdll_load_pixbuf(res_name, 48, 48);
    GtkWidget *image = NULL;
    if (pix) {
        image = gtk_image_new_from_pixbuf(pix);
        g_object_unref(pix);
    } else {
        image = gtk_image_new_from_icon_name("image-missing", GTK_ICON_SIZE_SMALL_TOOLBAR);
    }

    GtkToolItem *btn = gtk_tool_button_new(image, label);
    if (cb) {
        g_signal_connect(btn, "clicked", cb, user_data);
    }
    return btn;
}


int main(int argc, char **argv) {
    gtk_init(&argc, &argv);

    GtkWidget *win = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(win), "Cabinet Toolbar Demo");
    gtk_window_set_default_size(GTK_WINDOW(win), 500, 300);
    g_signal_connect(win, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    // VBox layout
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(win), vbox);

    // Toolbar
    GtkWidget *toolbar = gtk_toolbar_new();
    gtk_toolbar_set_style(GTK_TOOLBAR(toolbar), GTK_TOOLBAR_BOTH);
    gtk_box_pack_start(GTK_BOX(vbox), toolbar, FALSE, FALSE, 0);

    // Add buttons (using defines from resources.h inside cab-res.dll)
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar),
        make_tool_button(RES_NEWFOLDER,   "New",  G_CALLBACK(on_new_clicked), NULL), -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar),
        make_tool_button(RES_FOLDER,  "Open", G_CALLBACK(on_open_clicked), NULL), -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar),
        make_tool_button(RES_COPY,  "Save", G_CALLBACK(on_save_clicked), NULL), -1);

    // Add filler content
    GtkWidget *label = gtk_label_new("Main application area");
    gtk_box_pack_start(GTK_BOX(vbox), label, TRUE, TRUE, 0);

    gtk_widget_show_all(win);
    gtk_main();
    return 0;
}