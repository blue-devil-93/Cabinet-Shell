/* ------------------------------------------------------------------ *
 * paintbrush-icons — the separate toolbox icon library.
 *
 * Paint Rush loads this library at run time, so the program still runs
 * (with text labels instead of pictures) if the library is missing.
 * It holds the same 48 x 48 PNG files that live in icons/.
 * ------------------------------------------------------------------ */

#ifndef PAINTBRUSH_ICONPACK_H
#define PAINTBRUSH_ICONPACK_H

#ifdef _WIN32
#define PB_API __declspec(dllexport)
#else
#define PB_API __attribute__((visibility("default")))
#endif

#ifdef __cplusplus
extern "C" {
#endif

/* Number of icons in the pack (18, in Paintbrush tool box order). */
PB_API int paintbrush_icon_count(void);

/* File name of icon i without ".png", or NULL. */
PB_API const char *paintbrush_icon_name(int i);

/* PNG bytes of icon i; *length receives the length, or NULL. */
PB_API const unsigned char *paintbrush_icon_png(int i, unsigned long *length);

/* Version of the pack, e.g. "1.8". */
PB_API const char *paintbrush_icon_pack_version(void);

#ifdef __cplusplus
}
#endif

#endif
