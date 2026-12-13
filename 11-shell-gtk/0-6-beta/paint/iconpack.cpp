/* ------------------------------------------------------------------ *
 * paintbrush-icons — the separate toolbox icon library.
 *
 * The PNG files from icons/ are embedded by tools/png2c.cpp into
 * build/icon_data.inc, so the library is self-contained: one file to
 * sit next to PaintRush.exe / paint-rush.
 * ------------------------------------------------------------------ */

#include "iconpack.h"

struct IconBlob {
    const char *name;
    const unsigned char *data;
    unsigned long size;
};

#include "icon_data.inc"

extern "C" {

PB_API int paintbrush_icon_count(void)
{
    return ICON_COUNT;
}

PB_API const char *paintbrush_icon_name(int i)
{
    if (i < 0 || i >= ICON_COUNT)
        return 0;
    return ICON_TABLE[i].name;
}

PB_API const unsigned char *paintbrush_icon_png(int i, unsigned long *length)
{
    if (length)
        *length = 0;
    if (i < 0 || i >= ICON_COUNT)
        return 0;
    if (length)
        *length = ICON_TABLE[i].size;
    return ICON_TABLE[i].data;
}

PB_API const char *paintbrush_icon_pack_version(void)
{
    return "1.8";
}

} /* extern "C" */
