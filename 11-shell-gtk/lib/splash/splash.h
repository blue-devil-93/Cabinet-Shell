/*
 * splash - the "System Component Loader" window.
 *
 * splash.cpp and splash-fixed.cpp were two copies of the same 150 lines of
 * window, progress bar and CreateProcess code; the only real differences were
 * the component list and the delay before the first step.  The screen lives
 * here now and each program passes its own list.
 */
#ifndef SPLASH_H
#define SPLASH_H

#include <gtk/gtk.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    const char *executable; /* file name next to the splash program */
    const char *label;      /* shown in "Loading ..." */
} SplashComponent;

/* Build the splash window, launch each component in order, run the GTK main
 * loop and return once it has quit.  delay_ms is the pause before the first
 * component (0 starts it from the idle handler).  gtk_init() must already
 * have run.  Returns 0 when the screen ran, 1 when there was nothing to do. */
int splash_run (const char *title, const SplashComponent *components,
                int component_count, guint delay_ms);

#ifdef __cplusplus
}
#endif

#endif /* SPLASH_H */
