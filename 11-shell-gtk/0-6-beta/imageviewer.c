#include "winutil.h"
#include "icons.h"
#include "gtkui.h"

// imageviewer.c
// Windows-only GTK3 Image Viewer using native Windows file handling
// - GTK3 + GdkPixbuf for UI + rendering
// - Win32 native file dialogs (GetOpenFileNameW / GetSaveFileNameW)
// - Native file operations: CopyFileW, DeleteFileW, SHFileOperationW (Recycle Bin)
// - Directory enumeration via FindFirstFileW / FindNextFileW
// Build (MSYS2 / MinGW-w64):
//   gcc `pkg-config --cflags gtk+-3.0` -o imageviewer imageviewer.c `pkg-config --libs gtk+-3.0` -lole32 -luuid -lshell32 -mwindows
//
// Feature set, in the spirit of Ristretto and IrfanView:
//   - browse the images of a folder, with wrap-around next/previous
//   - fit-to-window that follows the window size, actual size, free zoom
//   - Ctrl+wheel zooms around the pointer, the wheel alone pages
//   - drag with the left button to pan a zoomed image
//   - rotate and mirror, applied to the displayed image and to Save As
//   - slideshow with a selectable interval
//   - image information (pixels, file size, format, colour depth)
//   - copy to clipboard, set as desktop wallpaper, reveal in Explorer
//   - save as PNG/JPEG/BMP/TIFF, keeping rotation and mirroring
//   - drag and drop of files and folders
//   - themed like every other program (C:\Cabshell\themes\current)

#define _UTF8_TARGET
#define _UNICODE

#ifndef UNICODE
#define UNICODE
#endif

#include <gtk/gtk.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <windows.h>
#include <shlobj.h>
#include <commdlg.h>
#include <stdio.h>
#include <wchar.h>
#include <strsafe.h>
#include <math.h>

typedef struct {
    GtkApplication *app;
    GtkWidget *window;
    GtkWidget *vbox;
    GtkWidget *menubar;
    GtkWidget *toolbar;
    GtkWidget *scrolled;         // scrolled window containing the event box
    GtkWidget *eventbox;         // visible window for mouse events, holds the image
    GtkWidget *image;            // GtkImage showing current pixbuf
    GtkWidget *statusbar;
    guint status_context;

    GList *files;                // list of wchar_t* (wide UTF-16 paths)
    int index;                   // current index in files

    GdkPixbuf *orig_pixbuf;      // original loaded pixbuf (unscaled, unrotated)
    double zoom;                 // zoom factor (1.0 = 100%)
    gboolean fit_to_window;      // whether "fit to window" is active
    int rotation;                // rotation degrees (0/90/180/270)
    gboolean flip_h;
    gboolean flip_v;

    guint slideshow_timeout_id;  // gint source id
    unsigned int slideshow_interval_ms;

    gboolean fullscreen;
    guint fit_last_w, fit_last_h;  // last allocation the fit was computed for
    gboolean applying;             // guards against resize loops

    double pending_fx, pending_fy; // scroll centre to restore after a zoom
    gboolean pending_center;

    gboolean dragging;
    double drag_x, drag_y;
    double drag_h, drag_v;
} AppData;

static const wchar_t *image_extensions_w[] = {
    L".jpg", L".jpeg", L".png", L".gif", L".bmp", L".tif", L".tiff", L".webp", L".ico", L".xpm", NULL };

static wchar_t *utf8_to_wide(const char *in)
{
    return win_utf8_to_wide(in);
}

static char *wide_to_utf8(const wchar_t *in)
{
    return win_wide_to_utf8(in);
}

static gboolean has_image_ext_w(const wchar_t *path)
{
    const wchar_t *dot = wcsrchr(path, L'.');
    if (!dot) return FALSE;
    for (const wchar_t **ext = image_extensions_w; *ext; ++ext) {
        if (_wcsicmp(dot, *ext) == 0) return TRUE;
    }
    return FALSE;
}

static const wchar_t *current_path(AppData *d)
{
    if (!d->files || d->index < 0 || d->index >= (int)g_list_length(d->files)) return NULL;
    return g_list_nth_data(d->files, d->index);
}

static void status_message(AppData *d, const char *text)
{
    gtk_statusbar_pop(GTK_STATUSBAR(d->statusbar), d->status_context);
    gtk_statusbar_push(GTK_STATUSBAR(d->statusbar), d->status_context, text);
}

// Human readable size, e.g. "1.4 MB"
static void format_size(guint64 bytes, char *out, size_t out_size)
{
    if (bytes >= 1024ull * 1024ull * 1024ull)
        g_snprintf(out, out_size, "%.1f GB", (double)bytes / (1024.0 * 1024.0 * 1024.0));
    else if (bytes >= 1024ull * 1024ull)
        g_snprintf(out, out_size, "%.1f MB", (double)bytes / (1024.0 * 1024.0));
    else if (bytes >= 1024ull)
        g_snprintf(out, out_size, "%.0f KB", (double)bytes / 1024.0);
    else
        g_snprintf(out, out_size, "%llu bytes", (unsigned long long)bytes);
}

static guint64 file_size_of(const wchar_t *path)
{
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (!GetFileAttributesExW(path, GetFileExInfoStandard, &fad)) return 0;
    return ((guint64)fad.nFileSizeHigh << 32) | (guint64)fad.nFileSizeLow;
}

static void update_title(AppData *d)
{
    const wchar_t *wpath = current_path(d);
    if (!wpath) {
        gtk_window_set_title(GTK_WINDOW(d->window), "ImageViewer");
        return;
    }
    wchar_t name[MAX_PATH];
    const wchar_t *base = wcsrchr(wpath, L'\\');
    base = base ? base + 1 : wpath;
    StringCchCopyW(name, MAX_PATH, base);
    char *utf = wide_to_utf8(name);
    gchar *title = g_strdup_printf("%s — ImageViewer", utf ? utf : "");
    gtk_window_set_title(GTK_WINDOW(d->window), title);
    g_free(title);
    g_free(utf);
}

static void update_status(AppData *d)
{
    const wchar_t *wpath = current_path(d);
    if (!wpath) {
        status_message(d, "No image open — File ▸ Open");
        return;
    }
    char *utf = wide_to_utf8(wpath);
    char size[64];
    format_size(file_size_of(wpath), size, sizeof(size));

    int ow = d->orig_pixbuf ? gdk_pixbuf_get_width(d->orig_pixbuf) : 0;
    int oh = d->orig_pixbuf ? gdk_pixbuf_get_height(d->orig_pixbuf) : 0;
    int dw = ow, dh = oh;
    if (d->rotation % 180 != 0) { dw = oh; dh = ow; }

    gchar *msg = g_strdup_printf("%s — %d/%d — %d x %d — %s — %d%%%s",
                                 utf ? utf : "",
                                 d->index + 1,
                                 (int)g_list_length(d->files),
                                 dw, dh,
                                 size,
                                 (int)round(d->zoom * 100.0),
                                 d->fit_to_window ? " (fit)" : "");
    status_message(d, msg);
    g_free(msg);
    g_free(utf);
}

// Rotation and mirroring of the original, at full resolution.  Caller owns
// the returned reference.
static GdkPixbuf *oriented_pixbuf(AppData *d)
{
    if (!d->orig_pixbuf) return NULL;

    GdkPixbuf *cur = g_object_ref(d->orig_pixbuf);

    int r = ((d->rotation % 360) + 360) % 360;
    if (r != 0) {
        GdkPixbufRotation rot = GDK_PIXBUF_ROTATE_NONE;
        if (r == 90) rot = GDK_PIXBUF_ROTATE_CLOCKWISE;
        else if (r == 180) rot = GDK_PIXBUF_ROTATE_UPSIDEDOWN;
        else if (r == 270) rot = GDK_PIXBUF_ROTATE_COUNTERCLOCKWISE;
        GdkPixbuf *rotated = gdk_pixbuf_rotate_simple(cur, rot);
        if (rotated) {
            g_object_unref(cur);
            cur = rotated;
        }
    }
    if (d->flip_h) {
        GdkPixbuf *f = gdk_pixbuf_flip(cur, TRUE);
        if (f) { g_object_unref(cur); cur = f; }
    }
    if (d->flip_v) {
        GdkPixbuf *f = gdk_pixbuf_flip(cur, FALSE);
        if (f) { g_object_unref(cur); cur = f; }
    }
    return cur;
}

static void remember_view_center(AppData *d)
{
    GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
    GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
    double hu = gtk_adjustment_get_upper(ha);
    double vu = gtk_adjustment_get_upper(va);
    d->pending_fx = hu > 0 ? (gtk_adjustment_get_value(ha) + gtk_adjustment_get_page_size(ha) / 2.0) / hu : 0.5;
    d->pending_fy = vu > 0 ? (gtk_adjustment_get_value(va) + gtk_adjustment_get_page_size(va) / 2.0) / vu : 0.5;
    d->pending_center = TRUE;
}

static gboolean restore_view_center(gpointer userdata)
{
    AppData *d = userdata;
    if (!d->pending_center) return G_SOURCE_REMOVE;
    d->pending_center = FALSE;

    GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
    GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
    double hval = d->pending_fx * gtk_adjustment_get_upper(ha) - gtk_adjustment_get_page_size(ha) / 2.0;
    double vval = d->pending_fy * gtk_adjustment_get_upper(va) - gtk_adjustment_get_page_size(va) / 2.0;
    hval = CLAMP(hval, gtk_adjustment_get_lower(ha),
                 MAX(gtk_adjustment_get_lower(ha), gtk_adjustment_get_upper(ha) - gtk_adjustment_get_page_size(ha)));
    vval = CLAMP(vval, gtk_adjustment_get_lower(va),
                 MAX(gtk_adjustment_get_lower(va), gtk_adjustment_get_upper(va) - gtk_adjustment_get_page_size(va)));
    gtk_adjustment_set_value(ha, hval);
    gtk_adjustment_set_value(va, vval);
    return G_SOURCE_REMOVE;
}

static void apply_image_transformations(AppData *d)
{
    if (d->orig_pixbuf == NULL) {
        gtk_image_clear(GTK_IMAGE(d->image));
        update_status(d);
        return;
    }

    d->applying = TRUE;

    GdkPixbuf *oriented = oriented_pixbuf(d);
    if (!oriented) {
        gtk_image_clear(GTK_IMAGE(d->image));
        d->applying = FALSE;
        update_status(d);
        return;
    }

    int tw = gdk_pixbuf_get_width(oriented);
    int th = gdk_pixbuf_get_height(oriented);

    if (d->fit_to_window) {
        GtkAllocation alloc;
        gtk_widget_get_allocation(d->scrolled, &alloc);
        int vw = alloc.width - 20; if (vw <= 0) vw = tw;
        int vh = alloc.height - 20; if (vh <= 0) vh = th;
        double sx = (double)vw / (double)tw;
        double sy = (double)vh / (double)th;
        double s = (sx < sy) ? sx : sy;
        if (s <= 0) s = 1.0;
        if (s > 1.0) s = 1.0;   // never blow small images up when fitting
        tw = MAX(1, (int)(tw * s + 0.5));
        th = MAX(1, (int)(th * s + 0.5));
    } else {
        tw = MAX(1, (int)(tw * d->zoom + 0.5));
        th = MAX(1, (int)(th * d->zoom + 0.5));
    }

    GdkPixbuf *scaled = gdk_pixbuf_scale_simple(oriented, tw, th, GDK_INTERP_BILINEAR);
    if (scaled) {
        gtk_image_set_from_pixbuf(GTK_IMAGE(d->image), scaled);
        g_object_unref(scaled);
    }
    g_object_unref(oriented);

    d->applying = FALSE;
    update_status(d);

    if (d->pending_center) {
        g_idle_add(restore_view_center, d);
    }
}

static void load_image_at_index(AppData *d, int idx)
{
    if (!d->files) {
        update_status(d);
        return;
    }
    int len = g_list_length(d->files);
    if (len == 0) return;
    if (idx < 0) idx = len - 1;
    if (idx >= len) idx = 0;
    d->index = idx;

    wchar_t *wpath = g_list_nth_data(d->files, d->index);
    if (!wpath) return;

    if (d->orig_pixbuf) { g_object_unref(d->orig_pixbuf); d->orig_pixbuf = NULL; }

    char *utf = wide_to_utf8(wpath);
    GError *err = NULL;
    d->orig_pixbuf = gdk_pixbuf_new_from_file(utf, &err);
    if (!d->orig_pixbuf) {
        gchar *msg = g_strdup_printf("Failed to load: %s", err ? err->message : "unknown");
        g_clear_error(&err);
        status_message(d, msg);
        g_free(msg);
        g_free(utf);
        gtk_image_clear(GTK_IMAGE(d->image));
        update_title(d);
        return;
    }
    g_free(utf);

    d->rotation = 0;
    d->flip_h = FALSE;
    d->flip_v = FALSE;
    d->zoom = 1.0;
    d->fit_last_w = 0;
    d->fit_last_h = 0;

    apply_image_transformations(d);
    update_title(d);
}

// Directory enumeration using Win32 (fills wide-path GList)
static int wide_utf8_collate(const void *pa, const void *pb)
{
    const wchar_t *wa = *(const wchar_t **)pa;
    const wchar_t *wb = *(const wchar_t **)pb;
    char *ua = wide_to_utf8(wa);
    char *ub = wide_to_utf8(wb);
    int res = g_utf8_collate(ua, ub);
    g_free(ua);
    g_free(ub);
    return res;
}

static void load_folder(AppData *d, const wchar_t *folder_w, const wchar_t *startfile_w)
{
    // free existing
    if (d->files) {
        for (GList *l = d->files; l; l = l->next) g_free(l->data);
        g_list_free(d->files);
        d->files = NULL;
    }
    d->index = 0;

    wchar_t search_path[MAX_PATH];
    if (FAILED(StringCchCopyW(search_path, MAX_PATH, folder_w))) return;
    if (FAILED(StringCchCatW(search_path, MAX_PATH, L"\\*"))) return;

    WIN32_FIND_DATAW ffd;
    HANDLE hFind = FindFirstFileW(search_path, &ffd);
    if (hFind == INVALID_HANDLE_VALUE) return;

    GPtrArray *names = g_ptr_array_new_with_free_func(g_free);
    do {
        if (wcscmp(ffd.cFileName, L".") == 0 || wcscmp(ffd.cFileName, L"..") == 0) continue;
        if (ffd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        wchar_t full[MAX_PATH];
        if (FAILED(StringCchCopyW(full, MAX_PATH, folder_w))) continue;
        if (FAILED(StringCchCatW(full, MAX_PATH, L"\\"))) continue;
        if (FAILED(StringCchCatW(full, MAX_PATH, ffd.cFileName))) continue;
        if (has_image_ext_w(full)) {
            wchar_t *dup = (wchar_t*)g_malloc0((wcslen(full)+1) * sizeof(wchar_t));
            wcscpy(dup, full);
            g_ptr_array_add(names, dup);
        }
    } while (FindNextFileW(hFind, &ffd) != 0);
    FindClose(hFind);

    // sort UTF-8 order
    g_ptr_array_sort(names, wide_utf8_collate);

    // Transfer pointers to d->files (disable auto-free in array)
    g_ptr_array_set_free_func(names, NULL);
    for (guint i = 0; i < names->len; ++i) {
        d->files = g_list_append(d->files, g_ptr_array_index(names, i));
    }
    g_ptr_array_free(names, TRUE);

    if (startfile_w) {
        int pos = 0;
        for (GList *l = d->files; l; l = l->next, pos++) {
            if (_wcsicmp(l->data, startfile_w) == 0) {
                load_image_at_index(d, pos);
                return;
            }
        }
    }

    if (d->files) load_image_at_index(d, 0);
    else update_status(d);
}

// The file dialogs (open, save, choose folder) live in lib/winutil and are
// the native Windows ones every shell program now shares.

// Move to Recycle Bin using SHFileOperationW
static BOOL win_move_to_trash_w(const wchar_t *path)
{
    SHFILEOPSTRUCTW fileop = {0};
    // The path must be double-null terminated and can contain multiple paths separated by a single '\0'
    size_t len = wcslen(path);
    wchar_t *from = (wchar_t*)g_malloc0((len + 2) * sizeof(wchar_t));
    wcscpy(from, path);
    from[len+1] = L'\0';

    fileop.wFunc = FO_DELETE;
    fileop.pFrom = from;
    fileop.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT;

    int res = SHFileOperationW(&fileop);
    g_free(from);
    return (res == 0 && !fileop.fAnyOperationsAborted);
}

// Load an image or the first image of a folder, given an UTF-8 path.
static void open_path(AppData *d, const char *utf8_path)
{
    wchar_t *w = utf8_to_wide(utf8_path);
    if (!w) return;

    DWORD attr = GetFileAttributesW(w);
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) {
        load_folder(d, w, NULL);
    } else if (has_image_ext_w(w)) {
        wchar_t folder[MAX_PATH];
        wchar_t *last_sep = wcsrchr(w, L'\\');
        if (last_sep) {
            size_t prefix_len = (size_t)(last_sep - w);
            wcsncpy(folder, w, prefix_len);
            folder[prefix_len] = L'\0';
        } else {
            GetCurrentDirectoryW(MAX_PATH, folder);
        }
        load_folder(d, folder, w);
    } else {
        status_message(d, "Not a supported image file");
    }
    g_free(w);
}

static void on_open_file(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    char *file = win_file_dialog_open("Open",
        "Image Files|*.bmp;*.png;*.jpg;*.jpeg;*.gif;*.tif;*.tiff;*.webp;*.ico;*.xpm\n"
        "All Files|*.*", NULL);
    if (!file) return;

    open_path(d, file);
    g_free(file);
}

static void on_open_folder(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    char *folder = win_file_dialog_select_folder("Open image folder", NULL);
    if (!folder) return;

    wchar_t *wide = utf8_to_wide(folder);
    if (wide) {
        load_folder(d, wide, NULL);
        g_free(wide);
    }
    g_free(folder);
}

static void on_next(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->files) return;
    int len = g_list_length(d->files);
    if (len == 0) return;
    d->index = (d->index + 1) % len;
    load_image_at_index(d, d->index);
}

static void on_prev(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->files) return;
    int len = g_list_length(d->files);
    if (len == 0) return;
    d->index = (d->index - 1 + len) % len;
    load_image_at_index(d, d->index);
}

static void on_first(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->files) return;
    load_image_at_index(d, 0);
}

static void on_last(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->files) return;
    load_image_at_index(d, g_list_length(d->files) - 1);
}

static void on_zoom_in(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->orig_pixbuf) return;
    if (d->fit_to_window) {
        // continue from the size currently on screen
        GtkAllocation alloc;
        gtk_widget_get_allocation(d->scrolled, &alloc);
        int ow = gdk_pixbuf_get_width(d->orig_pixbuf);
        int oh = gdk_pixbuf_get_height(d->orig_pixbuf);
        if (d->rotation % 180 != 0) { int t = ow; ow = oh; oh = t; }
        double sx = (double)(alloc.width - 20) / (double)ow;
        double sy = (double)(alloc.height - 20) / (double)oh;
        d->zoom = MIN(MIN(sx, sy), 1.0);
        if (d->zoom <= 0) d->zoom = 1.0;
    }
    d->fit_to_window = FALSE;
    d->zoom *= 1.25;
    if (d->zoom > 16.0) d->zoom = 16.0;
    remember_view_center(d);
    apply_image_transformations(d);
}

static void on_zoom_out(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->orig_pixbuf) return;
    if (d->fit_to_window) {
        GtkAllocation alloc;
        gtk_widget_get_allocation(d->scrolled, &alloc);
        int ow = gdk_pixbuf_get_width(d->orig_pixbuf);
        int oh = gdk_pixbuf_get_height(d->orig_pixbuf);
        if (d->rotation % 180 != 0) { int t = ow; ow = oh; oh = t; }
        double sx = (double)(alloc.width - 20) / (double)ow;
        double sy = (double)(alloc.height - 20) / (double)oh;
        d->zoom = MIN(MIN(sx, sy), 1.0);
        if (d->zoom <= 0) d->zoom = 1.0;
    }
    d->fit_to_window = FALSE;
    d->zoom /= 1.25;
    if (d->zoom < 0.02) d->zoom = 0.02;
    remember_view_center(d);
    apply_image_transformations(d);
}

static void on_fit(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->fit_to_window = TRUE;
    d->fit_last_w = 0;
    d->fit_last_h = 0;
    apply_image_transformations(d);
}

static void on_actual_size(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->fit_to_window = FALSE;
    d->zoom = 1.0;
    remember_view_center(d);
    apply_image_transformations(d);
}

static void on_rotate_cw(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->rotation = (d->rotation + 90) % 360;
    apply_image_transformations(d);
}

static void on_rotate_ccw(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->rotation = (d->rotation - 90 + 360) % 360;
    apply_image_transformations(d);
}

static void on_flip_h(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->flip_h = !d->flip_h;
    apply_image_transformations(d);
}

static void on_flip_v(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->flip_v = !d->flip_v;
    apply_image_transformations(d);
}

static void on_reset_transforms(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    d->rotation = 0;
    d->flip_h = FALSE;
    d->flip_v = FALSE;
    apply_image_transformations(d);
}

static gboolean slideshow_tick(gpointer userdata)
{
    AppData *d = userdata;
    on_next(NULL, d);
    return G_SOURCE_CONTINUE;
}

static void slideshow_stop(AppData *d, gboolean tell)
{
    if (d->slideshow_timeout_id) {
        g_source_remove(d->slideshow_timeout_id);
        d->slideshow_timeout_id = 0;
        if (tell) status_message(d, "Slideshow stopped");
    }
}

static void on_slideshow_toggle(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (d->slideshow_timeout_id) {
        slideshow_stop(d, TRUE);
    } else {
        if (!d->files) {
            status_message(d, "Open a folder first, then start the slideshow");
            return;
        }
        d->slideshow_timeout_id = g_timeout_add(d->slideshow_interval_ms, slideshow_tick, d);
        gchar *msg = g_strdup_printf("Slideshow started (%u s)", d->slideshow_interval_ms / 1000);
        status_message(d, msg);
        g_free(msg);
    }
}

static void on_interval(GtkCheckMenuItem *item, gpointer userdata)
{
    AppData *d = userdata;
    if (!gtk_check_menu_item_get_active(item)) return;
    unsigned int secs = GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(item), "seconds"));
    if (secs < 1) secs = 1;
    d->slideshow_interval_ms = secs * 1000;
    if (d->slideshow_timeout_id) {
        g_source_remove(d->slideshow_timeout_id);
        d->slideshow_timeout_id = g_timeout_add(d->slideshow_interval_ms, slideshow_tick, d);
    }
}

static void on_delete_file(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    const wchar_t *wpath = current_path(d);
    if (!wpath) return;

    wchar_t *copy = (wchar_t*)g_malloc0((wcslen(wpath) + 1) * sizeof(wchar_t));
    wcscpy(copy, wpath);

    // Confirm
    char *utf = wide_to_utf8(copy);
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(d->window), GTK_DIALOG_MODAL,
                                               GTK_MESSAGE_WARNING, GTK_BUTTONS_OK_CANCEL,
                                               "Delete file?\n%s", utf ? utf : "");
    gtk_window_set_title(GTK_WINDOW(dialog), "Delete image");
    int resp = gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
    g_free(utf);

    if (resp == GTK_RESPONSE_OK) {
        BOOL ok = win_move_to_trash_w(copy);
        if (ok) {
            GList *node = g_list_nth(d->files, d->index);
            g_free(node->data);
            d->files = g_list_delete_link(d->files, node);
            if (d->files == NULL) {
                if (d->orig_pixbuf) { g_object_unref(d->orig_pixbuf); d->orig_pixbuf = NULL; }
                gtk_image_clear(GTK_IMAGE(d->image));
                d->index = 0;
                update_title(d);
                update_status(d);
                status_message(d, "Last image removed — Recycle Bin");
                g_free(copy);
                return;
            }
            if (d->index >= (int)g_list_length(d->files)) d->index = (int)g_list_length(d->files) - 1;
            load_image_at_index(d, d->index);
            status_message(d, "Moved to Recycle Bin");
        } else {
            status_message(d, "Failed to move to Recycle Bin");
        }
    }
    g_free(copy);
}

static const char *format_for_path(const wchar_t *path)
{
    const wchar_t *dot = wcsrchr(path, L'.');
    if (!dot) return "png";
    if (_wcsicmp(dot, L".jpg") == 0 || _wcsicmp(dot, L".jpeg") == 0) return "jpeg";
    if (_wcsicmp(dot, L".bmp") == 0) return "bmp";
    if (_wcsicmp(dot, L".tif") == 0 || _wcsicmp(dot, L".tiff") == 0) return "tiff";
    return "png";
}

static void on_save_as(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    const wchar_t *wpath = current_path(d);
    if (!wpath || !d->orig_pixbuf) return;

    char *current = wide_to_utf8(wpath);
    if (!current) return;
    char *start_dir = g_path_get_dirname(current);
    char *suggested = g_path_get_basename(current);
    char *dest = win_file_dialog_save("Save As", suggested,
        "PNG Image|*.png\n"
        "JPEG Image|*.jpg;*.jpeg\n"
        "Bitmap|*.bmp\n"
        "TIFF Image|*.tif;*.tiff", "png", start_dir);
    g_free(current);
    g_free(start_dir);
    g_free(suggested);
    if (!dest) return;

    wchar_t *wdest = utf8_to_wide(dest);
    g_free(dest);
    if (!wdest) return;

    // Give the file an extension when the user typed none.
    if (!wcsrchr(wcsrchr(wdest, L'\\') ? wcsrchr(wdest, L'\\') + 1 : wdest, L'.')) {
        wchar_t *grown = (wchar_t*)g_malloc0((wcslen(wdest) + 5) * sizeof(wchar_t));
        wcscpy(grown, wdest);
        wcscat(grown, L".png");
        g_free(wdest);
        wdest = grown;
    }

    // Save what is on screen: rotation and mirroring included, full resolution.
    GdkPixbuf *oriented = oriented_pixbuf(d);
    if (!oriented) { g_free(wdest); return; }

    const char *fmt = format_for_path(wdest);
    char *utf = wide_to_utf8(wdest);
    GError *err = NULL;
    gboolean ok;
    if (g_strcmp0(fmt, "jpeg") == 0) {
        ok = gdk_pixbuf_save(oriented, utf, fmt, &err, "quality", "92", NULL);
    } else {
        ok = gdk_pixbuf_save(oriented, utf, fmt, &err, NULL);
    }
    if (ok) {
        gchar *msg = g_strdup_printf("Saved %s", utf);
        status_message(d, msg);
        g_free(msg);
    } else {
        gchar *msg = g_strdup_printf("Save failed: %s", err ? err->message : "unknown");
        status_message(d, msg);
        g_free(msg);
        g_clear_error(&err);
    }
    g_object_unref(oriented);
    g_free(utf);
    g_free(wdest);
}

static void on_copy_image(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->orig_pixbuf) return;
    GdkPixbuf *oriented = oriented_pixbuf(d);
    if (!oriented) return;
    GtkClipboard *clipboard = gtk_clipboard_get(GDK_SELECTION_CLIPBOARD);
    gtk_clipboard_set_image(clipboard, oriented);
    g_object_unref(oriented);
    status_message(d, "Image copied to the clipboard");
}

static gchar *shell_background_path(void)
{
    gchar *dir = win_executable_dir();
    gchar *path = g_build_filename(dir, "background.png", NULL);
    g_free(dir);
    return path;
}

static void on_set_wallpaper(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    GdkPixbuf *oriented = oriented_pixbuf(d);
    if (!oriented) { status_message(d, "No image open"); return; }

    GError *err = NULL;

    // The shell's desktop paints background.png next to its own .exe, so that
    // copy is what the user actually sees (and what survives a restart).
    gchar *background = shell_background_path();
    gboolean shell_ok = gdk_pixbuf_save(oriented, background, "png", &err,
                                        "compression", "6", NULL);
    if (!shell_ok && err) { g_clear_error(&err); err = NULL; }

    // Windows' own wallpaper is set from a bitmap in a stable folder, because
    // PNG is not accepted everywhere and the temp folder can be cleaned up.
    gchar *state_dir = NULL;
    wchar_t appdata[MAX_PATH];
    if (SUCCEEDED(SHGetFolderPathW(NULL, CSIDL_LOCAL_APPDATA, NULL, 0, appdata))) {
        char *utf = wide_to_utf8(appdata);
        if (utf) {
            state_dir = g_build_filename(utf, "11shell", NULL);
            g_free(utf);
            g_mkdir_with_parents(state_dir, 0777);
        }
    }
    gchar *bmp = g_build_filename(state_dir ? state_dir : g_get_tmp_dir(),
                                  "wallpaper.bmp", NULL);
    gboolean bmp_ok = gdk_pixbuf_save(oriented, bmp, "bmp", &err, NULL);
    if (!bmp_ok && err) { g_clear_error(&err); err = NULL; }
    g_object_unref(oriented);

    BOOL applied = FALSE;
    if (bmp_ok) {
        wchar_t *wpath = utf8_to_wide(bmp);
        if (wpath) {
            applied = SystemParametersInfoW(SPI_SETDESKWALLPAPER, 0, (PVOID)wpath,
                                            SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
            g_free(wpath);
        }
    }

    if (shell_ok) status_message(d, "Image set as desktop background");
    else if (applied) status_message(d, "Image set as desktop wallpaper");
    else status_message(d, "Could not set the desktop background");

    g_free(bmp);
    g_free(state_dir);
    g_free(background);
}

static void on_reveal(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    const wchar_t *wpath = current_path(d);
    if (!wpath) return;

    wchar_t args[MAX_PATH + 32];
    if (FAILED(StringCchPrintfW(args, MAX_PATH + 32, L"/select,\"%s\"", wpath))) return;

    ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL);
}

static void on_image_info(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    const wchar_t *wpath = current_path(d);
    if (!wpath || !d->orig_pixbuf) {
        status_message(d, "No image open");
        return;
    }

    char *utf = wide_to_utf8(wpath);
    char size[64];
    format_size(file_size_of(wpath), size, sizeof(size));

    int ow = gdk_pixbuf_get_width(d->orig_pixbuf);
    int oh = gdk_pixbuf_get_height(d->orig_pixbuf);
    int nch = gdk_pixbuf_get_n_channels(d->orig_pixbuf);
    gboolean alpha = gdk_pixbuf_get_has_alpha(d->orig_pixbuf);
    int dw = ow, dh = oh;
    if (d->rotation % 180 != 0) { dw = oh; dh = ow; }

    const wchar_t *dot = wcsrchr(wpath, L'.');
    char *fmt = dot ? wide_to_utf8(dot + 1) : g_strdup("unknown");
    if (fmt) { for (char *p = fmt; *p; ++p) *p = g_ascii_toupper(*p); }

    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(d->window), GTK_DIALOG_MODAL,
                                               GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE,
                                               "Image information");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "File:        %s\n"
        "Format:      %s\n"
        "File size:   %s\n"
        "Pixels:      %d x %d\n"
        "Displayed:   %d x %d\n"
        "Rotation:    %d°%s%s\n"
        "Colours:     %d channel%s, %s\n"
        "Zoom:        %d%%%s",
        utf ? utf : "",
        fmt ? fmt : "unknown",
        size,
        ow, oh,
        dw, dh,
        d->rotation,
        d->flip_h ? ", mirrored horizontally" : "",
        d->flip_v ? ", mirrored vertically" : "",
        nch, nch == 1 ? "" : "s",
        alpha ? "with transparency" : "no transparency",
        (int)round(d->zoom * 100.0),
        d->fit_to_window ? " (fit to window)" : "");

    gtk_window_set_title(GTK_WINDOW(dialog), "Image information");
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);

    g_free(fmt);
    g_free(utf);
}

static void on_shortcuts(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(d->window), GTK_DIALOG_MODAL,
                                               GTK_MESSAGE_INFO, GTK_BUTTONS_CLOSE,
                                               "Keyboard shortcuts");
    gtk_message_dialog_format_secondary_text(GTK_MESSAGE_DIALOG(dialog),
        "Left / Right, Space, Page Up / Down   previous / next image\n"
        "Home / End                            first / last image\n"
        "+ / -                                 zoom in / out\n"
        "Ctrl + mouse wheel                    zoom at the pointer\n"
        "Mouse wheel                           previous / next image\n"
        "Drag with the left button             pan a zoomed image\n"
        "T                                     fit to window\n"
        "A, Ctrl+0                             actual size (100%%)\n"
        "R / L                                 rotate right / left\n"
        "H / V                                 mirror horizontally / vertically\n"
        "F11 or F                              fullscreen (Esc leaves it)\n"
        "S                                     start / stop slideshow\n"
        "I                                     image information\n"
        "Ctrl+C                                copy image to clipboard\n"
        "Ctrl+S                                save as\n"
        "Ctrl+O, O                             open file\n"
        "Delete                                move image to the Recycle Bin\n"
        "Double-click                          toggle fullscreen\n"
        "Drag a file or folder onto the window open it");
    gtk_window_set_title(GTK_WINDOW(dialog), "Keyboard shortcuts");
    gtk_dialog_run(GTK_DIALOG(dialog));
    gtk_widget_destroy(dialog);
}

static void on_about(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    gtk_show_about_dialog(GTK_WINDOW(d->window),
                          "program-name", "ImageViewer",
                          "version", "0.6 beta",
                          "comments", "Part of the 11 Shell. Browse a folder of images, zoom, "
                                      "rotate, mirror, set the wallpaper and run a slideshow.",
                          "logo-icon-name", "image-x-generic",
                          "license-type", GTK_LICENSE_GPL_3_0,
                          "website", "https://github.com/",
                          NULL);
}

static void on_quit(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    g_application_quit(G_APPLICATION(d->app));
}

// --- view toggles -------------------------------------------------------

static void toggle_fullscreen(AppData *d)
{
    d->fullscreen = !d->fullscreen;
    if (d->fullscreen) {
        gtk_widget_hide(d->menubar);
        gtk_widget_hide(d->toolbar);
        gtk_widget_hide(d->statusbar);
        gtk_window_fullscreen(GTK_WINDOW(d->window));
    } else {
        gtk_window_unfullscreen(GTK_WINDOW(d->window));
        gtk_widget_show(d->menubar);
        gtk_widget_show(d->toolbar);
        gtk_widget_show(d->statusbar);
    }
}

// --- scrolled view events ----------------------------------------------

static gboolean on_size_allocate(GtkWidget *widget, GtkAllocation *alloc, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->orig_pixbuf || !d->fit_to_window || d->applying) return FALSE;
    if ((guint)alloc->width == d->fit_last_w && (guint)alloc->height == d->fit_last_h) return FALSE;
    d->fit_last_w = alloc->width;
    d->fit_last_h = alloc->height;
    apply_image_transformations(d);
    return FALSE;
}

static gboolean on_scroll(GtkWidget *widget, GdkEventScroll *event, gpointer userdata)
{
    AppData *d = userdata;

    double dx = 0, dy = 0;
    if (!gdk_event_get_scroll_deltas((GdkEvent *)event, &dx, &dy)) {
        dy = (event->direction == GDK_SCROLL_UP) ? -1.0 : (event->direction == GDK_SCROLL_DOWN) ? 1.0 : 0.0;
        dx = (event->direction == GDK_SCROLL_LEFT) ? -1.0 : (event->direction == GDK_SCROLL_RIGHT) ? 1.0 : 0.0;
    }

    if (event->state & GDK_CONTROL_MASK) {
        if (dy == 0) return GDK_EVENT_PROPAGATE;
        if (!d->orig_pixbuf) return GDK_EVENT_STOP;

        // Zoom around the pointer: keep the point under the cursor roughly put.
        double fx = 0.5, fy = 0.5;
        GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
        GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
        double hu = gtk_adjustment_get_upper(ha);
        double vu = gtk_adjustment_get_upper(va);
        if (hu > 0) fx = ((gtk_adjustment_get_value(ha) + event->x) / hu);
        if (vu > 0) fy = ((gtk_adjustment_get_value(va) + event->y) / vu);
        d->pending_fx = CLAMP(fx, 0.0, 1.0);
        d->pending_fy = CLAMP(fy, 0.0, 1.0);
        d->pending_center = TRUE;

        if (d->fit_to_window) {
            GtkAllocation alloc;
            gtk_widget_get_allocation(d->scrolled, &alloc);
            int ow = gdk_pixbuf_get_width(d->orig_pixbuf);
            int oh = gdk_pixbuf_get_height(d->orig_pixbuf);
            if (d->rotation % 180 != 0) { int t = ow; ow = oh; oh = t; }
            double sx = (double)(alloc.width - 20) / (double)ow;
            double sy = (double)(alloc.height - 20) / (double)oh;
            d->zoom = MIN(MIN(sx, sy), 1.0);
            if (d->zoom <= 0) d->zoom = 1.0;
            d->fit_to_window = FALSE;
        }
        d->zoom *= (dy < 0) ? 1.15 : (1.0 / 1.15);
        d->zoom = CLAMP(d->zoom, 0.02, 16.0);
        apply_image_transformations(d);
        return GDK_EVENT_STOP;
    }

    if (dy < 0) on_prev(NULL, d);
    else if (dy > 0) on_next(NULL, d);
    return GDK_EVENT_STOP;
}

static gboolean on_button_press(GtkWidget *widget, GdkEventButton *event, gpointer userdata)
{
    AppData *d = userdata;

    if (event->type == GDK_2BUTTON_PRESS && event->button == 1) {
        gtk_window_set_decorated(GTK_WINDOW(d->window), d->fullscreen);
        toggle_fullscreen(d);
        return GDK_EVENT_STOP;
    }

    if (event->button == 1 && d->orig_pixbuf && !d->fit_to_window) {
        GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
        GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
        d->dragging = TRUE;
        d->drag_x = event->x_root;
        d->drag_y = event->y_root;
        d->drag_h = gtk_adjustment_get_value(ha);
        d->drag_v = gtk_adjustment_get_value(va);
        gtk_widget_grab_focus(d->window);
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static gboolean on_button_release(GtkWidget *widget, GdkEventButton *event, gpointer userdata)
{
    AppData *d = userdata;
    if (event->button == 1 && d->dragging) {
        d->dragging = FALSE;
        return GDK_EVENT_STOP;
    }
    return GDK_EVENT_PROPAGATE;
}

static gboolean on_motion(GtkWidget *widget, GdkEventMotion *event, gpointer userdata)
{
    AppData *d = userdata;
    if (!d->dragging) return GDK_EVENT_PROPAGATE;

    GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
    GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(GTK_SCROLLED_WINDOW(d->scrolled));
    double dx = event->x_root - d->drag_x;
    double dy = event->y_root - d->drag_y;
    gtk_adjustment_set_value(ha, CLAMP(d->drag_h - dx, gtk_adjustment_get_lower(ha),
                                       MAX(gtk_adjustment_get_lower(ha),
                                           gtk_adjustment_get_upper(ha) - gtk_adjustment_get_page_size(ha))));
    gtk_adjustment_set_value(va, CLAMP(d->drag_v - dy, gtk_adjustment_get_lower(va),
                                       MAX(gtk_adjustment_get_lower(va),
                                           gtk_adjustment_get_upper(va) - gtk_adjustment_get_page_size(va))));
    return GDK_EVENT_STOP;
}

// --- drag and drop ------------------------------------------------------

static void on_drag_data(GtkWidget *widget, GdkDragContext *context, gint x, gint y,
                         GtkSelectionData *data, guint info, guint time, gpointer userdata)
{
    AppData *d = userdata;
    gchar **uris = gtk_selection_data_get_uris(data);
    if (uris && uris[0]) {
        char *path = g_filename_from_uri(uris[0], NULL, NULL);
        if (path) {
            open_path(d, path);
            g_free(path);
        }
        g_strfreev(uris);
        gtk_drag_finish(context, TRUE, FALSE, time);
        return;
    }
    gtk_drag_finish(context, FALSE, FALSE, time);
}

// --- keyboard -----------------------------------------------------------

static void on_toggle_fullscreen_item(GtkWidget *widget, gpointer userdata)
{
    AppData *d = userdata;
    gtk_window_set_decorated(GTK_WINDOW(d->window), d->fullscreen);
    toggle_fullscreen(d);
}

static gboolean on_key_press(GtkWidget *widget, GdkEventKey *event, gpointer userdata)
{
    AppData *d = userdata;
    gboolean ctrl = (event->state & GDK_CONTROL_MASK) != 0;

    switch (event->keyval) {
        case GDK_KEY_Right:
        case GDK_KEY_Page_Down:
        case GDK_KEY_space: on_next(NULL, d); break;
        case GDK_KEY_Left:
        case GDK_KEY_Page_Up: on_prev(NULL, d); break;
        case GDK_KEY_Home: on_first(NULL, d); break;
        case GDK_KEY_End: on_last(NULL, d); break;
        case GDK_KEY_plus:
        case GDK_KEY_equal:
        case GDK_KEY_KP_Add: on_zoom_in(NULL, d); break;
        case GDK_KEY_minus:
        case GDK_KEY_KP_Subtract: on_zoom_out(NULL, d); break;
        case GDK_KEY_0:
            if (ctrl) on_actual_size(NULL, d); else return FALSE;
            break;
        case GDK_KEY_a: on_actual_size(NULL, d); break;
        case GDK_KEY_t: on_fit(NULL, d); break;
        case GDK_KEY_r: on_rotate_cw(NULL, d); break;
        case GDK_KEY_l: on_rotate_ccw(NULL, d); break;
        case GDK_KEY_h: on_flip_h(NULL, d); break;
        case GDK_KEY_v: on_flip_v(NULL, d); break;
        case GDK_KEY_F11:
        case GDK_KEY_f:
            gtk_window_set_decorated(GTK_WINDOW(d->window), d->fullscreen);
            toggle_fullscreen(d);
            break;
        case GDK_KEY_Escape:
            if (d->fullscreen) {
                gtk_window_set_decorated(GTK_WINDOW(d->window), TRUE);
                toggle_fullscreen(d);
            } else if (d->slideshow_timeout_id) {
                slideshow_stop(d, TRUE);
            } else {
                return FALSE;
            }
            break;
        case GDK_KEY_s:
            if (ctrl) on_save_as(NULL, d); else on_slideshow_toggle(NULL, d);
            break;
        case GDK_KEY_o:
            if (ctrl) on_open_file(NULL, d); else on_open_file(NULL, d);
            break;
        case GDK_KEY_c:
            if (ctrl) on_copy_image(NULL, d); else return FALSE;
            break;
        case GDK_KEY_i:
            if (ctrl) on_image_info(NULL, d); else on_image_info(NULL, d);
            break;
        case GDK_KEY_Delete: on_delete_file(NULL, d); break;
        case GDK_KEY_F5: on_slideshow_toggle(NULL, d); break;
        case GDK_KEY_q:
            if (ctrl) on_quit(NULL, d); else return FALSE;
            break;
        default: return FALSE;
    }
    return TRUE;
}

// --- menus and toolbar --------------------------------------------------

/* Same shape as the menus in Cabinet and the Text Editor: mnemonic labels,
 * stock menu items, no extra per-item alignment. */
static GtkWidget *menu_item(const char *label)
{
    return gtk_menu_item_new_with_mnemonic(label);
}

static void build_menu_and_toolbar(AppData *d, GtkWidget *vbox)
{
    GtkWidget *menubar = gtk_menu_bar_new();
    d->menubar = menubar;

    // File
    GtkWidget *filemenu = gtk_menu_new();
    GtkWidget *file = gtk_menu_item_new_with_mnemonic("_File");

    GtkWidget *open = menu_item("_Open...");
    GtkWidget *open_folder = menu_item("Open _Folder...");
    GtkWidget *saveas = menu_item("Save _As...");
    GtkWidget *copyimg = menu_item("_Copy Image");
    GtkWidget *wallpaper = menu_item("Set as _Wallpaper");
    GtkWidget *reveal = menu_item("Show in _Explorer");
    GtkWidget *info = menu_item("Image _Information...");
    GtkWidget *del = menu_item("_Move to Recycle Bin");
    GtkWidget *quit = menu_item("_Quit");

    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file), filemenu);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), open);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), open_folder);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), saveas);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), copyimg);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), wallpaper);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), reveal);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), info);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), del);
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(filemenu), quit);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), file);

    // View
    GtkWidget *viewmenu = gtk_menu_new();
    GtkWidget *view = gtk_menu_item_new_with_mnemonic("_View");
    GtkWidget *next = menu_item("_Next Image");
    GtkWidget *prev = menu_item("_Previous Image");
    GtkWidget *zin = menu_item("_Zoom In");
    GtkWidget *zout = menu_item("Zoom _Out");
    GtkWidget *fit = menu_item("_Fit to Window");
    GtkWidget *actual = menu_item("_Actual Size (100%)");
    GtkWidget *rot_cw = menu_item("_Rotate Right");
    GtkWidget *rot_ccw = menu_item("Rotate _Left");
    GtkWidget *flip_h = menu_item("Mirror _Horizontally");
    GtkWidget *flip_v = menu_item("Mirror _Vertically");
    GtkWidget *reset = menu_item("_Reset Rotation and Mirroring");
    GtkWidget *fullscreen = menu_item("_Fullscreen");

    gtk_menu_item_set_submenu(GTK_MENU_ITEM(view), viewmenu);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), next);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), prev);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), zin);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), zout);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), fit);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), actual);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), rot_cw);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), rot_ccw);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), flip_h);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), flip_v);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), reset);
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), gtk_separator_menu_item_new());
    gtk_menu_shell_append(GTK_MENU_SHELL(viewmenu), fullscreen);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), view);

    // Slideshow
    GtkWidget *slideshow = gtk_menu_item_new_with_mnemonic("_Slideshow");
    GtkWidget *slideshowmenu = gtk_menu_new();
    GtkWidget *start_stop = menu_item("Start / _Stop");
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(slideshow), slideshowmenu);
    gtk_menu_shell_append(GTK_MENU_SHELL(slideshowmenu), start_stop);
    gtk_menu_shell_append(GTK_MENU_SHELL(slideshowmenu), gtk_separator_menu_item_new());

    GSList *interval_group = NULL;
    const unsigned int intervals[] = { 2, 3, 5, 10 };
    for (guint i = 0; i < G_N_ELEMENTS(intervals); ++i) {
        gchar *label = g_strdup_printf("%u seconds", intervals[i]);
        GtkWidget *item = gtk_radio_menu_item_new_with_label(interval_group, label);
        interval_group = gtk_radio_menu_item_get_group(GTK_RADIO_MENU_ITEM(item));
        if (intervals[i] == d->slideshow_interval_ms / 1000)
            gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(item), TRUE);
        g_object_set_data(G_OBJECT(item), "seconds", GUINT_TO_POINTER(intervals[i]));
        g_signal_connect(item, "toggled", G_CALLBACK(on_interval), d);
        gtk_menu_shell_append(GTK_MENU_SHELL(slideshowmenu), item);
        g_free(label);
    }
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), slideshow);

    // Help
    GtkWidget *helpmenu = gtk_menu_new();
    GtkWidget *help = gtk_menu_item_new_with_mnemonic("_Help");
    GtkWidget *shortcuts = menu_item("_Keyboard Shortcuts");
    GtkWidget *about = menu_item("_About ImageViewer");
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(help), helpmenu);
    gtk_menu_shell_append(GTK_MENU_SHELL(helpmenu), shortcuts);
    gtk_menu_shell_append(GTK_MENU_SHELL(helpmenu), about);
    gtk_menu_shell_append(GTK_MENU_SHELL(menubar), help);

    g_signal_connect(open, "activate", G_CALLBACK(on_open_file), d);
    g_signal_connect(open_folder, "activate", G_CALLBACK(on_open_folder), d);
    g_signal_connect(saveas, "activate", G_CALLBACK(on_save_as), d);
    g_signal_connect(copyimg, "activate", G_CALLBACK(on_copy_image), d);
    g_signal_connect(wallpaper, "activate", G_CALLBACK(on_set_wallpaper), d);
    g_signal_connect(reveal, "activate", G_CALLBACK(on_reveal), d);
    g_signal_connect(info, "activate", G_CALLBACK(on_image_info), d);
    g_signal_connect(del, "activate", G_CALLBACK(on_delete_file), d);
    g_signal_connect(quit, "activate", G_CALLBACK(on_quit), d);

    g_signal_connect(next, "activate", G_CALLBACK(on_next), d);
    g_signal_connect(prev, "activate", G_CALLBACK(on_prev), d);
    g_signal_connect(zin, "activate", G_CALLBACK(on_zoom_in), d);
    g_signal_connect(zout, "activate", G_CALLBACK(on_zoom_out), d);
    g_signal_connect(fit, "activate", G_CALLBACK(on_fit), d);
    g_signal_connect(actual, "activate", G_CALLBACK(on_actual_size), d);
    g_signal_connect(rot_cw, "activate", G_CALLBACK(on_rotate_cw), d);
    g_signal_connect(rot_ccw, "activate", G_CALLBACK(on_rotate_ccw), d);
    g_signal_connect(flip_h, "activate", G_CALLBACK(on_flip_h), d);
    g_signal_connect(flip_v, "activate", G_CALLBACK(on_flip_v), d);
    g_signal_connect(reset, "activate", G_CALLBACK(on_reset_transforms), d);
    g_signal_connect(fullscreen, "activate", G_CALLBACK(on_toggle_fullscreen_item), d);

    g_signal_connect(start_stop, "activate", G_CALLBACK(on_slideshow_toggle), d);
    g_signal_connect(shortcuts, "activate", G_CALLBACK(on_shortcuts), d);
    g_signal_connect(about, "activate", G_CALLBACK(on_about), d);

    gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

    GtkWidget *toolbar = gtk_toolbar_new();
    d->toolbar = toolbar;
    gtk_toolbar_set_style(GTK_TOOLBAR(toolbar), GTK_TOOLBAR_ICONS);

    GtkToolItem *btn_open = gtk_tool_button_new(gtk_image_new_from_icon_name("document-open", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);
    GtkToolItem *btn_prev = gtk_tool_button_new(gtk_image_new_from_icon_name("go-previous", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);
    GtkToolItem *btn_next = gtk_tool_button_new(gtk_image_new_from_icon_name("go-next", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);
    GtkToolItem *btn_zoom_in = gtk_tool_button_new(gtk_image_new_from_icon_name("zoom-in", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);
    GtkToolItem *btn_zoom_out = gtk_tool_button_new(gtk_image_new_from_icon_name("zoom-out", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);
    GtkToolItem *btn_fit = gtk_tool_button_new(NULL, "Fit");
    GtkToolItem *btn_actual = gtk_tool_button_new(NULL, "Actual");
    GtkToolItem *btn_rotate_cw = gtk_tool_button_new(NULL, "Rot CW");
    GtkToolItem *btn_rotate_ccw = gtk_tool_button_new(NULL, "Rot CCW");
    GtkToolItem *btn_flip_h = gtk_tool_button_new(NULL, "Mirror");
    GtkToolItem *btn_slideshow = gtk_tool_button_new(NULL, "Slideshow");
    GtkToolItem *btn_info = gtk_tool_button_new(gtk_image_new_from_icon_name("dialog-information", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);
    GtkToolItem *btn_delete = gtk_tool_button_new(gtk_image_new_from_icon_name("edit-delete", GTK_ICON_SIZE_LARGE_TOOLBAR), NULL);

    gtk_tool_item_set_tooltip_text(btn_open, "Open an image");
    gtk_tool_item_set_tooltip_text(btn_prev, "Previous image (Left)");
    gtk_tool_item_set_tooltip_text(btn_next, "Next image (Right)");
    gtk_tool_item_set_tooltip_text(btn_zoom_in, "Zoom in (+)");
    gtk_tool_item_set_tooltip_text(btn_zoom_out, "Zoom out (-)");
    gtk_tool_item_set_tooltip_text(btn_fit, "Fit to window (T)");
    gtk_tool_item_set_tooltip_text(btn_actual, "Actual size (A)");
    gtk_tool_item_set_tooltip_text(btn_rotate_cw, "Rotate right (R)");
    gtk_tool_item_set_tooltip_text(btn_rotate_ccw, "Rotate left (L)");
    gtk_tool_item_set_tooltip_text(btn_flip_h, "Mirror horizontally (H)");
    gtk_tool_item_set_tooltip_text(btn_slideshow, "Start or stop the slideshow (S)");
    gtk_tool_item_set_tooltip_text(btn_info, "Image information (I)");
    gtk_tool_item_set_tooltip_text(btn_delete, "Move to the Recycle Bin");

    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_open, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_prev, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_next, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), gtk_separator_tool_item_new(), -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_zoom_in, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_zoom_out, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_fit, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_actual, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), gtk_separator_tool_item_new(), -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_rotate_cw, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_rotate_ccw, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_flip_h, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), gtk_separator_tool_item_new(), -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_slideshow, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_info, -1);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), btn_delete, -1);

    g_signal_connect(btn_open, "clicked", G_CALLBACK(on_open_file), d);
    g_signal_connect(btn_prev, "clicked", G_CALLBACK(on_prev), d);
    g_signal_connect(btn_next, "clicked", G_CALLBACK(on_next), d);
    g_signal_connect(btn_zoom_in, "clicked", G_CALLBACK(on_zoom_in), d);
    g_signal_connect(btn_zoom_out, "clicked", G_CALLBACK(on_zoom_out), d);
    g_signal_connect(btn_fit, "clicked", G_CALLBACK(on_fit), d);
    g_signal_connect(btn_actual, "clicked", G_CALLBACK(on_actual_size), d);
    g_signal_connect(btn_rotate_cw, "clicked", G_CALLBACK(on_rotate_cw), d);
    g_signal_connect(btn_rotate_ccw, "clicked", G_CALLBACK(on_rotate_ccw), d);
    g_signal_connect(btn_flip_h, "clicked", G_CALLBACK(on_flip_h), d);
    g_signal_connect(btn_slideshow, "clicked", G_CALLBACK(on_slideshow_toggle), d);
    g_signal_connect(btn_info, "clicked", G_CALLBACK(on_image_info), d);
    g_signal_connect(btn_delete, "clicked", G_CALLBACK(on_delete_file), d);

    gtk_box_pack_start(GTK_BOX(vbox), toolbar, FALSE, FALSE, 0);
}

static void free_app_data(AppData *d)
{
    slideshow_stop(d, FALSE);
    if (d->files) {
        for (GList *l = d->files; l; l = l->next) g_free(l->data);
        g_list_free(d->files);
        d->files = NULL;
    }
    if (d->orig_pixbuf) {
        g_object_unref(d->orig_pixbuf);
        d->orig_pixbuf = NULL;
    }
    g_free(d);
}

static int g_argc = 0;
static char **g_argv = NULL;

static void activate(GtkApplication *app, gpointer user_data)
{
    AppData *d = g_new0(AppData, 1);
    d->app = app;
    d->files = NULL;
    d->index = 0;
    d->orig_pixbuf = NULL;
    d->zoom = 1.0;
    d->fit_to_window = TRUE;
    d->rotation = 0;
    d->flip_h = FALSE;
    d->flip_v = FALSE;
    d->slideshow_timeout_id = 0;
    d->slideshow_interval_ms = 3000; // 3s
    d->fullscreen = FALSE;

    // The same theme as every other program.
    gtk_load_default_css();

    d->window = gtk_application_window_new(app);
    gtk_window_set_default_size(GTK_WINDOW(d->window), 900, 650);
    gtk_window_set_title(GTK_WINDOW(d->window), "ImageViewer");
    gtk_window_set_icon_name(GTK_WINDOW(d->window), "image-x-generic");

    // Create main container
    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    d->vbox = vbox;
    gtk_container_add(GTK_CONTAINER(d->window), vbox);

    // Build menu and toolbar
    build_menu_and_toolbar(d, vbox);

    // Create scrolled window and image.  The event box gives the image a real
    // window, so wheel, drag and double-click reach us.
    d->scrolled = gtk_scrolled_window_new(NULL, NULL);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(d->scrolled),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    d->eventbox = gtk_event_box_new();
    gtk_widget_add_events(d->eventbox, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
                                       GDK_BUTTON1_MOTION_MASK | GDK_SCROLL_MASK |
                                       GDK_SMOOTH_SCROLL_MASK | GDK_POINTER_MOTION_MASK);
    d->image = gtk_image_new();
    gtk_widget_set_halign(d->image, GTK_ALIGN_CENTER);
    gtk_widget_set_valign(d->image, GTK_ALIGN_CENTER);
    gtk_container_add(GTK_CONTAINER(d->eventbox), d->image);
    gtk_container_add(GTK_CONTAINER(d->scrolled), d->eventbox);
    gtk_box_pack_start(GTK_BOX(vbox), d->scrolled, TRUE, TRUE, 0);

    // Create status bar
    d->statusbar = gtk_statusbar_new();
    d->status_context = gtk_statusbar_get_context_id(GTK_STATUSBAR(d->statusbar), "status");
    gtk_box_pack_start(GTK_BOX(vbox), d->statusbar, FALSE, FALSE, 0);

    // Mouse and resize behaviour
    g_signal_connect(d->eventbox, "scroll-event", G_CALLBACK(on_scroll), d);
    g_signal_connect(d->scrolled, "scroll-event", G_CALLBACK(on_scroll), d);
    g_signal_connect(d->eventbox, "button-press-event", G_CALLBACK(on_button_press), d);
    g_signal_connect(d->eventbox, "button-release-event", G_CALLBACK(on_button_release), d);
    g_signal_connect(d->eventbox, "motion-notify-event", G_CALLBACK(on_motion), d);
    g_signal_connect(d->scrolled, "size-allocate", G_CALLBACK(on_size_allocate), d);

    // Keyboard
    g_signal_connect(d->window, "key-press-event", G_CALLBACK(on_key_press), d);

    // Drag and drop of files and folders
    static const GtkTargetEntry drop_types[] = {
        { (gchar *)"text/uri-list", 0, 0 }
    };
    gtk_drag_dest_set(d->window, GTK_DEST_DEFAULT_ALL, drop_types, G_N_ELEMENTS(drop_types),
                      GDK_ACTION_COPY);
    g_signal_connect(d->window, "drag-data-received", G_CALLBACK(on_drag_data), d);

    // Process command line arguments
    for (int i = 1; i < g_argc; i += 1) {
        if (g_argv && g_argv[i]) open_path(d, g_argv[i]);
    }

    g_object_set_data_full(G_OBJECT(d->window), "app-data", d, (GDestroyNotify)free_app_data);

    // Show all widgets
    gtk_widget_show_all(d->window);
    update_status(d);
}

int main(int argc, char *argv[])
{
    // Initialize COM for shell interactions
    CoInitialize(NULL);

    g_argc = argc;
    g_argv = argv;

    GtkApplication *app = gtk_application_new("org.example.imageviewer", G_APPLICATION_DEFAULT_FLAGS);
    g_signal_connect(app, "activate", G_CALLBACK(activate), NULL);

    // Run the application
    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);

    // Cleanup
    CoUninitialize();
    return status;
}
