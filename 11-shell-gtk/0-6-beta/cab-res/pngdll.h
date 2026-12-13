
#ifndef PNGDLL_H
#define PNGDLL_H

#include <gdk-pixbuf/gdk-pixbuf.h>

#ifdef __cplusplus
extern "C" {
#endif

__declspec(dllexport)
GdkPixbuf* pngdll_load_pixbuf(const char *name, int width, int height);

#ifdef __cplusplus
}
#endif

// Auto-generated defines (from resources.rc). Included by example_app.
#include "resources.h"

#endif /* PNGDLL_H */

