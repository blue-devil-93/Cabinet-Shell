#include "splash.h"

#include <gtk/gtk.h>
#include <stdio.h>

int main(int argc, char *argv[]) {
    static const SplashComponent components[] = {
        {"desk_viewer.exe", "Desktop Viewer"},
        {"shellbar.exe", "Shell Bar"},
        {"autostart_loader.exe", "Autostart Loader"},
        {"register_taskbar.exe", "Taskbar Registration"},
    };

    freopen("NUL", "w", stderr); // Redirect stderr to suppress warnings output
    gtk_init(&argc, &argv);

    return splash_run("System Loader", components,
                      (int) G_N_ELEMENTS(components), 0);
}
