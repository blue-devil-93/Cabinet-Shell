#include "splash.h"

#include <gtk/gtk.h>

int main(int argc, char *argv[]) {
    static const SplashComponent components[] = {
        {"desk_viewer.exe", "Desktop Viewer"},
        {"shellbar.exe", "Shell Bar"},
        {"register_taskbar.exe", "Taskbar Registration"},
    };

    gtk_init(&argc, &argv);

    return splash_run("System Loader", components,
                      (int) G_N_ELEMENTS(components), 300);
}
