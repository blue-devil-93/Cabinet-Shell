#include "icons.h"
#include "winutil.h"

#include <shlobj.h>
#include <shellapi.h>
#include <shlwapi.h>

#include <map>
#include <string>

namespace
{

/* Bitmap -> pixbuf: the DIB is 32bpp BGRA top-down, GdkPixbuf wants RGBA. */
GdkPixbuf *pixbuf_from_bgra (const guchar *bgra, int width, int height, int rowstride)
{
    GdkPixbuf *pixbuf = gdk_pixbuf_new (GDK_COLORSPACE_RGB, TRUE, 8, width, height);
    if (!pixbuf)
        return NULL;

    guchar *pixels = gdk_pixbuf_get_pixels (pixbuf);
    int     stride = gdk_pixbuf_get_rowstride (pixbuf);

    for (int y = 0; y < height; y++)
    {
        const guchar *src = bgra + (size_t) y * (size_t) rowstride;
        guchar       *dst = pixels + (size_t) y * (size_t) stride;

        for (int x = 0; x < width; x++)
        {
            dst[x * 4 + 0] = src[x * 4 + 2]; /* R <- B */
            dst[x * 4 + 1] = src[x * 4 + 1]; /* G <- G */
            dst[x * 4 + 2] = src[x * 4 + 0]; /* B <- R */
            dst[x * 4 + 3] = src[x * 4 + 3]; /* A <- A */
        }
    }

    return pixbuf;
}

GdkPixbuf *blank_pixbuf (int size)
{
    if (size <= 0)
        size = 48;

    GdkPixbuf *pixbuf = gdk_pixbuf_new (GDK_COLORSPACE_RGB, TRUE, 8, size, size);
    if (pixbuf)
        gdk_pixbuf_fill (pixbuf, 0x00000000);
    return pixbuf;
}

/* SHGetFileInfoW -> pixbuf, used when the COM image factory has nothing. */
GdkPixbuf *pixbuf_from_shell_file_info (const wchar_t *wide_path, int size)
{
    SHFILEINFOW shfi = {0};

    if (!SHGetFileInfoW (wide_path, 0, &shfi, sizeof (shfi),
                         SHGFI_ICON | SHGFI_LARGEICON) || !shfi.hIcon)
        return NULL;

    ICONINFO iconInfo;
    GdkPixbuf *pixbuf = NULL;

    if (GetIconInfo (shfi.hIcon, &iconInfo))
    {
        BITMAP bm;
        if (iconInfo.hbmColor && GetObject (iconInfo.hbmColor, sizeof (bm), &bm))
        {
            HDC hdc = GetDC (NULL);
            HDC hdcMem = hdc ? CreateCompatibleDC (hdc) : NULL;
            HBITMAP hBitmap = hdcMem ? CreateCompatibleBitmap (hdc, size, size) : NULL;

            if (hBitmap)
            {
                HGDIOBJ old = SelectObject (hdcMem, hBitmap);
                DrawIconEx (hdcMem, 0, 0, shfi.hIcon, size, size, 0, NULL, DI_NORMAL);

                BITMAPINFO bmi = {0};
                bmi.bmiHeader.biSize = sizeof (BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth = size;
                bmi.bmiHeader.biHeight = -size;
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;

                guchar *temp = (guchar *) g_malloc0 ((gsize) size * size * 4);
                if (temp && GetDIBits (hdcMem, hBitmap, 0, size, temp, &bmi, DIB_RGB_COLORS))
                    pixbuf = pixbuf_from_bgra (temp, size, size, size * 4);
                g_free (temp);

                SelectObject (hdcMem, old);
                DeleteObject (hBitmap);
            }

            if (hdcMem)
                DeleteDC (hdcMem);
            if (hdc)
                ReleaseDC (NULL, hdc);
        }

        DeleteObject (iconInfo.hbmColor);
        DeleteObject (iconInfo.hbmMask);
    }

    DestroyIcon (shfi.hIcon);
    return pixbuf;
}

} // namespace

GdkPixbuf *shell_icon_for_path (const char *utf8_path, int size)
{
    if (size <= 0)
        size = 48;

    wchar_t *wide = win_utf8_to_wide (utf8_path);
    if (!wide)
        return blank_pixbuf (size);

    GdkPixbuf *pixbuf = NULL;
    IShellItemImageFactory *factory = NULL;

    HRESULT hr = SHCreateItemFromParsingName (wide, NULL, IID_PPV_ARGS (&factory));

    if (SUCCEEDED (hr) && factory)
    {
        HBITMAP hBitmap = NULL;
        SIZE requested = { size, size };

        if (SUCCEEDED (factory->GetImage (requested, SIIGBF_ICONONLY, &hBitmap)) && hBitmap)
        {
            BITMAP bm = {};
            if (GetObject (hBitmap, sizeof (bm), &bm) && bm.bmWidth > 0 && bm.bmHeight > 0)
            {
                HDC hdc = GetDC (NULL);
                if (hdc)
                {
                    BITMAPINFO bmi = {0};
                    bmi.bmiHeader.biSize = sizeof (BITMAPINFOHEADER);
                    bmi.bmiHeader.biWidth = bm.bmWidth;
                    bmi.bmiHeader.biHeight = -bm.bmHeight;
                    bmi.bmiHeader.biPlanes = 1;
                    bmi.bmiHeader.biBitCount = 32;
                    bmi.bmiHeader.biCompression = BI_RGB;

                    guchar *temp = (guchar *) g_malloc0 ((gsize) 4 * bm.bmWidth * bm.bmHeight);
                    if (temp &&
                        GetDIBits (hdc, hBitmap, 0, bm.bmHeight, temp, &bmi, DIB_RGB_COLORS))
                        pixbuf = pixbuf_from_bgra (temp, bm.bmWidth, bm.bmHeight,
                                                   bm.bmWidth * 4);
                    g_free (temp);
                    ReleaseDC (NULL, hdc);
                }
            }
            DeleteObject (hBitmap);
        }

        factory->Release ();
    }

    if (!pixbuf)
        pixbuf = pixbuf_from_shell_file_info (wide, size);

    g_free (wide);

    return pixbuf ? pixbuf : blank_pixbuf (size);
}

GdkPixbuf *shell_icon_cached (const char *utf8_path, gboolean is_dir, int size)
{
    static std::map<std::string, GdkPixbuf *> cache;
    static std::map<std::string, GdkPixbuf *> dir_cache;

    static const char *const per_file[] = {
        ".exe", ".dll", ".ico", ".lnk", ".url", ".msi", ".scr", ".cpl", ".ocx"
    };

    /* Folder rows used to extract the icon through COM again on every reload
     * (each filter pause, every refresh). Keyed by full path so Desktop and
     * other special folders keep their own artwork, and bounded so browsing a
     * large tree cannot pin an unbounded number of bitmaps. */
    if (is_dir)
    {
        std::string dir_key = std::string (utf8_path) + "@" + std::to_string (size);
        auto dir_it = dir_cache.find (dir_key);
        if (dir_it != dir_cache.end ())
            return (GdkPixbuf *) g_object_ref (dir_it->second);

        GdkPixbuf *dir_pixbuf = shell_icon_for_path (utf8_path, size);
        if (!dir_pixbuf)
            return NULL;

        if (dir_cache.size () >= 512)
        {
            for (auto &entry : dir_cache)
                g_object_unref (entry.second);
            dir_cache.clear ();
        }

        dir_cache[dir_key] = (GdkPixbuf *) g_object_ref (dir_pixbuf);
        return dir_pixbuf;
    }

    std::string key = "<none>";
    const char *base = strrchr (utf8_path, '\\');
    const char *dot = strrchr (base ? base + 1 : utf8_path, '.');

    if (dot && dot[1])
    {
        key = dot;
        for (char &c : key)
            c = (char) g_ascii_tolower (c);
    }

    for (const char *ext : per_file)
        if (key == ext)
            return shell_icon_for_path (utf8_path, size);

    /* The size is part of the key: a 16px Start-menu icon must not be handed
     * back to a 48px view. */
    if (size > 0)
        key += "@" + std::to_string (size);

    auto it = cache.find (key);
    if (it != cache.end ())
        return (GdkPixbuf *) g_object_ref (it->second);

    GdkPixbuf *pixbuf = shell_icon_for_path (utf8_path, size);
    if (!pixbuf)
        return NULL;

    /* The cache keeps its own reference; the caller frees the one it gets. */
    cache[key] = (GdkPixbuf *) g_object_ref (pixbuf);
    return pixbuf;
}

GdkPixbuf *shell_hicon_to_pixbuf (HICON icon, int width, int height)
{
    if (!icon)
        return NULL;

    ICONINFO iconInfo;
    if (!GetIconInfo (icon, &iconInfo))
        return NULL;

    if (width <= 0 || height <= 0)
    {
        BITMAP bm;
        if (iconInfo.hbmColor && GetObject (iconInfo.hbmColor, sizeof (bm), &bm))
        {
            width = bm.bmWidth;
            height = bm.bmHeight;
        }
        else
        {
            width = height = 32;
        }
    }

    HDC hdc = GetDC (NULL);
    HDC memDC = hdc ? CreateCompatibleDC (hdc) : NULL;

    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof (bmi.bmiHeader);
    bmi.bmiHeader.biWidth = width;
    bmi.bmiHeader.biHeight = -height; /* top-down DIB */
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    GdkPixbuf *pixbuf = NULL;
    HBITMAP hDIB = NULL;

    if (memDC)
        hDIB = CreateDIBSection (hdc, &bmi, DIB_RGB_COLORS, NULL, NULL, 0);

    if (hDIB)
    {
        HGDIOBJ old = SelectObject (memDC, hDIB);
        DrawIconEx (memDC, 0, 0, icon, width, height, 0, NULL, DI_NORMAL);

        guchar *pixels = (guchar *) g_malloc0 ((gsize) width * height * 4);
        if (pixels && GetDIBits (memDC, hDIB, 0, height, pixels, &bmi, DIB_RGB_COLORS))
            pixbuf = pixbuf_from_bgra (pixels, width, height, width * 4);
        g_free (pixels);

        SelectObject (memDC, old);
        DeleteObject (hDIB);
    }

    if (memDC)
        DeleteDC (memDC);
    if (hdc)
        ReleaseDC (NULL, hdc);

    DeleteObject (iconInfo.hbmColor);
    DeleteObject (iconInfo.hbmMask);

    return pixbuf;
}

GdkPixbuf *shell_icon_by_index (int index, int size)
{
    if (size <= 0)
        size = 32;

    WCHAR path[] = L"C:\\Windows\\System32\\shell32.dll";
    HICON hLarge = NULL;
    HICON hSmall = NULL;

    HRESULT hr = SHDefExtractIconW (path, index, 0, &hLarge, &hSmall,
                                    MAKELONG (size, size));
    if (FAILED (hr) || !hLarge)
        return NULL;

    GdkPixbuf *pixbuf = shell_hicon_to_pixbuf (hLarge, 0, 0);

    DestroyIcon (hLarge);
    if (hSmall)
        DestroyIcon (hSmall);

    return pixbuf;
}

GdkPixbuf *shell_icon_from_file (const char *utf8_path, int icon_index, int size)
{
    if (!utf8_path || !*utf8_path)
        return NULL;

    wchar_t *wide = win_utf8_to_wide (utf8_path);
    if (!wide)
        return NULL;

    HICON icon = NULL;
    UINT  extracted = ExtractIconExW (wide, icon_index, NULL, &icon, 1);
    g_free (wide);

    if (!extracted || !icon)
        return NULL;

    GdkPixbuf *pixbuf = shell_hicon_to_pixbuf (icon, size, size);
    DestroyIcon (icon);

    return pixbuf;
}

GdkPixbuf *win_window_icon (HWND hwnd, int icon_size)
{
    if (!hwnd)
        return NULL;

    if (icon_size <= 0)
        icon_size = 16;

    HICON hIcon = NULL;

    SendMessageTimeout (hwnd, WM_GETICON, ICON_SMALL2, 0, SMTO_ABORTIFHUNG, 100,
                        (PDWORD_PTR) &hIcon);
    if (!hIcon)
        SendMessageTimeout (hwnd, WM_GETICON, ICON_SMALL, 0, SMTO_ABORTIFHUNG, 100,
                            (PDWORD_PTR) &hIcon);
    if (!hIcon)
        hIcon = (HICON) GetClassLongPtr (hwnd, GCLP_HICONSM);
    if (!hIcon)
        return NULL;

    /* Not destroyed on purpose: the icon belongs to the window's process. */
    return shell_hicon_to_pixbuf (hIcon, icon_size, icon_size);
}
