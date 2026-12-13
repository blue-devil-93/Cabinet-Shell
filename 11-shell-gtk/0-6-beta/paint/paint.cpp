/*
 * Paint Rush 1.8 — a classic Paintbrush clone for GTK 3, written in C++.
 *
 * "Paintbrush" here means Microsoft Paintbrush for Windows 3.1 (and the
 * PC Paintbrush family it came from): the paint program of that era and
 * nothing newer.  The toolbox, the line-size box, the brush shapes, the
 * 28-colour palette, left/right button colours, cut-outs, Zoom In/Out and
 * the Image Attributes dialog are all taken from it.
 *
 * The layout and behaviour were checked against the same generation of
 * simple paint programs the user pointed at — XPaint (and its GNOME port
 * gpaint), KolourPaint and early GNOME Paint — but only the old Paintbrush
 * tool set is implemented.  Later additions (eyedropper, pencil tool,
 * rotate, greyscale, image effects, layers, antialiased shapes) are
 * deliberately absent.
 *
 * A few navigation and feedback touches follow AzPainter 2: the wheel zooms
 * around the pointer, the zoom level can be picked from a list, the canvas
 * pans with the middle button or Space+drag, the pointer shows the size of
 * the nib, and the side panel previews the current nib.  None of them adds a
 * tool or an effect that old Paintbrush did not have.
 *
 * The toolbox pictures are 48 px PNG files in icons/, drawn by
 * tools/make_icons.cpp.  They are embedded in a separate little library —
 * paintbrush-icons.dll on Windows, libpaintbrush-icons.so elsewhere — which
 * the program loads at start-up, so the icons can be replaced without
 * rebuilding the executable.  If no library is found Paint Rush falls back to
 * the PNG files next to the program, and then to plain text labels.
 *
 * Build on Windows (MSYS2, UCRT64 or MINGW64 shell):
 *   pacman -S --needed mingw-w64-ucrt-x86_64-gtk3 mingw-w64-ucrt-x86_64-toolchain
 *   make            (or: build.bat)
 * Build on Linux:
 *   make
 *
 * License: MIT
 */

#include "gtkui.h"
#include "winutil.h"

#include <gtk/gtk.h>
#include <cairo.h>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <gmodule.h>

#ifdef _WIN32
#include <windows.h>
#else
#include <unistd.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define APP_ID      "org.paintrush.PaintRush"
#define APP_TITLE   "Paint Rush"
#define APP_VERSION "1.8"
#define ICON_SIZE   48          /* toolbox icon size in pixels */
#define SIDEBAR_W   170         /* room for two ICON_SIZE tool columns */
#define CANVAS_W    640          /* Paintbrush's VGA canvas */
#define CANVAS_H    480
#define MAX_UNDO    24
#define MAX_ZOOM    8           /* 800 % */
#define MIN_ZOOM    0.25        /* 25 %  */

/* The zoom levels the View menu, the wheel and the zoom box offer. Below
   100 % the picture is squeezed and smoothed; from 100 % up every image
   pixel becomes a whole block of screen pixels, as in Paintbrush. */
static const double ZOOM_STEPS[] = { 0.25, 0.5, 1.0, 2.0, 4.0, 8.0 };
static const int ZOOM_STEP_COUNT =
    (int)(sizeof ZOOM_STEPS / sizeof ZOOM_STEPS[0]);
#define NUM_COLORS  28

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/* ------------------------------------------------------------------ *\
 * Tools — the Paintbrush 3.1 tool box, in its order, two columns
\* ------------------------------------------------------------------ */

enum Tool : int {
    TOOL_SCISSORS = 0,      /* free-form cut-out   */
    TOOL_SELECT,            /* rectangular cut-out */
    TOOL_AIRBRUSH,
    TOOL_TEXT,
    TOOL_COLOR_ERASER,
    TOOL_ERASER,
    TOOL_FILL,              /* paint roller        */
    TOOL_BRUSH,
    TOOL_CURVE,
    TOOL_LINE,
    TOOL_RECT,
    TOOL_FRECT,
    TOOL_RRECT,
    TOOL_FRRECT,
    TOOL_ELLIPSE,
    TOOL_FELLIPSE,
    TOOL_POLYGON,
    TOOL_FPOLYGON,
    TOOL_COUNT
};

static const char *TOOL_NAMES[TOOL_COUNT] = {
    "Scissors", "Pick", "Airbrush", "Text",
    "Colour eraser", "Eraser", "Fill", "Brush",
    "Curve", "Line", "Rectangle", "Filled rectangle",
    "Rounded rectangle", "Filled rounded rectangle",
    "Ellipse", "Filled ellipse", "Polygon", "Filled polygon"
};

/* The names under the tool pictures, kept to one line each. */
static const char *TOOL_LABELS[TOOL_COUNT] = {
    "Scissors", "Pick", "Airbrush", "Text",
    "Colour eraser", "Eraser", "Fill", "Brush",
    "Curve", "Line", "Rectangle", "Filled rect",
    "Rounded rect", "Filled round", "Ellipse", "Filled ellipse",
    "Polygon", "Filled poly"
};

/* File names of the toolbox icons in icons/: one 48 px PNG per tool. */
static const char *TOOL_ICONS[TOOL_COUNT] = {
    "scissors", "pick", "spray", "text",
    "colour-eraser", "eraser", "fill", "brush",
    "curve", "line", "rect", "rect-filled",
    "round", "round-filled", "ellipse", "ellipse-filled",
    "polygon", "polygon-filled"
};

static const char *TOOL_TIPS[TOOL_COUNT] = {
    "Scissors (M) — draw around an irregular cut-out, then drag it",
    "Pick (S) — drag a rectangular cut-out, then drag it",
    "Airbrush (Y) — spray dots",
    "Text (T) — click and type",
    "Colour eraser (O) — drag over pixels of the primary colour",
    "Eraser (E) — erase to the secondary colour",
    "Fill (F) — flood fill an area",
    "Brush (B) — freehand drawing; size from the line-size box",
    "Curve (V) — click to place anchors; drag a point or its handle to bend, Enter to stamp",
    "Line (L) — drag a straight line",
    "Rectangle (R) — drag an outline rectangle; Shift+R for filled",
    "Filled rectangle (Shift+R) — outline in one colour, fill in the other",
    "Rounded rectangle (U) — drag an outline rounded rectangle",
    "Filled rounded rectangle (Shift+U)",
    "Ellipse (E) — drag an outline ellipse; Shift+E for filled",
    "Filled ellipse (Shift+E) — outline in one colour, fill in the other",
    "Polygon (G) — click each corner, double-click to close",
    "Filled polygon (Shift+G) — click each corner (straight sides), double-click to close"
};

static const guint32 PALETTE_CLASSIC[NUM_COLORS] = {
    0x000000, 0x808080, 0x000080, 0x008080, 0x008000, 0x808000, 0x800000,
    0x800080, 0x408080, 0x404000, 0xff8000, 0x804000, 0xff0040, 0x004080,
    0xffffff, 0xc0c0c0, 0x0000ff, 0x00ffff, 0x00ff00, 0xffff00, 0xff0000,
    0xff00ff, 0x80ffff, 0x80ff00, 0xffff80, 0xff8080, 0x8000ff, 0x4080ff
};

/* Paintbrush's line-size box. */
static const int LINE_SIZES[] = { 1, 2, 3, 5, 8 };
static const int LINE_SIZE_COUNT = 5;

enum BrushShape : int {
    BRUSH_CIRCLE = 0,
    BRUSH_SQUARE,
    BRUSH_SLASH,
    BRUSH_BSLASH,
    BRUSH_COUNT
};

static const char *BRUSH_NAMES[BRUSH_COUNT] = {
    "Round brush", "Square brush", "Slash brush", "Backslash brush"
};

struct Point {
    double x, y;
};

struct App;

static void update_status(App *app);
static void refresh_color_swatches(App *app);
static void redraw(App *app);
static void sel_commit(App *app);
static void update_cursor(App *app);

struct App {
    /* widgets */
    GtkWidget *window = nullptr;
    GtkWidget *darea = nullptr;
    GtkWidget *scrolled = nullptr;
    GtkWidget *status_label = nullptr;
    GtkWidget *size_combo = nullptr;
    GtkWidget *fg_swatch = nullptr;
    GtkWidget *bg_swatch = nullptr;
    GtkWidget *palette_box = nullptr;
    std::vector<GtkWidget *> swatches;
    GtkWidget *tool_buttons[TOOL_COUNT] = {};

    /* canvas */
    cairo_surface_t *surface = nullptr;
    std::vector<cairo_surface_t *> undo;
    std::vector<cairo_surface_t *> redo;

    /* settings */
    Tool tool = TOOL_BRUSH;
    guint32 fg = 0x000000;
    guint32 bg = 0xffffff;
    bool using_bg = false;
    int size_index = 1;                 /* index into LINE_SIZES */
    int brush_shape = BRUSH_CIRCLE;
    double zoom = 1.0;
    bool show_grid = true;
    std::vector<guint32> colors;

    /* navigation and pointer feedback (AzPainter-style) */
    bool space_down = false;
    bool panning = false;
    double pan_root_x = 0, pan_root_y = 0;
    bool hover_on = false;
    double hover_x = 0, hover_y = 0;    /* drawing-area pixels */
    bool syncing_zoom = false;
    GtkWidget *zoom_combo = nullptr;
    GtkWidget *brush_preview = nullptr;

    /* freehand / shapes */
    bool drawing = false;
    double start_x = 0, start_y = 0;
    double cur_x = 0, cur_y = 0;
    double last_x = -1, last_y = -1;

    /* polygon */
    bool poly_on = false;
    std::vector<Point> poly;
    guint32 poly_color = 0;
    bool poly_filled = false;

    /* Curve: a path of anchors, each with an incoming and an outgoing
       control point. The anchors and handles stay grabbable until the path
       is stamped onto the picture, so a line can be bent after it is drawn. */
    struct CurveNode {
        double x, y;            /* the anchor itself */
        double ix, iy;          /* control point before the anchor */
        double ox, oy;          /* control point after the anchor */
    };
    bool curve_on = false;
    std::vector<CurveNode> curve;
    guint32 curve_color = 0;
    int curve_drag = -1;        /* anchor being dragged, -1 when none */
    int curve_part = 0;         /* 0 = anchor, 1 = in-handle, 2 = out-handle */
    bool curve_mouse = false;   /* rubber band towards the pointer */
    double curve_mx = 0, curve_my = 0;

    /* selection */
    bool sel_on = false;
    std::vector<unsigned char> mask;    /* full canvas */
    int sx = 0, sy = 0, sw = 0, sh = 0; /* bounding box */

    bool marching = false;              /* scissors path being drawn */
    std::vector<Point> march;

    /* floating cut-out */
    bool float_on = false;
    bool float_moving = false;
    cairo_surface_t *float_surf = nullptr;
    std::vector<unsigned char> float_mask;
    int float_w = 0, float_h = 0;
    double float_x = 0, float_y = 0;
    double grab_dx = 0, grab_dy = 0;
    double float_ox = 0, float_oy = 0;  /* where it was lifted from */

    /* clipboard */
    cairo_surface_t *clip = nullptr;
    std::vector<unsigned char> clip_mask;
    int clip_w = 0, clip_h = 0;

    /* text */
    std::string font_family = "Sans";
    double font_size = 24.0;
    bool font_bold = false;
    bool font_italic = false;

    std::string filename;
    bool syncing = false;
};

/* ------------------------------------------------------------------ *\
 * Colour and surface helpers
\* ------------------------------------------------------------------ */

static void unpack(guint32 c, double *r, double *g, double *b)
{
    *r = ((c >> 16) & 0xff) / 255.0;
    *g = ((c >> 8) & 0xff) / 255.0;
    *b = (c & 0xff) / 255.0;
}

static void set_source_rgb32(cairo_t *cr, guint32 c)
{
    double r, g, b;
    unpack(c, &r, &g, &b);
    cairo_set_source_rgb(cr, r, g, b);
}

static guint32 current_color(App *app)
{
    return app->using_bg ? app->bg : app->fg;
}

static guint32 other_color(App *app)
{
    return app->using_bg ? app->fg : app->bg;
}

static int line_size(App *app)
{
    return LINE_SIZES[std::max(0, std::min(LINE_SIZE_COUNT - 1, app->size_index))];
}

static cairo_surface_t *surface_new(int w, int h)
{
    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                    std::max(1, w), std::max(1, h));
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(s);
    return s;
}

static cairo_surface_t *surface_copy(cairo_surface_t *src)
{
    int w = cairo_image_surface_get_width(src);
    int h = cairo_image_surface_get_height(src);
    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                      std::max(1, w), std::max(1, h));
    cairo_t *cr = cairo_create(dst);
    cairo_set_source_surface(cr, src, 0, 0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(dst);
    return dst;
}

static void surface_clear(cairo_surface_t *s)
{
    cairo_t *cr = cairo_create(s);
    cairo_set_source_rgb(cr, 1.0, 1.0, 1.0);
    cairo_paint(cr);
    cairo_destroy(cr);
    cairo_surface_flush(s);
}

static int surface_w(App *app)
{
    return app->surface ? cairo_image_surface_get_width(app->surface) : 0;
}

static int surface_h(App *app)
{
    return app->surface ? cairo_image_surface_get_height(app->surface) : 0;
}

static void redraw(App *app)
{
    if (app->darea)
        gtk_widget_queue_draw(app->darea);
}

static void update_size_request(App *app)
{
    if (!app->darea)
        return;
    gtk_widget_set_size_request(app->darea,
                                (int)std::lround(surface_w(app) * app->zoom),
                                (int)std::lround(surface_h(app) * app->zoom));
    gtk_widget_queue_resize(app->darea);
    gtk_widget_queue_draw(app->darea);
}

static void update_status(App *app)
{
    if (!app->status_label)
        return;

    const int w = surface_w(app), h = surface_h(app);
    char *text;

    if (app->last_x >= 0.0)
        text = g_strdup_printf("%d, %d      %d × %d      %d%%      %s      %d px",
                               (int)app->last_x, (int)app->last_y, w, h,
                               (int)std::lround(app->zoom * 100.0),
                               TOOL_NAMES[app->tool], line_size(app));
    else
        text = g_strdup_printf("—      %d × %d      %d%%      %s      %d px",
                               w, h, (int)std::lround(app->zoom * 100.0),
                               TOOL_NAMES[app->tool], line_size(app));

    if (app->curve_on) {
        char *hint = g_strdup_printf(
            "%s      Enter: stamp the curve      Esc: cancel", text);
        g_free(text);
        text = hint;
    }

    gtk_label_set_text(GTK_LABEL(app->status_label), text);
    g_free(text);
}

/* ------------------------------------------------------------------ *\
 * Zoom and navigation
\* ------------------------------------------------------------------ */

static double zoom_clamped(double zoom)
{
    if (!(zoom > 0.0))          /* also catches NaN */
        zoom = 1.0;

    zoom = std::min((double)MAX_ZOOM, std::max((double)MIN_ZOOM, zoom));

    /* Snap to the nearest offered level. */
    double best = ZOOM_STEPS[0];
    for (int i = 1; i < ZOOM_STEP_COUNT; i++)
        if (std::fabs(ZOOM_STEPS[i] - zoom) < std::fabs(best - zoom))
            best = ZOOM_STEPS[i];
    return best;
}

static int zoom_index(double zoom)
{
    int best = 0;
    for (int i = 1; i < ZOOM_STEP_COUNT; i++)
        if (std::fabs(ZOOM_STEPS[i] - zoom) < std::fabs(ZOOM_STEPS[best] - zoom))
            best = i;
    return best;
}

static double clamp_adjustment(GtkAdjustment *adj, double value)
{
    const double lo = gtk_adjustment_get_lower(adj);
    const double hi = std::max(lo, gtk_adjustment_get_upper(adj) -
                                      gtk_adjustment_get_page_size(adj));
    return std::min(std::max(value, lo), hi);
}

static void sync_zoom_combo(App *app)
{
    if (!app->zoom_combo)
        return;

    app->syncing_zoom = true;
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->zoom_combo),
                             zoom_index(app->zoom));
    app->syncing_zoom = false;
}

/* Change the zoom and keep the canvas point under (ax, ay) — a point in
   drawing-area pixels — where it is on the screen. */
static void zoom_apply(App *app, double zoom, double ax, double ay)
{
    zoom = zoom_clamped(zoom);
    if (!app->surface || zoom == app->zoom)
        return;

    GtkAdjustment *ha = nullptr;
    GtkAdjustment *va = nullptr;
    if (app->scrolled) {
        ha = gtk_scrolled_window_get_hadjustment(
                 GTK_SCROLLED_WINDOW(app->scrolled));
        va = gtk_scrolled_window_get_vadjustment(
                 GTK_SCROLLED_WINDOW(app->scrolled));
    }

    const double cx = ax / app->zoom;
    const double cy = ay / app->zoom;
    const double screen_x = ax - (ha ? gtk_adjustment_get_value(ha) : 0.0);
    const double screen_y = ay - (va ? gtk_adjustment_get_value(va) : 0.0);

    app->zoom = zoom;
    update_size_request(app);
    sync_zoom_combo(app);
    update_status(app);

    /* Let the scrolled window see the new size request before scrolling. */
    while (gtk_events_pending())
        gtk_main_iteration_do(FALSE);

    if (ha)
        gtk_adjustment_set_value(ha,
            clamp_adjustment(ha, cx * app->zoom - screen_x));
    if (va)
        gtk_adjustment_set_value(va,
            clamp_adjustment(va, cy * app->zoom - screen_y));

    redraw(app);
}

static void zoom_at_view_center(App *app, double zoom)
{
    double ax = 0, ay = 0;

    if (app->scrolled) {
        GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(
                                 GTK_SCROLLED_WINDOW(app->scrolled));
        GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(
                                 GTK_SCROLLED_WINDOW(app->scrolled));
        ax = gtk_adjustment_get_value(ha) +
             gtk_adjustment_get_page_size(ha) / 2.0;
        ay = gtk_adjustment_get_value(va) +
             gtk_adjustment_get_page_size(va) / 2.0;
    }

    zoom_apply(app, zoom, ax, ay);
}

/* On-screen diameter of the nib outline for the current tool, 0 if none. */
static double cursor_diameter(App *app)
{
    double d;

    switch (app->tool) {
    case TOOL_AIRBRUSH:
        d = std::max(4.0, line_size(app) * 4.0);
        break;
    case TOOL_COLOR_ERASER:
        d = std::max(4.0, line_size(app) * 2.0);
        break;
    case TOOL_BRUSH:
    case TOOL_ERASER:
        d = line_size(app);
        break;
    default:
        return 0.0;
    }

    return std::max(d * app->zoom, 6.0);
}

static void set_canvas(App *app, cairo_surface_t *src)
{
    if (app->surface)
        cairo_surface_destroy(app->surface);
    app->surface = surface_copy(src);
    update_size_request(app);
    update_status(app);
}

/* ------------------------------------------------------------------ *\
 * Undo
\* ------------------------------------------------------------------ */

static void push_undo(App *app)
{
    if (!app->surface)
        return;

    app->undo.push_back(surface_copy(app->surface));

    if ((int)app->undo.size() > MAX_UNDO) {
        cairo_surface_destroy(app->undo.front());
        app->undo.erase(app->undo.begin());
    }
}

static void clear_redo(App *app)
{
    for (cairo_surface_t *s : app->redo)
        cairo_surface_destroy(s);
    app->redo.clear();
}

static void free_history(App *app)
{
    for (cairo_surface_t *s : app->undo)
        cairo_surface_destroy(s);
    for (cairo_surface_t *s : app->redo)
        cairo_surface_destroy(s);
    app->undo.clear();
    app->redo.clear();
}

/* ------------------------------------------------------------------ *\
 * Selection
\* ------------------------------------------------------------------ */

static void sel_drop_float(App *app)
{
    if (app->float_surf)
        cairo_surface_destroy(app->float_surf);
    app->float_surf = nullptr;
    app->float_mask.clear();
    app->float_w = app->float_h = 0;
    app->float_on = false;
    app->float_moving = false;
}

static void sel_clear(App *app)
{
    app->sel_on = false;
    app->mask.assign((size_t)surface_w(app) * surface_h(app), 0);
    app->sx = app->sy = app->sw = app->sh = 0;
    app->marching = false;
    app->march.clear();
}

static bool sel_test(App *app, int x, int y)
{
    const int w = surface_w(app), h = surface_h(app);
    if (!app->sel_on || x < 0 || y < 0 || x >= w || y >= h)
        return false;
    if (app->mask.size() != (size_t)w * h)
        return false;
    return app->mask[(size_t)y * w + x] != 0;
}

static void sel_bounds_recalc(App *app)
{
    const int w = surface_w(app), h = surface_h(app);
    int x0 = w, y0 = h, x1 = -1, y1 = -1;

    app->sel_on = false;
    if (app->mask.size() != (size_t)w * h)
        return;

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (!app->mask[(size_t)y * w + x])
                continue;
            app->sel_on = true;
            x0 = std::min(x0, x);
            y0 = std::min(y0, y);
            x1 = std::max(x1, x);
            y1 = std::max(y1, y);
        }
    }

    if (!app->sel_on) {
        app->sx = app->sy = app->sw = app->sh = 0;
        return;
    }
    app->sx = x0;
    app->sy = y0;
    app->sw = x1 - x0 + 1;
    app->sh = y1 - y0 + 1;
}

static void sel_set_rect(App *app, int x, int y, int w, int h)
{
    const int cw = surface_w(app), ch = surface_h(app);
    sel_clear(app);

    int x0 = std::max(0, std::min(x, x + w));
    int y0 = std::max(0, std::min(y, y + h));
    int x1 = std::min(cw, std::max(x, x + w));
    int y1 = std::min(ch, std::max(y, y + h));
    if (x0 >= x1 || y0 >= y1)
        return;

    for (int yy = y0; yy < y1; yy++)
        for (int xx = x0; xx < x1; xx++)
            app->mask[(size_t)yy * cw + xx] = 1;

    sel_bounds_recalc(app);
}

static void sel_set_scissors(App *app, const std::vector<Point> &pts)
{
    if (pts.size() < 3) {
        sel_clear(app);
        return;
    }

    const int w = surface_w(app), h = surface_h(app);
    cairo_surface_t *tmp = cairo_image_surface_create(CAIRO_FORMAT_A8, w, h);
    cairo_t *cr = cairo_create(tmp);

    /* An A8 surface stores coverage in its alpha channel, so clear it
     * before drawing the cut-out polygon in opaque white. */
    cairo_set_operator(cr, CAIRO_OPERATOR_CLEAR);
    cairo_paint(cr);
    cairo_set_operator(cr, CAIRO_OPERATOR_OVER);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_move_to(cr, pts[0].x, pts[0].y);
    for (size_t i = 1; i < pts.size(); i++)
        cairo_line_to(cr, pts[i].x, pts[i].y);
    cairo_close_path(cr);
    cairo_fill(cr);
    cairo_destroy(cr);
    cairo_surface_flush(tmp);

    const unsigned char *data = cairo_image_surface_get_data(tmp);
    const int stride = cairo_image_surface_get_stride(tmp);

    sel_clear(app);
    for (int y = 0; y < h; y++)
        for (int x = 0; x < w; x++)
            if (data[(size_t)y * stride + x] > 127)
                app->mask[(size_t)y * w + x] = 1;

    cairo_surface_destroy(tmp);
    sel_bounds_recalc(app);
}

static void canvas_pixels(App *app, guint32 **pix, int *row)
{
    cairo_surface_flush(app->surface);
    *pix = reinterpret_cast<guint32 *>(cairo_image_surface_get_data(app->surface));
    *row = cairo_image_surface_get_stride(app->surface) / 4;
}

static void pixels_done(App *app)
{
    cairo_surface_mark_dirty(app->surface);
}

/* Lift the selected pixels into a floating cut-out, leaving the hole
 * filled with the secondary colour — just like a Paintbrush cut-out. */
static void sel_lift(App *app)
{
    if (!app->sel_on || app->float_on)
        return;

    const int w = surface_w(app), h = surface_h(app);
    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    cairo_surface_t *f = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                    app->sw, app->sh);
    cairo_surface_flush(f);
    guint32 *fpix = reinterpret_cast<guint32 *>(cairo_image_surface_get_data(f));
    const int frow = cairo_image_surface_get_stride(f) / 4;

    std::vector<unsigned char> fmask((size_t)app->sw * app->sh, 0);
    const guint32 hole = 0xff000000u | (app->bg & 0x00ffffffu);

    for (int y = 0; y < app->sh; y++) {
        for (int x = 0; x < app->sw; x++) {
            const int cx = app->sx + x, cy = app->sy + y;
            if (cx < 0 || cy < 0 || cx >= w || cy >= h)
                continue;
            if (!app->mask[(size_t)cy * w + cx])
                continue;
            fmask[(size_t)y * app->sw + x] = 1;
            fpix[(size_t)y * frow + x] = pix[(size_t)cy * row + cx];
            pix[(size_t)cy * row + cx] = hole;
        }
    }
    cairo_surface_mark_dirty(f);
    pixels_done(app);

    app->float_surf = f;
    app->float_mask = fmask;
    app->float_w = app->sw;
    app->float_h = app->sh;
    app->float_x = app->sx;
    app->float_y = app->sy;
    app->float_ox = app->sx;
    app->float_oy = app->sy;
    app->float_on = true;
    app->float_moving = true;
}

/* Put the floating cut-out down and rebuild the selection around it. */
static void sel_commit(App *app)
{
    if (!app->float_on)
        return;

    const int w = surface_w(app), h = surface_h(app);
    const int ox = (int)std::lround(app->float_x);
    const int oy = (int)std::lround(app->float_y);

    cairo_surface_flush(app->float_surf);
    const guint32 *fpix = reinterpret_cast<const guint32 *>(
        cairo_image_surface_get_data(app->float_surf));
    const int frow = cairo_image_surface_get_stride(app->float_surf) / 4;

    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    sel_clear(app);
    app->mask.assign((size_t)w * h, 0);

    for (int y = 0; y < app->float_h; y++) {
        for (int x = 0; x < app->float_w; x++) {
            if (!app->float_mask[(size_t)y * app->float_w + x])
                continue;
            const int cx = ox + x, cy = oy + y;
            if (cx < 0 || cy < 0 || cx >= w || cy >= h)
                continue;
            pix[(size_t)cy * row + cx] = fpix[(size_t)y * frow + x];
            app->mask[(size_t)cy * w + cx] = 1;
        }
    }
    pixels_done(app);

    sel_drop_float(app);
    sel_bounds_recalc(app);
    redraw(app);
}

/* Throw the floating cut-out away, restoring it where it was lifted. */
static void sel_cancel_float(App *app)
{
    if (!app->float_on)
        return;
    app->float_x = app->float_ox;
    app->float_y = app->float_oy;
    sel_commit(app);
}

/* ------------------------------------------------------------------ *\
 * Drawing primitives
\* ------------------------------------------------------------------ */

static bool tool_is_filled(Tool t)
{
    return t == TOOL_FRECT || t == TOOL_FRRECT || t == TOOL_FELLIPSE ||
           t == TOOL_FPOLYGON;
}

static Tool tool_base(Tool t)
{
    switch (t) {
    case TOOL_FRECT:    return TOOL_RECT;
    case TOOL_FRRECT:   return TOOL_RRECT;
    case TOOL_FELLIPSE: return TOOL_ELLIPSE;
    case TOOL_FPOLYGON: return TOOL_POLYGON;
    default:            return t;
    }
}

static void round_rect_path(cairo_t *cr, double left, double top,
                            double w, double h)
{
    double r = std::min(w, h) * 0.25;
    if (r < 0.5)
        r = 0.5;
    if (r > 24.0)
        r = 24.0;
    if (w < 0.5 || h < 0.5) {
        cairo_rectangle(cr, left, top, w, h);
        return;
    }

    cairo_new_sub_path(cr);
    cairo_arc(cr, left + w - r, top + r, r, -M_PI / 2, 0);
    cairo_arc(cr, left + w - r, top + h - r, r, 0, M_PI / 2);
    cairo_arc(cr, left + r, top + h - r, r, M_PI / 2, M_PI);
    cairo_arc(cr, left + r, top + r, r, M_PI, 3 * M_PI / 2);
    cairo_close_path(cr);
}

static void shape_path(cairo_t *cr, Tool tool,
                       double x0, double y0, double x1, double y1)
{
    const double left = std::min(x0, x1);
    const double top  = std::min(y0, y1);
    const double w    = std::fabs(x1 - x0);
    const double h    = std::fabs(y1 - y0);

    switch (tool_base(tool)) {
    case TOOL_LINE:
        cairo_move_to(cr, x0, y0);
        cairo_line_to(cr, x1, y1);
        break;
    case TOOL_RECT:
        cairo_rectangle(cr, left, top, w, h);
        break;
    case TOOL_RRECT:
        round_rect_path(cr, left, top, w, h);
        break;
    case TOOL_ELLIPSE:
        if (w < 0.5 && h < 0.5) {
            cairo_arc(cr, left, top, 0.5, 0, 2 * M_PI);
            break;
        }
        cairo_save(cr);
        cairo_translate(cr, left + w / 2.0, top + h / 2.0);
        cairo_scale(cr, std::max(w / 2.0, 0.25), std::max(h / 2.0, 0.25));
        cairo_arc(cr, 0, 0, 1.0, 0.0, 2.0 * M_PI);
        cairo_restore(cr);
        break;
    default:
        break;
    }
}

static void stroke_setup(App *app, cairo_t *cr, guint32 color)
{
    const int ls = line_size(app);

    /* Old Paintbrush had no antialiasing: keep every edge a hard pixel. */
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_set_line_width(cr, (double)ls);
    set_source_rgb32(cr, color);

    switch (app->brush_shape) {
    case BRUSH_SQUARE:
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_MITER);
        break;
    default:
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        break;
    }
}

/* The slash and backslash nibs are a bundle of short diagonal strokes. */
static void paint_diagonal_nib(App *app, cairo_t *cr, double x0, double y0,
                               double x1, double y1, guint32 color, bool back)
{
    const int ls = line_size(app);
    const double n = std::max(1.0, ls / 2.5);
    const double dx = back ? n : -n;
    const double dy = n;

    cairo_save(cr);
    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_set_line_width(cr, std::max(1.0, ls / std::max(2.0, n)));
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_BUTT);
    set_source_rgb32(cr, color);

    for (double t = 0.0; t <= 1.0001; t += 1.0 / std::max(2.0, std::ceil(ls / 2.0))) {
        const double px = x0 + (x1 - x0) * t;
        const double py = y0 + (y1 - y0) * t;
        cairo_move_to(cr, px - dx, py - dy);
        cairo_line_to(cr, px + dx, py + dy);
    }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void paint_stroke(App *app, double x0, double y0,
                         double x1, double y1, guint32 color)
{
    cairo_t *cr = cairo_create(app->surface);

    if (app->brush_shape == BRUSH_SLASH || app->brush_shape == BRUSH_BSLASH)
        paint_diagonal_nib(app, cr, x0, y0, x1, y1, color,
                           app->brush_shape == BRUSH_BSLASH);
    else {
        stroke_setup(app, cr, color);
        cairo_move_to(cr, x0, y0);
        cairo_line_to(cr, x1, y1);
        cairo_stroke(cr);
    }

    cairo_destroy(cr);
    cairo_surface_flush(app->surface);
}

static void paint_airbrush(App *app, double x, double y, guint32 color)
{
    cairo_t *cr = cairo_create(app->surface);
    const double radius = std::max(2.0, line_size(app) * 2.0);

    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    set_source_rgb32(cr, color);
    for (int i = 0; i < 20; i++) {
        const double a = g_random_double_range(0.0, 2.0 * M_PI);
        const double d = std::sqrt(g_random_double()) * radius;
        cairo_arc(cr, x + std::cos(a) * d, y + std::sin(a) * d,
                  0.6, 0, 2.0 * M_PI);
        cairo_fill(cr);
    }

    cairo_destroy(cr);
    cairo_surface_flush(app->surface);
}

/* The Paintbrush colour eraser: replace one colour with the other. */
static void paint_color_eraser(App *app, double x, double y,
                               guint32 from, guint32 to)
{
    const int w = surface_w(app), h = surface_h(app);
    const int s = std::max(4, line_size(app) * 2);
    const int cx = (int)x, cy = (int)y;

    const guint32 want = 0xff000000u | (from & 0x00ffffffu);
    const guint32 repl = 0xff000000u | (to & 0x00ffffffu);

    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    for (int yy = cy - s / 2; yy <= cy + s / 2; yy++) {
        if (yy < 0 || yy >= h)
            continue;
        for (int xx = cx - s / 2; xx <= cx + s / 2; xx++) {
            if (xx < 0 || xx >= w)
                continue;
            if ((pix[(size_t)yy * row + xx] | 0xff000000u) == want)
                pix[(size_t)yy * row + xx] = repl;
        }
    }
    pixels_done(app);
}

static void paint_shape(App *app, Tool tool,
                        double x0, double y0, double x1, double y1)
{
    cairo_t *cr = cairo_create(app->surface);
    const guint32 outline = current_color(app);
    const guint32 fill = other_color(app);

    shape_path(cr, tool, x0, y0, x1, y1);

    if (tool_is_filled(tool)) {
        set_source_rgb32(cr, fill);
        cairo_fill_preserve(cr);
    }

    stroke_setup(app, cr, outline);
    cairo_stroke(cr);
    cairo_destroy(cr);
    cairo_surface_flush(app->surface);
}

/* Lay the curve down as a cairo path: one cubic segment per pair of
   anchors. Anchors whose handles sit on the anchor give straight segments. */
static void curve_build_path(cairo_t *cr,
                             const std::vector<App::CurveNode> &nodes,
                             bool rubber, double mx, double my)
{
    if (nodes.empty())
        return;

    cairo_move_to(cr, nodes[0].x, nodes[0].y);
    for (size_t i = 1; i < nodes.size(); i++) {
        const App::CurveNode &a = nodes[i - 1];
        const App::CurveNode &b = nodes[i];
        cairo_curve_to(cr, a.ox, a.oy, b.ix, b.iy, b.x, b.y);
    }

    if (rubber) {
        const App::CurveNode &a = nodes.back();
        cairo_curve_to(cr, a.ox, a.oy, mx, my, mx, my);
    }
}

static void paint_curve(App *app, const std::vector<App::CurveNode> &nodes,
                        guint32 color)
{
    if (nodes.size() < 2)
        return;

    cairo_t *cr = cairo_create(app->surface);

    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, (double)line_size(app));
    set_source_rgb32(cr, color);

    curve_build_path(cr, nodes, false, 0, 0);
    cairo_stroke(cr);

    cairo_destroy(cr);
    cairo_surface_flush(app->surface);
}

static void paint_polygon(App *app, const std::vector<Point> &pts,
                          guint32 outline, guint32 fill, bool filled)
{
    if (pts.size() < 2)
        return;

    cairo_t *cr = cairo_create(app->surface);

    cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
    cairo_move_to(cr, pts[0].x, pts[0].y);
    for (size_t i = 1; i < pts.size(); i++)
        cairo_line_to(cr, pts[i].x, pts[i].y);
    cairo_close_path(cr);

    if (filled) {
        set_source_rgb32(cr, fill);
        cairo_fill_preserve(cr);
    }

    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    cairo_set_line_width(cr, (double)line_size(app));
    set_source_rgb32(cr, outline);
    cairo_stroke(cr);

    cairo_destroy(cr);
    cairo_surface_flush(app->surface);
}

static void draw_text_at(App *app, double x, double y,
                         const char *text, guint32 color)
{
    cairo_t *cr = cairo_create(app->surface);

    cairo_select_font_face(cr, app->font_family.c_str(),
                           app->font_italic ? CAIRO_FONT_SLANT_ITALIC
                                            : CAIRO_FONT_SLANT_NORMAL,
                           app->font_bold ? CAIRO_FONT_WEIGHT_BOLD
                                          : CAIRO_FONT_WEIGHT_NORMAL);
    cairo_set_font_size(cr, app->font_size);
    cairo_move_to(cr, x, y);
    set_source_rgb32(cr, color);
    cairo_show_text(cr, text);

    cairo_destroy(cr);
    cairo_surface_flush(app->surface);
}

/* Scanline flood fill straight into the image surface. */
static void flood_fill(App *app, int px, int py, guint32 color)
{
    const int w = surface_w(app);
    const int h = surface_h(app);
    if (px < 0 || py < 0 || px >= w || py >= h)
        return;

    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    const guint32 target = pix[(size_t)py * row + px];
    const guint32 fill = 0xff000000u | (color & 0x00ffffffu);
    if (target == fill)
        return;

    std::vector<int> stack;
    stack.reserve(1024);
    stack.push_back(px);
    stack.push_back(py);

    while (!stack.empty()) {
        const int y = stack.back(); stack.pop_back();
        const int x = stack.back(); stack.pop_back();

        if (x < 0 || y < 0 || x >= w || y >= h)
            continue;
        if (pix[(size_t)y * row + x] != target)
            continue;

        int lx = x;
        while (lx > 0 && pix[(size_t)y * row + (lx - 1)] == target)
            lx--;
        int rx = x;
        while (rx < w - 1 && pix[(size_t)y * row + (rx + 1)] == target)
            rx++;

        for (int i = lx; i <= rx; i++)
            pix[(size_t)y * row + i] = fill;

        for (int dy = -1; dy <= 1; dy += 2) {
            const int ny = y + dy;
            if (ny < 0 || ny >= h)
                continue;
            bool in_run = false;
            for (int i = lx; i <= rx; i++) {
                if (pix[(size_t)ny * row + i] == target) {
                    if (!in_run) {
                        stack.push_back(i);
                        stack.push_back(ny);
                        in_run = true;
                    }
                } else {
                    in_run = false;
                }
            }
        }
    }

    pixels_done(app);
}

/* ------------------------------------------------------------------ *\
 * Cut-out operations: flip and invert work on the selection if there is
 * one, otherwise on the whole picture (the Paintbrush "Pick" menu).
\* ------------------------------------------------------------------ */

static void op_flip(App *app, bool horizontal)
{
    const int w = surface_w(app), h = surface_h(app);
    const bool has_sel = app->sel_on;
    const int bx = has_sel ? app->sx : 0;
    const int by = has_sel ? app->sy : 0;
    const int bw = has_sel ? app->sw : w;
    const int bh = has_sel ? app->sh : h;
    if (bw < 2 || bh < 1)
        return;

    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    std::vector<guint32> tmp((size_t)bw * bh, 0);
    std::vector<unsigned char> tmask((size_t)bw * bh, 0);
    const guint32 bg = 0xff000000u | (app->bg & 0x00ffffffu);

    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            const int cx = bx + x, cy = by + y;
            if (cx < 0 || cy < 0 || cx >= w || cy >= h)
                continue;
            if (has_sel && !app->mask[(size_t)cy * w + cx])
                continue;
            tmask[(size_t)y * bw + x] = 1;
            tmp[(size_t)y * bw + x] = pix[(size_t)cy * row + cx];
            pix[(size_t)cy * row + cx] = bg;
        }
    }

    for (int y = 0; y < bh; y++) {
        for (int x = 0; x < bw; x++) {
            if (!tmask[(size_t)y * bw + x])
                continue;
            const int nx = horizontal ? bw - 1 - x : x;
            const int ny = horizontal ? y : bh - 1 - y;
            const int cx = bx + nx, cy = by + ny;
            if (cx < 0 || cy < 0 || cx >= w || cy >= h)
                continue;
            pix[(size_t)cy * row + cx] = tmp[(size_t)y * bw + x];
        }
    }
    pixels_done(app);

    if (has_sel) {
        std::vector<unsigned char> m((size_t)bw * bh, 0);
        for (int y = 0; y < bh; y++)
            for (int x = 0; x < bw; x++) {
                const int nx = horizontal ? bw - 1 - x : x;
                const int ny = horizontal ? y : bh - 1 - y;
                m[(size_t)ny * bw + nx] = tmask[(size_t)y * bw + x];
            }
        sel_clear(app);
        app->mask.assign((size_t)w * h, 0);
        for (int y = 0; y < bh; y++)
            for (int x = 0; x < bw; x++)
                if (m[(size_t)y * bw + x])
                    app->mask[(size_t)(by + y) * w + (bx + x)] = 1;
        sel_bounds_recalc(app);
    }
}

static void op_invert(App *app)
{
    const int w = surface_w(app), h = surface_h(app);
    const bool has_sel = app->sel_on;

    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            if (has_sel && !app->mask[(size_t)y * w + x])
                continue;
            guint32 p = pix[(size_t)y * row + x];
            if ((p >> 24) == 0)
                continue;
            pix[(size_t)y * row + x] = p ^ 0x00ffffffu;
        }
    }
    pixels_done(app);
}

/* Image attributes: resize with nearest neighbour, like Paintbrush. */
static void op_resize(App *app, int w, int h)
{
    if (w < 1 || h < 1)
        return;

    const int ow = surface_w(app), oh = surface_h(app);
    cairo_surface_t *dst = cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
    cairo_t *cr = cairo_create(dst);

    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_paint(cr);
    cairo_save(cr);
    cairo_scale(cr, (double)w / ow, (double)h / oh);
    cairo_set_source_surface(cr, app->surface, 0, 0);
    cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
    cairo_paint(cr);
    cairo_restore(cr);
    cairo_destroy(cr);
    cairo_surface_flush(dst);

    if (app->surface)
        cairo_surface_destroy(app->surface);
    app->surface = dst;

    sel_drop_float(app);
    sel_clear(app);

    update_size_request(app);
    update_status(app);
}

/* ------------------------------------------------------------------ *\
 * Canvas widget
\* ------------------------------------------------------------------ */

static void draw_cut_marquee(App *app, cairo_t *cr)
{
    if (!app->sel_on)
        return;

    const double z = app->zoom;
    const double x = app->sx * z, y = app->sy * z;
    const double w = app->sw * z, h = app->sh * z;
    const double dash[2] = { 4.0, 4.0 };

    cairo_save(cr);
    cairo_set_line_width(cr, 1.0);
    cairo_set_dash(cr, dash, 2, 0.0);
    cairo_set_source_rgb(cr, 0, 0, 0);
    cairo_rectangle(cr, x + 0.5, y + 0.5, w, h);
    cairo_stroke(cr);
    cairo_set_dash(cr, dash, 2, 4.0);
    cairo_set_source_rgb(cr, 1, 1, 1);
    cairo_rectangle(cr, x + 0.5, y + 0.5, w, h);
    cairo_stroke(cr);
    cairo_restore(cr);
}

static gboolean on_draw(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    App *app = static_cast<App *>(data);
    (void)widget;

    cairo_set_source_rgb(cr, 0.22, 0.23, 0.25);
    cairo_paint(cr);

    cairo_save(cr);
    cairo_scale(cr, app->zoom, app->zoom);
    cairo_set_source_surface(cr, app->surface, 0, 0);
    /* From 100 % up every image pixel must cover a whole block of screen
       pixels: nearest neighbour keeps the picture and the pixel grid sharp.
       Below 100 % the picture is squeezed, so smooth it instead of dropping
       rows and columns. */
    cairo_pattern_set_filter(cairo_get_source(cr),
                             app->zoom >= 1.0 ? CAIRO_FILTER_NEAREST
                                              : CAIRO_FILTER_GOOD);
    cairo_paint(cr);

    /* Live preview of the shape being dragged. */
    if (app->drawing && app->tool >= TOOL_LINE && app->tool <= TOOL_FPOLYGON &&
        app->tool != TOOL_POLYGON && app->tool != TOOL_FPOLYGON &&
        app->tool != TOOL_CURVE) {
        cairo_save(cr);
        cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
        cairo_rectangle(cr, 0, 0, surface_w(app), surface_h(app));
        cairo_clip(cr);
        shape_path(cr, app->tool, app->start_x, app->start_y,
                   app->cur_x, app->cur_y);
        if (tool_is_filled(app->tool)) {
            set_source_rgb32(cr, other_color(app));
            cairo_fill_preserve(cr);
        }
        stroke_setup(app, cr, current_color(app));
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    /* Curve being built: the path, its anchors and their handles. All of
       them can still be grabbed and dragged until the path is stamped. */
    if (app->tool == TOOL_CURVE && app->curve_on && !app->curve.empty()) {
        const double px = 1.0 / app->zoom;   /* one screen pixel */
        const double k = 3.0 * px;           /* half a grip */

        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, surface_w(app), surface_h(app));
        cairo_clip(cr);
        cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);

        cairo_set_line_width(cr, (double)line_size(app));
        set_source_rgb32(cr, app->curve_color);
        curve_build_path(cr, app->curve,
                         app->curve_mouse && app->curve_drag < 0,
                         app->curve_mx, app->curve_my);
        cairo_stroke(cr);

        cairo_set_line_width(cr, px);
        for (size_t i = 0; i < app->curve.size(); i++) {
            const App::CurveNode &n = app->curve[i];
            const double grips[2][2] = { { n.ix, n.iy }, { n.ox, n.oy } };

            cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.6);
            cairo_move_to(cr, n.x, n.y);
            cairo_line_to(cr, n.ix, n.iy);
            cairo_move_to(cr, n.x, n.y);
            cairo_line_to(cr, n.ox, n.oy);
            cairo_stroke(cr);

            for (int g = 0; g < 2; g++) {
                if (grips[g][0] == n.x && grips[g][1] == n.y)
                    continue;       /* handle not pulled out yet */
                cairo_rectangle(cr, grips[g][0] - k, grips[g][1] - k,
                                2 * k, 2 * k);
                cairo_set_source_rgb(cr, 1, 1, 1);
                cairo_fill_preserve(cr);
                cairo_set_source_rgb(cr, 0, 0, 0);
                cairo_stroke(cr);
            }

            cairo_rectangle(cr, n.x - k, n.y - k, 2 * k, 2 * k);
            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_fill_preserve(cr);
            cairo_set_source_rgb(cr, 0, 0, 0);
            cairo_stroke(cr);
        }
        cairo_restore(cr);
    }

    /* Polygon preview. */
    if (app->poly_on && !app->poly.empty()) {
        cairo_save(cr);
        cairo_set_antialias(cr, CAIRO_ANTIALIAS_NONE);
        cairo_set_line_width(cr, (double)line_size(app));
        cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
        cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
        set_source_rgb32(cr, app->poly_color);
        cairo_move_to(cr, app->poly[0].x, app->poly[0].y);
        for (size_t i = 1; i < app->poly.size(); i++)
            cairo_line_to(cr, app->poly[i].x, app->poly[i].y);
        cairo_line_to(cr, app->cur_x, app->cur_y);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    /* Scissors path while it is being drawn. */
    if (app->marching && app->march.size() > 1) {
        cairo_save(cr);
        cairo_set_line_width(cr, 1.0);
        cairo_set_dash(cr, (const double[]){ 4.0, 4.0 }, 2, 0.0);
        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_move_to(cr, app->march[0].x, app->march[0].y);
        for (size_t i = 1; i < app->march.size(); i++)
            cairo_line_to(cr, app->march[i].x, app->march[i].y);
        cairo_stroke(cr);
        cairo_restore(cr);
    }
    cairo_restore(cr);

    /* A lifted cut-out floats above the picture. */
    if (app->float_on) {
        cairo_save(cr);
        cairo_rectangle(cr, 0, 0, surface_w(app) * app->zoom,
                        surface_h(app) * app->zoom);
        cairo_clip(cr);
        cairo_scale(cr, app->zoom, app->zoom);
        cairo_set_source_surface(cr, app->float_surf, app->float_x, app->float_y);
        cairo_pattern_set_filter(cairo_get_source(cr),
                                 app->zoom >= 1.0 ? CAIRO_FILTER_NEAREST
                                                  : CAIRO_FILTER_GOOD);
        cairo_paint(cr);
        cairo_restore(cr);
    }

    draw_cut_marquee(app, cr);

    /* Pixel grid, shown when zoomed in. */
    const int zp = (int)std::lround(app->zoom);
    if (app->show_grid && zp >= 4) {
        const int w = surface_w(app) * zp;
        const int h = surface_h(app) * zp;

        cairo_set_line_width(cr, 1.0);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.16);
        for (int x = zp; x < w; x += zp) {
            cairo_move_to(cr, x + 0.5, 0);
            cairo_line_to(cr, x + 0.5, h);
        }
        for (int y = zp; y < h; y += zp) {
            cairo_move_to(cr, 0, y + 0.5);
            cairo_line_to(cr, w, y + 0.5);
        }
        cairo_stroke(cr);
    }

    /* Outline of the nib under the pointer, so its size is visible. */
    const double cd = cursor_diameter(app);
    if (app->hover_on && !app->panning && cd > 0.0) {
        const double dash[2] = { 3.0, 3.0 };
        const double r = cd / 2.0;

        cairo_save(cr);
        cairo_set_line_width(cr, 1.0);
        cairo_set_dash(cr, dash, 2, 0.0);
        cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.85);
        cairo_arc(cr, app->hover_x, app->hover_y, r, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_set_dash(cr, dash, 2, 3.0);
        cairo_set_source_rgba(cr, 1.0, 1.0, 1.0, 0.9);
        cairo_arc(cr, app->hover_x, app->hover_y, r, 0, 2 * M_PI);
        cairo_stroke(cr);
        cairo_restore(cr);
    }

    return TRUE;
}

static void canvas_coords(App *app, double ex, double ey, double *cx, double *cy)
{
    *cx = ex / app->zoom;
    *cy = ey / app->zoom;
}

/* ------------------------------------------------------------------ *\
 * Events
\* ------------------------------------------------------------------ */

static void do_text_tool(App *app, double x, double y)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Text", GTK_WINDOW(app->window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Draw", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);

    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), "");
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_box_pack_start(GTK_BOX(box), entry, FALSE, FALSE, 0);

    GtkWidget *font_btn = gtk_font_button_new();
    gtk_font_button_set_use_font(GTK_FONT_BUTTON(font_btn), TRUE);
    gtk_font_button_set_use_size(GTK_FONT_BUTTON(font_btn), TRUE);
    char *current = g_strdup_printf("%s %s %s %g",
                                   app->font_family.c_str(),
                                   app->font_bold ? "Bold" : "Regular",
                                   app->font_italic ? "Italic" : "",
                                   app->font_size);
    gtk_font_chooser_set_font(GTK_FONT_CHOOSER(font_btn), current);
    g_free(current);
    gtk_box_pack_start(GTK_BOX(box), font_btn, FALSE, FALSE, 8);

    gtk_widget_show_all(dialog);
    gtk_widget_grab_focus(entry);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        const char *txt = gtk_entry_get_text(GTK_ENTRY(entry));
        char *font = gtk_font_chooser_get_font(GTK_FONT_CHOOSER(font_btn));

        if (font) {
            PangoFontDescription *desc =
                pango_font_description_from_string(font);
            const char *fam = pango_font_description_get_family(desc);
            if (fam)
                app->font_family = fam;
            if (pango_font_description_get_size(desc) > 0)
                app->font_size =
                    pango_font_description_get_size(desc) / (double)PANGO_SCALE;
            app->font_bold =
                pango_font_description_get_weight(desc) >= PANGO_WEIGHT_BOLD;
            app->font_italic =
                pango_font_description_get_style(desc) != PANGO_STYLE_NORMAL;
            pango_font_description_free(desc);
            g_free(font);
        }

        if (txt && *txt) {
            sel_commit(app);
            push_undo(app);
            clear_redo(app);
            draw_text_at(app, x, y, txt, current_color(app));
            redraw(app);
        }
    }

    gtk_widget_destroy(dialog);
}

static void finish_polygon(App *app)
{
    if (app->poly.size() >= 2)
        paint_polygon(app, app->poly, app->poly_color, app->bg, app->poly_filled);

    app->poly_on = false;
    app->poly.clear();
    app->drawing = false;
    redraw(app);
    update_status(app);
}

static void curve_reset(App *app)
{
    app->curve_on = false;
    app->curve.clear();
    app->curve_drag = -1;
    app->curve_mouse = false;
    app->drawing = false;
}

/* Stamp the curve that is being built onto the picture. */
static void finish_curve(App *app)
{
    if (app->curve.size() >= 2) {
        push_undo(app);
        clear_redo(app);
        paint_curve(app, app->curve, app->curve_color);
    }

    curve_reset(app);
    redraw(app);
    update_status(app);
}

static gboolean on_button_press(GtkWidget *widget, GdkEventButton *ev, gpointer data)
{
    App *app = static_cast<App *>(data);
    (void)widget;

    double x, y;
    canvas_coords(app, ev->x, ev->y, &x, &y);

    if (ev->type == GDK_2BUTTON_PRESS) {
        if (app->poly_on)
            finish_polygon(app);
        else if (app->curve_on)
            finish_curve(app);
        return TRUE;
    }

    if (ev->type != GDK_BUTTON_PRESS)
        return FALSE;

    app->hover_on = true;
    app->hover_x = ev->x;
    app->hover_y = ev->y;

    /* Middle button, or Space with the left button, drags the picture. */
    if (ev->button == GDK_BUTTON_MIDDLE ||
        (ev->button == GDK_BUTTON_PRIMARY && app->space_down)) {
        app->panning = true;
        app->pan_root_x = ev->x_root;
        app->pan_root_y = ev->y_root;
        GdkWindow *win = gtk_widget_get_window(app->darea);
        if (win) {
            GdkCursor *cur = gdk_cursor_new_for_display(
                                 gdk_display_get_default(), GDK_FLEUR);
            gdk_window_set_cursor(win, cur);
            g_object_unref(cur);
        }
        return TRUE;
    }

    if (ev->button != GDK_BUTTON_PRIMARY && ev->button != GDK_BUTTON_SECONDARY)
        return FALSE;

    app->using_bg = (ev->button == GDK_BUTTON_SECONDARY);
    const guint32 color = current_color(app);

    app->start_x = app->cur_x = app->last_x = x;
    app->start_y = app->cur_y = app->last_y = y;

    /* A floating cut-out is dropped as soon as you click away from it. */
    bool just_committed = false;
    if (app->float_on && app->float_moving) {
        const double fx = app->float_x, fy = app->float_y;
        const bool inside = x >= fx && y >= fy &&
                            x < fx + app->float_w && y < fy + app->float_h;
        if (inside) {
            app->grab_dx = x - fx;
            app->grab_dy = y - fy;
            redraw(app);
            return TRUE;
        }
        sel_commit(app);
        just_committed = true;
    }

    switch (app->tool) {
    case TOOL_SCISSORS:
        sel_commit(app);
        sel_clear(app);
        app->marching = true;
        app->march.clear();
        app->march.push_back({ x, y });
        redraw(app);
        return TRUE;

    case TOOL_SELECT:
        if (!just_committed && app->sel_on && sel_test(app, (int)x, (int)y)) {
            sel_lift(app);
            app->grab_dx = x - app->float_x;
            app->grab_dy = y - app->float_y;
            redraw(app);
            return TRUE;
        }
        sel_commit(app);
        sel_clear(app);
        app->drawing = true;
        redraw(app);
        return TRUE;

    case TOOL_FILL:
        sel_commit(app);
        push_undo(app);
        clear_redo(app);
        flood_fill(app, (int)x, (int)y, color);
        redraw(app);
        update_status(app);
        return TRUE;

    case TOOL_TEXT:
        do_text_tool(app, x, y);
        update_status(app);
        return TRUE;

    case TOOL_COLOR_ERASER:
        sel_commit(app);
        push_undo(app);
        clear_redo(app);
        app->drawing = true;
        paint_color_eraser(app, x, y, app->using_bg ? app->bg : app->fg,
                           app->using_bg ? app->fg : app->bg);
        redraw(app);
        return TRUE;

    case TOOL_CURVE: {
        sel_commit(app);
        const double reach = 7.0 / app->zoom;   /* grip size on screen */

        if (!app->curve_on) {
            App::CurveNode start = { x, y, x, y, x, y };
            app->curve.clear();
            app->curve.push_back(start);
            app->curve_on = true;
            app->curve_color = color;
            app->curve_drag = 0;
            app->curve_part = 2;    /* pulling sets the first handle */
            app->curve_mouse = false;
            app->drawing = true;
            redraw(app);
            update_status(app);
            return TRUE;
        }

        /* A grip under the pointer wins: dragging it bends the curve after
           the points were placed. */
        int node = -1, part = 0;
        for (size_t i = 0; i < app->curve.size() && node < 0; i++) {
            const App::CurveNode &n = app->curve[i];
            if (std::hypot(n.x - x, n.y - y) <= reach) {
                node = (int)i;
                part = 0;
            }
        }
        for (size_t i = 0; i < app->curve.size() && node < 0; i++) {
            const App::CurveNode &n = app->curve[i];
            if (std::hypot(n.ox - x, n.oy - y) <= reach) {
                node = (int)i;
                part = 2;
            } else if (std::hypot(n.ix - x, n.iy - y) <= reach) {
                node = (int)i;
                part = 1;
            }
        }

        if (node < 0) {
            const App::CurveNode &last = app->curve.back();
            if (std::hypot(last.x - x, last.y - y) > 2.0 / app->zoom) {
                App::CurveNode fresh = { x, y, x, y, x, y };
                app->curve.push_back(fresh);
            }
            node = (int)app->curve.size() - 1;
            part = 2;
        }

        app->curve_drag = node;
        app->curve_part = part;
        app->curve_mouse = false;
        app->drawing = true;
        redraw(app);
        update_status(app);
        return TRUE;
    }

    case TOOL_POLYGON:
    case TOOL_FPOLYGON:
        sel_commit(app);
        if (!app->poly_on) {
            push_undo(app);
            clear_redo(app);
            app->poly_on = true;
            app->poly.clear();
            app->poly_color = color;
            app->poly_filled = (app->tool == TOOL_FPOLYGON);
        }
        app->poly.push_back({ x, y });
        app->drawing = true;
        redraw(app);
        update_status(app);
        return TRUE;

    default:
        break;
    }

    sel_commit(app);
    push_undo(app);
    clear_redo(app);
    app->drawing = true;

    if (app->tool == TOOL_BRUSH || app->tool == TOOL_ERASER)
        paint_stroke(app, x, y, x, y,
                     app->tool == TOOL_ERASER ? app->bg : color);
    else if (app->tool == TOOL_AIRBRUSH)
        paint_airbrush(app, x, y, color);

    redraw(app);
    update_status(app);
    return TRUE;
}

static gboolean on_motion(GtkWidget *widget, GdkEventMotion *ev, gpointer data)
{
    App *app = static_cast<App *>(data);
    (void)widget;

    double x, y;
    canvas_coords(app, ev->x, ev->y, &x, &y);
    app->last_x = x;
    app->last_y = y;
    app->hover_on = true;
    app->hover_x = ev->x;
    app->hover_y = ev->y;

    if (app->panning) {
        GtkAdjustment *ha = gtk_scrolled_window_get_hadjustment(
                                 GTK_SCROLLED_WINDOW(app->scrolled));
        GtkAdjustment *va = gtk_scrolled_window_get_vadjustment(
                                 GTK_SCROLLED_WINDOW(app->scrolled));
        gtk_adjustment_set_value(ha, clamp_adjustment(ha,
            gtk_adjustment_get_value(ha) - (ev->x_root - app->pan_root_x)));
        gtk_adjustment_set_value(va, clamp_adjustment(va,
            gtk_adjustment_get_value(va) - (ev->y_root - app->pan_root_y)));
        app->pan_root_x = ev->x_root;
        app->pan_root_y = ev->y_root;
        update_status(app);
        return TRUE;
    }

    if (app->float_moving) {
        app->float_x = x - app->grab_dx;
        app->float_y = y - app->grab_dy;
        redraw(app);
        update_status(app);
        return TRUE;
    }

    if (app->marching) {
        const Point last = app->march.back();
        if (std::fabs(last.x - x) + std::fabs(last.y - y) >= 1.0)
            app->march.push_back({ x, y });
        redraw(app);
        update_status(app);
        return TRUE;
    }

    if (!app->drawing) {
        update_status(app);
        redraw(app);
        return TRUE;
    }

    switch (app->tool) {
    case TOOL_BRUSH:
    case TOOL_ERASER:
        paint_stroke(app, app->cur_x, app->cur_y, x, y,
                     app->tool == TOOL_ERASER ? app->bg
                                              : (app->using_bg ? app->bg : app->fg));
        break;
    case TOOL_AIRBRUSH:
        paint_airbrush(app, x, y, app->using_bg ? app->bg : app->fg);
        break;
    case TOOL_COLOR_ERASER:
        paint_color_eraser(app, x, y, app->using_bg ? app->bg : app->fg,
                           app->using_bg ? app->fg : app->bg);
        break;
    case TOOL_SELECT:
        app->cur_x = x;
        app->cur_y = y;
        break;
    case TOOL_CURVE:
        app->curve_mx = x;
        app->curve_my = y;
        app->curve_mouse = true;
        if (app->curve_drag >= 0 &&
            app->curve_drag < (int)app->curve.size()) {
            App::CurveNode &n = app->curve[(size_t)app->curve_drag];
            const bool corner = (ev->state & GDK_SHIFT_MASK) != 0;

            if (app->curve_part == 0) {
                /* the anchor carries its handles along */
                const double dx = x - n.x, dy = y - n.y;
                n.x = x;
                n.y = y;
                n.ix += dx;
                n.iy += dy;
                n.ox += dx;
                n.oy += dy;
            } else if (app->curve_part == 2) {
                n.ox = x;
                n.oy = y;
                if (!corner) {      /* opposite handle mirrors: smooth bend */
                    n.ix = 2 * n.x - x;
                    n.iy = 2 * n.y - y;
                }
            } else {
                n.ix = x;
                n.iy = y;
                if (!corner) {
                    n.ox = 2 * n.x - x;
                    n.oy = 2 * n.y - y;
                }
            }
        }
        break;
    default:
        app->cur_x = x;
        app->cur_y = y;
        break;
    }

    app->cur_x = x;
    app->cur_y = y;
    redraw(app);
    update_status(app);
    return TRUE;
}

static gboolean on_button_release(GtkWidget *widget, GdkEventButton *ev, gpointer data)
{
    App *app = static_cast<App *>(data);
    (void)widget;

    if (app->panning) {
        app->panning = false;
        update_cursor(app);
        return TRUE;
    }

    if (ev->button != GDK_BUTTON_PRIMARY && ev->button != GDK_BUTTON_SECONDARY)
        return FALSE;

    canvas_coords(app, ev->x, ev->y, &app->cur_x, &app->cur_y);
    app->last_x = app->cur_x;
    app->last_y = app->cur_y;

    if (app->float_moving) {
        app->float_moving = false;
        sel_commit(app);
        update_status(app);
        return TRUE;
    }

    if (app->marching) {
        app->marching = false;
        sel_set_scissors(app, app->march);
        app->march.clear();
        redraw(app);
        update_status(app);
        return TRUE;
    }

    if (!app->drawing) {
        update_status(app);
        return TRUE;
    }

    switch (app->tool) {
    case TOOL_SELECT: {
        const int x0 = (int)std::lround(app->start_x);
        const int y0 = (int)std::lround(app->start_y);
        const int x1 = (int)std::lround(app->cur_x);
        const int y1 = (int)std::lround(app->cur_y);
        if (x0 != x1 && y0 != y1)
            sel_set_rect(app, x0, y0, x1 - x0, y1 - y0);
        app->drawing = false;
        break;
    }
    case TOOL_LINE:
    case TOOL_RECT:
    case TOOL_FRECT:
    case TOOL_RRECT:
    case TOOL_FRRECT:
    case TOOL_ELLIPSE:
    case TOOL_FELLIPSE:
        paint_shape(app, app->tool, app->start_x, app->start_y,
                    app->cur_x, app->cur_y);
        app->drawing = false;
        break;

    case TOOL_CURVE:
        /* the path stays live for more anchors or bends until Enter */
        app->curve_drag = -1;
        app->drawing = false;
        break;

    case TOOL_POLYGON:
    case TOOL_FPOLYGON:
        /* keep collecting corners; double-click or Enter closes */
        break;

    default:
        app->drawing = false;
        break;
    }

    redraw(app);
    update_status(app);
    return TRUE;
}

static gboolean on_leave(GtkWidget *widget, GdkEventCrossing *ev, gpointer data)
{
    App *app = static_cast<App *>(data);
    (void)widget; (void)ev;
    app->hover_on = false;
    app->hover_x = app->hover_y = 0;
    if (!app->drawing && !app->float_moving) {
        app->last_x = app->last_y = -1.0;
        update_status(app);
    }
    redraw(app);
    return FALSE;
}

static gboolean on_scroll(GtkWidget *widget, GdkEventScroll *ev, gpointer data)
{
    (void)widget;
    App *app = static_cast<App *>(data);

    if (!(ev->state & GDK_CONTROL_MASK))
        return FALSE;           /* a plain wheel scrolls the window */

    double zoom = app->zoom;
    if (ev->direction == GDK_SCROLL_UP || ev->direction == GDK_SCROLL_LEFT)
        zoom = zoom_clamped(app->zoom * 2);
    else if (ev->direction == GDK_SCROLL_DOWN || ev->direction == GDK_SCROLL_RIGHT)
        zoom = zoom_clamped(app->zoom / 2);
    else
        return FALSE;

    /* Keep the pixel under the pointer still while zooming. */
    zoom_apply(app, zoom, ev->x, ev->y);
    return TRUE;
}

/* ------------------------------------------------------------------ *\
 * Commands
\* ------------------------------------------------------------------ */

static void msg_error(App *app, const char *fmt, ...)
{
    va_list ap;
    char *text;

    va_start(ap, fmt);
    text = g_strdup_vprintf(fmt, ap);
    va_end(ap);

    GtkWidget *d = gtk_message_dialog_new(GTK_WINDOW(app->window),
                                          GTK_DIALOG_MODAL,
                                          GTK_MESSAGE_ERROR,
                                          GTK_BUTTONS_CLOSE,
                                          "%s", text);
    gtk_dialog_run(GTK_DIALOG(d));
    gtk_widget_destroy(d);
    g_free(text);
}

static void update_title(App *app)
{
    const char *name = app->filename.empty() ? "untitled" : app->filename.c_str();
    const char *base = strrchr(name, '/');
    base = base ? base + 1 : name;

    const char *bs = strrchr(base, '\\');
    if (bs)
        base = bs + 1;

    char *title = g_strdup_printf("%s — %s", base, APP_TITLE);
    gtk_window_set_title(GTK_WINDOW(app->window), title);
    g_free(title);
}

static void cmd_new(App *app)
{
    sel_commit(app);
    push_undo(app);
    clear_redo(app);

    cairo_surface_t *fresh = surface_new(surface_w(app), surface_h(app));
    set_canvas(app, fresh);
    cairo_surface_destroy(fresh);

    sel_clear(app);
    sel_drop_float(app);
    app->poly_on = false;
    app->poly.clear();
    curve_reset(app);
    app->filename.clear();
    update_title(app);
    redraw(app);
}

static void cmd_undo(App *app)
{
    if (app->undo.empty())
        return;

    sel_cancel_float(app);
    sel_clear(app);

    app->redo.push_back(surface_copy(app->surface));

    cairo_surface_t *prev = app->undo.back();
    app->undo.pop_back();
    set_canvas(app, prev);
    cairo_surface_destroy(prev);

    app->poly_on = false;
    app->poly.clear();
    app->drawing = false;
    redraw(app);
}

static void cmd_redo(App *app)
{
    if (app->redo.empty())
        return;

    sel_clear(app);
    app->undo.push_back(surface_copy(app->surface));

    cairo_surface_t *next = app->redo.back();
    app->redo.pop_back();
    set_canvas(app, next);
    cairo_surface_destroy(next);
    redraw(app);
}

static void cmd_clear_image(App *app)
{
    sel_commit(app);
    push_undo(app);
    clear_redo(app);
    surface_clear(app->surface);
    sel_clear(app);
    redraw(app);
    update_status(app);
}

/* gdk-pixbuf can read BMP but not write it, so the classic Paintbrush
 * format gets a small writer of its own: 24-bit, bottom-up, padded rows. */
static bool write_bmp(cairo_surface_t *surface, const char *path)
{
    const int w = cairo_image_surface_get_width(surface);
    const int h = cairo_image_surface_get_height(surface);
    cairo_surface_flush(surface);

    const guint32 *pix = reinterpret_cast<const guint32 *>(
        cairo_image_surface_get_data(surface));
    const int row = cairo_image_surface_get_stride(surface) / 4;
    const int stride = (w * 3 + 3) & ~3;
    const guint32 datasize = (guint32)stride * h;

    FILE *f = fopen(path, "wb");
    if (!f)
        return false;

    unsigned char head[54] = { 0 };
    auto put16 = [](unsigned char *p, unsigned v) {
        p[0] = v & 0xff; p[1] = (v >> 8) & 0xff;
    };
    auto put32 = [](unsigned char *p, guint32 v) {
        p[0] = v & 0xff; p[1] = (v >> 8) & 0xff;
        p[2] = (v >> 16) & 0xff; p[3] = (v >> 24) & 0xff;
    };

    head[0] = 'B';
    head[1] = 'M';
    put32(head + 2, 54 + datasize);
    put32(head + 10, 54);
    put32(head + 14, 40);
    put32(head + 18, (guint32)w);
    put32(head + 22, (guint32)h);
    put16(head + 26, 1);
    put16(head + 28, 24);
    put32(head + 34, datasize);
    put32(head + 38, 2835);
    put32(head + 42, 2835);

    bool ok = fwrite(head, 1, sizeof head, f) == sizeof head;

    std::vector<unsigned char> line((size_t)stride, 0);
    for (int y = h - 1; ok && y >= 0; y--) {
        std::fill(line.begin(), line.end(), 0);
        for (int x = 0; x < w; x++) {
            const guint32 p = pix[(size_t)y * row + x];
            line[(size_t)x * 3 + 0] = p & 0xff;
            line[(size_t)x * 3 + 1] = (p >> 8) & 0xff;
            line[(size_t)x * 3 + 2] = (p >> 16) & 0xff;
        }
        ok = fwrite(line.data(), 1, line.size(), f) == line.size();
    }

    if (fclose(f) != 0)
        ok = false;
    return ok;
}

static void save_to(App *app, const char *path)
{
    const bool png = g_str_has_suffix(path, ".png") ||
                     g_str_has_suffix(path, ".PNG");
    GError *err = nullptr;
    gboolean ok = FALSE;

    if (png) {
        ok = cairo_surface_write_to_png(app->surface, path) == CAIRO_STATUS_SUCCESS;
    } else {
        ok = write_bmp(app->surface, path);
    }

    if (!ok) {
        msg_error(app, "Could not save “%s”%s%s", path,
                  err ? ":\n" : "", err ? err->message : "");
        if (err)
            g_error_free(err);
        return;
    }

    app->filename = path;
    update_title(app);
}

static void cmd_save_as(App *app)
{
    /* The native Windows save dialog, the same one the Image Viewer uses. */
    char *start_dir = app->filename.empty()
        ? nullptr : g_path_get_dirname(app->filename.c_str());
    char *suggested = app->filename.empty()
        ? g_strdup("untitled.bmp") : g_path_get_basename(app->filename.c_str());

    char *path = win_file_dialog_save(
        "Save As", suggested,
        "Windows bitmap (*.bmp)|*.bmp\n"
        "PNG image (*.png)|*.png",
        "bmp", start_dir);

    g_free(suggested);
    g_free(start_dir);

    if (!path)
        return;

    if (!g_str_has_suffix(path, ".bmp") && !g_str_has_suffix(path, ".png") &&
        !g_str_has_suffix(path, ".BMP") && !g_str_has_suffix(path, ".PNG")) {
        char *with_ext = g_strconcat(path, ".bmp", nullptr);
        g_free(path);
        path = with_ext;
    }

    save_to(app, path);
    g_free(path);
}

static void cmd_save(App *app)
{
    if (app->filename.empty()) {
        cmd_save_as(app);
        return;
    }
    save_to(app, app->filename.c_str());
}

static void cmd_open(App *app)
{
    /* The native Windows open dialog, the same one the Image Viewer uses. */
    char *path = win_file_dialog_open(
        "Open",
        "Pictures (*.bmp, *.png, *.gif, *.jpg)|"
        "*.bmp;*.png;*.gif;*.jpg;*.jpeg;*.tif;*.tiff;*.webp;*.ico;*.xpm\n"
        "All files|*.*",
        nullptr);

    if (path) {
        GError *err = nullptr;
        GdkPixbuf *pb = gdk_pixbuf_new_from_file(path, &err);

        if (!pb) {
            msg_error(app, "Could not open “%s”%s%s", path,
                      err ? ":\n" : "", err ? err->message : "");
            if (err)
                g_error_free(err);
        } else {
            const int w = gdk_pixbuf_get_width(pb);
            const int h = gdk_pixbuf_get_height(pb);

            cairo_surface_t *img =
                cairo_image_surface_create(CAIRO_FORMAT_ARGB32, w, h);
            cairo_t *cr = cairo_create(img);

            cairo_set_source_rgb(cr, 1, 1, 1);
            cairo_paint(cr);
            gdk_cairo_set_source_pixbuf(cr, pb, 0, 0);
            cairo_paint(cr);
            cairo_destroy(cr);
            cairo_surface_flush(img);
            g_object_unref(pb);

            sel_commit(app);
            sel_clear(app);
            push_undo(app);
            clear_redo(app);
            set_canvas(app, img);
            cairo_surface_destroy(img);

            app->filename = path;
            update_title(app);
            redraw(app);
        }
        g_free(path);
    }
}

static void cmd_quit(App *app)
{
    gtk_widget_destroy(app->window);
}

static void cmd_flip_h(App *app)
{
    sel_commit(app);
    push_undo(app);
    clear_redo(app);
    op_flip(app, true);
    redraw(app);
}

static void cmd_flip_v(App *app)
{
    sel_commit(app);
    push_undo(app);
    clear_redo(app);
    op_flip(app, false);
    redraw(app);
}

static void cmd_invert(App *app)
{
    sel_commit(app);
    push_undo(app);
    clear_redo(app);
    op_invert(app);
    redraw(app);
}

static void cmd_attributes(App *app)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons(
        "Image Attributes", GTK_WINDOW(app->window), GTK_DIALOG_MODAL,
        "Cancel", GTK_RESPONSE_CANCEL,
        "OK", GTK_RESPONSE_ACCEPT, nullptr);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

    GtkWidget *box = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    gtk_container_set_border_width(GTK_CONTAINER(box), 12);

    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 8);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 8);
    gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);

    GtkWidget *wl = gtk_label_new("Width");
    GtkWidget *hl = gtk_label_new("Height");
    gtk_widget_set_halign(wl, GTK_ALIGN_START);
    gtk_widget_set_halign(hl, GTK_ALIGN_START);

    GtkWidget *wspin = gtk_spin_button_new_with_range(1, 8000, 1);
    GtkWidget *hspin = gtk_spin_button_new_with_range(1, 8000, 1);
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(wspin), surface_w(app));
    gtk_spin_button_set_value(GTK_SPIN_BUTTON(hspin), surface_h(app));

    gtk_grid_attach(GTK_GRID(grid), wl, 0, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), wspin, 1, 0, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), hl, 0, 1, 1, 1);
    gtk_grid_attach(GTK_GRID(grid), hspin, 1, 1, 1, 1);

    GtkWidget *note = gtk_label_new("Pixels. The picture is scaled to fit.");
    gtk_style_context_add_class(gtk_widget_get_style_context(note), "dim-label");
    gtk_widget_set_halign(note, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), note, FALSE, FALSE, 0);

    gtk_widget_show_all(dialog);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_ACCEPT) {
        const int w = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(wspin));
        const int h = gtk_spin_button_get_value_as_int(GTK_SPIN_BUTTON(hspin));
        if (w != surface_w(app) || h != surface_h(app)) {
            sel_commit(app);
            push_undo(app);
            clear_redo(app);
            op_resize(app, w, h);
            redraw(app);
        }
    }

    gtk_widget_destroy(dialog);
}

static void cmd_zoom_in(App *app)
{
    zoom_at_view_center(app, app->zoom * 2);
}

static void cmd_zoom_out(App *app)
{
    zoom_at_view_center(app, app->zoom / 2);
}

static void cmd_zoom_reset(App *app)
{
    zoom_at_view_center(app, 1);
}

/* --- clipboard ------------------------------------------------------ */

static void clipboard_put(App *app)
{
    if (!app->sel_on)
        return;

    if (app->clip)
        cairo_surface_destroy(app->clip);
    app->clip = nullptr;
    app->clip_mask.clear();

    const int w = surface_w(app);
    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);

    cairo_surface_t *s = cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                                    app->sw, app->sh);
    cairo_surface_flush(s);
    guint32 *dpix = reinterpret_cast<guint32 *>(cairo_image_surface_get_data(s));
    const int drow = cairo_image_surface_get_stride(s) / 4;

    std::vector<unsigned char> m((size_t)app->sw * app->sh, 0);
    for (int y = 0; y < app->sh; y++)
        for (int x = 0; x < app->sw; x++) {
            const int cx = app->sx + x, cy = app->sy + y;
            if (cx < 0 || cy < 0 || cx >= w || cy >= surface_h(app))
                continue;
            if (!app->mask[(size_t)cy * w + cx])
                continue;
            m[(size_t)y * app->sw + x] = 1;
            dpix[(size_t)y * drow + x] = pix[(size_t)cy * row + cx];
        }
    cairo_surface_mark_dirty(s);

    app->clip = s;
    app->clip_mask = m;
    app->clip_w = app->sw;
    app->clip_h = app->sh;
}

static void cmd_copy(App *app)
{
    sel_commit(app);
    clipboard_put(app);
}

static void cmd_cut(App *app)
{
    sel_commit(app);
    if (!app->sel_on)
        return;

    clipboard_put(app);
    push_undo(app);
    clear_redo(app);

    const int w = surface_w(app);
    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);
    const guint32 hole = 0xff000000u | (app->bg & 0x00ffffffu);

    for (int y = app->sy; y < app->sy + app->sh; y++)
        for (int x = app->sx; x < app->sx + app->sw; x++) {
            if (x < 0 || y < 0 || x >= w || y >= surface_h(app))
                continue;
            if (app->mask[(size_t)y * w + x])
                pix[(size_t)y * row + x] = hole;
        }
    pixels_done(app);

    sel_clear(app);
    redraw(app);
}

static void cmd_paste(App *app)
{
    if (!app->clip)
        return;

    sel_commit(app);
    sel_clear(app);

    app->float_surf = surface_copy(app->clip);
    app->float_mask = app->clip_mask;
    app->float_w = app->clip_w;
    app->float_h = app->clip_h;
    app->float_x = 0;
    app->float_y = 0;
    app->float_ox = 0;
    app->float_oy = 0;
    app->float_on = true;
    app->float_moving = true;
    app->grab_dx = 0;
    app->grab_dy = 0;

    /* select the pasted cut-out so it can be dragged right away */
    app->sel_on = false;
    app->mask.assign((size_t)surface_w(app) * surface_h(app), 0);
    for (int y = 0; y < app->float_h; y++)
        for (int x = 0; x < app->float_w; x++)
            if (app->float_mask[(size_t)y * app->float_w + x] &&
                x < surface_w(app) && y < surface_h(app))
                app->mask[(size_t)y * surface_w(app) + x] = 1;
    app->sx = 0;
    app->sy = 0;
    app->sw = std::min(app->float_w, surface_w(app));
    app->sh = std::min(app->float_h, surface_h(app));
    app->sel_on = app->sw > 0 && app->sh > 0;

    redraw(app);
}

static void cmd_select_all(App *app)
{
    sel_commit(app);
    sel_set_rect(app, 0, 0, surface_w(app), surface_h(app));
    redraw(app);
}

static void cmd_clear_selection(App *app)
{
    if (!app->sel_on) {
        cmd_clear_image(app);
        return;
    }

    push_undo(app);
    clear_redo(app);

    const int w = surface_w(app);
    guint32 *pix;
    int row;
    canvas_pixels(app, &pix, &row);
    const guint32 hole = 0xff000000u | (app->bg & 0x00ffffffu);

    for (int y = app->sy; y < app->sy + app->sh; y++)
        for (int x = app->sx; x < app->sx + app->sw; x++) {
            if (x < 0 || y < 0 || x >= w || y >= surface_h(app))
                continue;
            if (app->mask[(size_t)y * w + x])
                pix[(size_t)y * row + x] = hole;
        }
    pixels_done(app);
    redraw(app);
}

/* ------------------------------------------------------------------ *\
 * Signals
\* ------------------------------------------------------------------ */

static void refresh_color_swatches(App *app)
{
    if (app->fg_swatch) {
        g_object_set_data(G_OBJECT(app->fg_swatch), "color", GUINT_TO_POINTER(app->fg));
        gtk_widget_queue_draw(app->fg_swatch);
    }
    if (app->bg_swatch) {
        g_object_set_data(G_OBJECT(app->bg_swatch), "color", GUINT_TO_POINTER(app->bg));
        gtk_widget_queue_draw(app->bg_swatch);
    }
    if (app->brush_preview)
        gtk_widget_queue_draw(app->brush_preview);
}

static void update_cursor(App *app)
{
    if (!app->darea)
        return;

    GdkWindow *win = gtk_widget_get_window(app->darea);
    if (!win)
        return;

    GdkCursorType type = GDK_CROSSHAIR;
    if (app->space_down)
        type = GDK_FLEUR;
    else switch (app->tool) {
    case TOOL_BRUSH:
    case TOOL_ERASER:
    case TOOL_COLOR_ERASER:
        type = GDK_PENCIL;
        break;
    case TOOL_FILL:
        type = GDK_SPRAYCAN;
        break;
    case TOOL_TEXT:
        type = GDK_XTERM;
        break;
    default:
        type = GDK_CROSSHAIR;
        break;
    }

    GdkCursor *cursor = gdk_cursor_new_for_display(gdk_display_get_default(), type);
    gdk_window_set_cursor(win, cursor);
    g_object_unref(cursor);
}

static void select_tool(App *app, Tool tool)
{
    if (app->float_on && app->float_moving) {
        if (tool == TOOL_SCISSORS || tool == TOOL_SELECT)
            sel_commit(app);
    }

    if (app->poly_on && app->tool != tool) {
        finish_polygon(app);
    }
    if (app->curve_on && app->tool != tool)
        curve_reset(app);

    app->tool = tool;

    app->syncing = true;
    if (app->tool_buttons[tool])
        gtk_toggle_button_set_active(
            GTK_TOGGLE_BUTTON(app->tool_buttons[tool]), TRUE);
    app->syncing = false;

    update_cursor(app);
    update_status(app);
}

static void on_tool_toggled(GtkToggleButton *btn, gpointer data)
{
    App *app = static_cast<App *>(data);
    if (app->syncing || !gtk_toggle_button_get_active(btn))
        return;
    select_tool(app, (Tool)GPOINTER_TO_INT(
        g_object_get_data(G_OBJECT(btn), "tool-id")));
}

static void on_size_changed(GtkComboBox *combo, gpointer data)
{
    App *app = static_cast<App *>(data);
    app->size_index = gtk_combo_box_get_active(combo);
    if (app->brush_preview)
        gtk_widget_queue_draw(app->brush_preview);
    redraw(app);
    update_status(app);
}

static void on_brush_shape(GtkToggleButton *btn, gpointer data)
{
    App *app = static_cast<App *>(data);
    if (!gtk_toggle_button_get_active(btn))
        return;
    app->brush_shape = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(btn), "shape"));
    if (app->brush_preview)
        gtk_widget_queue_draw(app->brush_preview);
}

static void on_zoom_changed(GtkComboBox *combo, gpointer data)
{
    App *app = static_cast<App *>(data);
    if (app->syncing_zoom)
        return;

    const int index = gtk_combo_box_get_active(combo);
    if (index >= 0 && index < ZOOM_STEP_COUNT)
        zoom_at_view_center(app, ZOOM_STEPS[index]);
}

static guint32 read_swatch(GtkWidget *w)
{
    return GPOINTER_TO_UINT(g_object_get_data(G_OBJECT(w), "color"));
}

static gboolean on_swatch_draw(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    (void)data;

    const guint32 c = read_swatch(widget);
    GtkAllocation a;
    gtk_widget_get_allocation(widget, &a);

    set_source_rgb32(cr, c);
    cairo_rectangle(cr, 0, 0, a.width, a.height);
    cairo_fill(cr);

    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.55);
    cairo_set_line_width(cr, 1.0);
    cairo_rectangle(cr, 0.5, 0.5, std::max(0, a.width - 1),
                    std::max(0, a.height - 1));
    cairo_stroke(cr);
    return TRUE;
}

static void edit_palette_entry(App *app, int index)
{
    GdkRGBA rgba;
    unpack(app->colors[index], &rgba.red, &rgba.green, &rgba.blue);
    rgba.alpha = 1.0;

    GtkWidget *dialog = gtk_color_chooser_dialog_new(
        "Edit Colour", GTK_WINDOW(app->window));
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &rgba);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &rgba);
        app->colors[index] =
            ((guint32)std::lround(rgba.red * 255.0) << 16) |
            ((guint32)std::lround(rgba.green * 255.0) << 8) |
             (guint32)std::lround(rgba.blue * 255.0);
        g_object_set_data(G_OBJECT(app->swatches[index]), "color",
                          GUINT_TO_POINTER(app->colors[index]));
        gtk_widget_queue_draw(app->swatches[index]);
    }
    gtk_widget_destroy(dialog);
}

static gboolean on_palette_press(GtkWidget *widget, GdkEventButton *ev, gpointer data)
{
    App *app = static_cast<App *>(data);
    const int idx = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "index"));
    if (idx < 0 || idx >= (int)app->colors.size())
        return FALSE;

    if (ev->type == GDK_2BUTTON_PRESS) {
        edit_palette_entry(app, idx);
        return TRUE;
    }

    if (ev->button == GDK_BUTTON_PRIMARY)
        app->fg = app->colors[idx];
    else if (ev->button == GDK_BUTTON_SECONDARY)
        app->bg = app->colors[idx];
    else
        return FALSE;

    refresh_color_swatches(app);
    update_status(app);
    return TRUE;
}

static void choose_color(App *app, bool foreground)
{
    GdkRGBA rgba;
    unpack(foreground ? app->fg : app->bg, &rgba.red, &rgba.green, &rgba.blue);
    rgba.alpha = 1.0;

    GtkWidget *dialog = gtk_color_chooser_dialog_new(
        foreground ? "Primary Colour" : "Secondary Colour",
        GTK_WINDOW(app->window));
    gtk_color_chooser_set_rgba(GTK_COLOR_CHOOSER(dialog), &rgba);

    if (gtk_dialog_run(GTK_DIALOG(dialog)) == GTK_RESPONSE_OK) {
        gtk_color_chooser_get_rgba(GTK_COLOR_CHOOSER(dialog), &rgba);
        const guint32 packed =
            ((guint32)std::lround(rgba.red * 255.0) << 16) |
            ((guint32)std::lround(rgba.green * 255.0) << 8) |
             (guint32)std::lround(rgba.blue * 255.0);
        if (foreground)
            app->fg = packed;
        else
            app->bg = packed;
        refresh_color_swatches(app);
        update_status(app);
    }
    gtk_widget_destroy(dialog);
}

static gboolean on_color_swatch_press(GtkWidget *widget, GdkEventButton *ev, gpointer data)
{
    App *app = static_cast<App *>(data);
    if (ev->button != GDK_BUTTON_PRIMARY)
        return FALSE;
    choose_color(app, GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "which")) == 0);
    return TRUE;
}

static gboolean on_key_press(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w;
    App *app = static_cast<App *>(data);

    if (ev->keyval == GDK_KEY_space) {
        if (!app->space_down) {
            app->space_down = true;
            update_cursor(app);
        }
        return TRUE;
    }

    if (ev->state & GDK_CONTROL_MASK) {
        switch (ev->keyval) {
        case GDK_KEY_z:
            cmd_undo(app);
            return TRUE;
        case GDK_KEY_y:
            cmd_redo(app);
            return TRUE;
        case GDK_KEY_n:
            cmd_new(app);
            return TRUE;
        case GDK_KEY_o:
            cmd_open(app);
            return TRUE;
        case GDK_KEY_s:
            cmd_save(app);
            return TRUE;
        case GDK_KEY_a:
            cmd_select_all(app);
            return TRUE;
        case GDK_KEY_x:
            cmd_cut(app);
            return TRUE;
        case GDK_KEY_c:
            cmd_copy(app);
            return TRUE;
        case GDK_KEY_v:
            cmd_paste(app);
            return TRUE;
        case GDK_KEY_plus:
        case GDK_KEY_equal:
            cmd_zoom_in(app);
            return TRUE;
        case GDK_KEY_minus:
            cmd_zoom_out(app);
            return TRUE;
        case GDK_KEY_0:
            cmd_zoom_reset(app);
            return TRUE;
        case GDK_KEY_q:
            cmd_quit(app);
            return TRUE;
        default:
            return FALSE;
        }
    }

    if (ev->state & GDK_MOD1_MASK)
        return FALSE;

    switch (ev->keyval) {
    case GDK_KEY_m: select_tool(app, TOOL_SCISSORS);     return TRUE;
    case GDK_KEY_s: select_tool(app, TOOL_SELECT);       return TRUE;
    case GDK_KEY_y: select_tool(app, TOOL_AIRBRUSH);     return TRUE;
    case GDK_KEY_t: select_tool(app, TOOL_TEXT);         return TRUE;
    case GDK_KEY_o: select_tool(app, TOOL_COLOR_ERASER); return TRUE;
    case GDK_KEY_a: select_tool(app, TOOL_ERASER);       return TRUE;
    case GDK_KEY_f: select_tool(app, TOOL_FILL);         return TRUE;
    case GDK_KEY_b: select_tool(app, TOOL_BRUSH);        return TRUE;
    case GDK_KEY_v: select_tool(app, TOOL_CURVE);        return TRUE;
    case GDK_KEY_l: select_tool(app, TOOL_LINE);         return TRUE;
    case GDK_KEY_r: select_tool(app, TOOL_RECT);         return TRUE;
    case GDK_KEY_R: select_tool(app, TOOL_FRECT);        return TRUE;
    case GDK_KEY_u: select_tool(app, TOOL_RRECT);        return TRUE;
    case GDK_KEY_U: select_tool(app, TOOL_FRRECT);       return TRUE;
    case GDK_KEY_e: select_tool(app, TOOL_ELLIPSE);      return TRUE;
    case GDK_KEY_E: select_tool(app, TOOL_FELLIPSE);     return TRUE;
    case GDK_KEY_g: select_tool(app, TOOL_POLYGON);      return TRUE;
    case GDK_KEY_G: select_tool(app, TOOL_FPOLYGON);     return TRUE;

    case GDK_KEY_bracketleft:
        gtk_combo_box_set_active(GTK_COMBO_BOX(app->size_combo),
                                 std::max(0, app->size_index - 1));
        return TRUE;
    case GDK_KEY_bracketright:
        gtk_combo_box_set_active(GTK_COMBO_BOX(app->size_combo),
                                 std::min(LINE_SIZE_COUNT - 1, app->size_index + 1));
        return TRUE;

    case GDK_KEY_Delete:
    case GDK_KEY_BackSpace:
        cmd_clear_selection(app);
        return TRUE;

    case GDK_KEY_Return:
    case GDK_KEY_KP_Enter:
        if (app->poly_on)
            finish_polygon(app);
        else if (app->curve_on)
            finish_curve(app);
        return TRUE;

    case GDK_KEY_Escape:
        if (app->poly_on) {
            app->poly_on = false;
            app->poly.clear();
            app->drawing = false;
        } else if (app->curve_on) {
            curve_reset(app);
        } else if (app->float_on) {
            sel_cancel_float(app);
        } else {
            sel_clear(app);
        }
        redraw(app);
        update_status(app);
        return TRUE;

    default:
        return FALSE;
    }
}

static gboolean on_key_release(GtkWidget *w, GdkEventKey *ev, gpointer data)
{
    (void)w;
    App *app = static_cast<App *>(data);
    if (ev->keyval == GDK_KEY_space) {
        app->space_down = false;
        update_cursor(app);
        return TRUE;
    }
    return FALSE;
}

static gboolean on_window_focus_out(GtkWidget *w, GdkEventFocus *ev,
                                    gpointer data)
{
    (void)w; (void)ev;
    App *app = static_cast<App *>(data);
    if (app->space_down) {
        app->space_down = false;
        update_cursor(app);
    }
    return FALSE;
}

/* ------------------------------------------------------------------ *\
 * UI construction
\* ------------------------------------------------------------------ */

/* A GtkMenuItem's "activate" hands the menu item to its handler first and
   the user data only second, so connecting cmd_open() straight to the signal
   would give it a GtkMenuItem instead of the App — the old "invalid object
   type 'gulong' for value type 'GtkWindow'" crash on Open and Save As.
   Commands therefore go through this trampoline, which hands them the App
   and nothing else. */
struct MenuCommand {
    App *app;
    void (*callback)(App *);
};

static void menu_command_activated(GtkMenuItem *item, gpointer data)
{
    (void)item;
    MenuCommand *command = static_cast<MenuCommand *>(data);
    if (command && command->app && command->callback)
        command->callback(command->app);
}

static void menu_command_free(gpointer data, GClosure *closure)
{
    (void)closure;
    delete static_cast<MenuCommand *>(data);
}

static GtkWidget *make_menu_item(App *app, GtkAccelGroup *accel,
                                 const char *label,
                                 guint key, GdkModifierType mods,
                                 GCallback cb, gpointer user_data = nullptr)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic(label);
    if (user_data) {
        g_signal_connect(item, "activate", cb, user_data);
    } else {
        MenuCommand *command = new MenuCommand{
            app, reinterpret_cast<void (*)(App *)>(cb) };
        g_signal_connect_data(item, "activate",
                              G_CALLBACK(menu_command_activated), command,
                              (GClosureNotify)menu_command_free,
                              (GConnectFlags)0);
    }
    if (key != 0)
        gtk_widget_add_accelerator(item, "activate", accel, key, mods,
                                   GTK_ACCEL_VISIBLE);
    return item;
}

static void menu_append(GtkWidget *menu, GtkWidget *item)
{
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), item);
}

static void on_toggle_grid(GtkCheckMenuItem *item, gpointer data)
{
    App *app = static_cast<App *>(data);
    app->show_grid = gtk_check_menu_item_get_active(item);
    redraw(app);
}

static GtkWidget *build_menubar(App *app, GtkAccelGroup *accel)
{
    GtkWidget *bar = gtk_menu_bar_new();

    /* File */
    GtkWidget *file_item = gtk_menu_item_new_with_mnemonic("_File");
    GtkWidget *file_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(file_item), file_menu);

    menu_append(file_menu, make_menu_item(app, accel, "_New", GDK_KEY_n,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_new)));
    menu_append(file_menu, make_menu_item(app, accel, "_Open…", GDK_KEY_o,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_open)));
    menu_append(file_menu, make_menu_item(app, accel, "_Save", GDK_KEY_s,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_save)));
    menu_append(file_menu, make_menu_item(app, accel, "Save _As…", 0,
        (GdkModifierType)0, G_CALLBACK(cmd_save_as)));
    menu_append(file_menu, gtk_separator_menu_item_new());
    menu_append(file_menu, make_menu_item(app, accel, "_Quit", GDK_KEY_q,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_quit)));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), file_item);

    /* Edit */
    GtkWidget *edit_item = gtk_menu_item_new_with_mnemonic("_Edit");
    GtkWidget *edit_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(edit_item), edit_menu);

    menu_append(edit_menu, make_menu_item(app, accel, "_Undo", GDK_KEY_z,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_undo)));
    menu_append(edit_menu, make_menu_item(app, accel, "_Redo", GDK_KEY_y,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_redo)));
    menu_append(edit_menu, gtk_separator_menu_item_new());
    menu_append(edit_menu, make_menu_item(app, accel, "Cu_t", GDK_KEY_x,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_cut)));
    menu_append(edit_menu, make_menu_item(app, accel, "_Copy", GDK_KEY_c,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_copy)));
    menu_append(edit_menu, make_menu_item(app, accel, "_Paste", GDK_KEY_v,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_paste)));
    menu_append(edit_menu, make_menu_item(app, accel, "Clear _selection",
        GDK_KEY_Delete, (GdkModifierType)0, G_CALLBACK(cmd_clear_selection)));
    menu_append(edit_menu, gtk_separator_menu_item_new());
    menu_append(edit_menu, make_menu_item(app, accel, "Select _all", GDK_KEY_a,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_select_all)));
    menu_append(edit_menu, make_menu_item(app, accel, "Clear _image", 0,
        (GdkModifierType)0, G_CALLBACK(cmd_clear_image)));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), edit_item);

    /* Pick — the Paintbrush menu for cut-outs */
    GtkWidget *pick_item = gtk_menu_item_new_with_mnemonic("_Pick");
    GtkWidget *pick_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(pick_item), pick_menu);

    menu_append(pick_menu, make_menu_item(app, accel, "Flip _horizontal", 0,
        (GdkModifierType)0, G_CALLBACK(cmd_flip_h)));
    menu_append(pick_menu, make_menu_item(app, accel, "Flip _vertical", 0,
        (GdkModifierType)0, G_CALLBACK(cmd_flip_v)));
    menu_append(pick_menu, make_menu_item(app, accel, "_Invert colours", 0,
        (GdkModifierType)0, G_CALLBACK(cmd_invert)));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), pick_item);

    /* View */
    GtkWidget *view_item = gtk_menu_item_new_with_mnemonic("_View");
    GtkWidget *view_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(view_item), view_menu);

    menu_append(view_menu, make_menu_item(app, accel, "Zoom _in", GDK_KEY_plus,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_zoom_in)));
    menu_append(view_menu, make_menu_item(app, accel, "Zoom _out", GDK_KEY_minus,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_zoom_out)));
    menu_append(view_menu, make_menu_item(app, accel, "Zoom _normal", GDK_KEY_0,
        GDK_CONTROL_MASK, G_CALLBACK(cmd_zoom_reset)));

    GtkWidget *grid_item = gtk_check_menu_item_new_with_mnemonic("Pixel _grid");
    gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(grid_item), app->show_grid);
    g_signal_connect(grid_item, "toggled", G_CALLBACK(on_toggle_grid), app);
    menu_append(view_menu, grid_item);
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), view_item);

    /* Image */
    GtkWidget *img_item = gtk_menu_item_new_with_mnemonic("I_mage");
    GtkWidget *img_menu = gtk_menu_new();
    gtk_menu_item_set_submenu(GTK_MENU_ITEM(img_item), img_menu);
    menu_append(img_menu, make_menu_item(app, accel, "_Attributes…", 0,
        (GdkModifierType)0, G_CALLBACK(cmd_attributes)));
    gtk_menu_shell_append(GTK_MENU_SHELL(bar), img_item);

    return bar;
}

static GtkWidget *make_swatch_area(App *app, guint32 color, int which, int size)
{
    GtkWidget *area = gtk_drawing_area_new();
    gtk_widget_set_size_request(area, size, size);
    g_object_set_data(G_OBJECT(area), "color", GUINT_TO_POINTER(color));
    g_object_set_data(G_OBJECT(area), "which", GINT_TO_POINTER(which));
    g_signal_connect(area, "draw", G_CALLBACK(on_swatch_draw), app);
    gtk_widget_add_events(area, GDK_BUTTON_PRESS_MASK);
    g_signal_connect(area, "button-press-event",
                     G_CALLBACK(on_color_swatch_press), app);
    return area;
}

/* Colours live in their own bar under the canvas, as in Paintbrush. */
static GtkWidget *build_color_section(App *app)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 12);

    GtkWidget *fixed = gtk_fixed_new();
    gtk_widget_set_size_request(fixed, 52, 52);
    gtk_widget_set_valign(fixed, GTK_ALIGN_CENTER);

    app->bg_swatch = make_swatch_area(app, app->bg, 1, 30);
    gtk_fixed_put(GTK_FIXED(fixed), app->bg_swatch, 20, 20);

    app->fg_swatch = make_swatch_area(app, app->fg, 0, 30);
    gtk_fixed_put(GTK_FIXED(fixed), app->fg_swatch, 0, 0);

    gtk_box_pack_start(GTK_BOX(box), fixed, FALSE, FALSE, 0);

    GtkWidget *hint = gtk_label_new("left / right\nclick to change");
    gtk_style_context_add_class(gtk_widget_get_style_context(hint), "dim-label");
    gtk_label_set_xalign(GTK_LABEL(hint), 0.0f);
    gtk_widget_set_valign(hint, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(box), hint, FALSE, FALSE, 0);

    /* 14 × 2 palette, as in Paintbrush. */
    app->palette_box = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(app->palette_box), 2);
    gtk_grid_set_column_spacing(GTK_GRID(app->palette_box), 2);
    gtk_widget_set_valign(app->palette_box, GTK_ALIGN_CENTER);

    app->swatches.clear();
    for (int i = 0; i < NUM_COLORS; i++) {
        GtkWidget *area = gtk_drawing_area_new();
        gtk_widget_set_size_request(area, 15, 15);
        g_object_set_data(G_OBJECT(area), "color", GUINT_TO_POINTER(app->colors[i]));
        g_object_set_data(G_OBJECT(area), "index", GINT_TO_POINTER(i));
        g_signal_connect(area, "draw", G_CALLBACK(on_swatch_draw), app);
        gtk_widget_add_events(area, GDK_BUTTON_PRESS_MASK);
        g_signal_connect(area, "button-press-event",
                         G_CALLBACK(on_palette_press), app);
        gtk_grid_attach(GTK_GRID(app->palette_box), area, i % 14, i / 14, 1, 1);
        app->swatches.push_back(area);
    }

    gtk_widget_set_tooltip_text(app->palette_box,
        "Left-click: primary colour — right-click: secondary — double-click: edit");
    gtk_box_pack_start(GTK_BOX(box), app->palette_box, FALSE, FALSE, 0);

    return box;
}

static GtkWidget *build_color_bar(App *app)
{
    GtkWidget *bar = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 10);
    gtk_container_set_border_width(GTK_CONTAINER(bar), 6);

    GtkWidget *title = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(title), "<b>Colours</b>");
    gtk_label_set_yalign(GTK_LABEL(title), 0.5f);
    gtk_box_pack_start(GTK_BOX(bar), title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(bar), build_color_section(app), FALSE, FALSE, 0);

    return bar;
}

/* A small preview of the four brush nibs. */
static gboolean on_nib_draw(GtkWidget *widget, cairo_t *cr, gpointer data)
{
    (void)data;
    const int shape = GPOINTER_TO_INT(g_object_get_data(G_OBJECT(widget), "shape"));
    GtkAllocation a;
    gtk_widget_get_allocation(widget, &a);

    cairo_set_source_rgb(cr, 0.95, 0.95, 0.95);
    cairo_paint(cr);
    cairo_set_source_rgb(cr, 0.1, 0.1, 0.1);

    const double cx = a.width / 2.0, cy = a.height / 2.0;
    switch (shape) {
    case BRUSH_SQUARE:
        cairo_rectangle(cr, cx - 6, cy - 6, 12, 12);
        cairo_fill(cr);
        break;
    case BRUSH_SLASH:
        cairo_set_line_width(cr, 3.0);
        cairo_move_to(cr, cx + 5, cy - 6);
        cairo_line_to(cr, cx - 5, cy + 6);
        cairo_stroke(cr);
        break;
    case BRUSH_BSLASH:
        cairo_set_line_width(cr, 3.0);
        cairo_move_to(cr, cx - 5, cy - 6);
        cairo_line_to(cr, cx + 5, cy + 6);
        cairo_stroke(cr);
        break;
    default:
        cairo_arc(cr, cx, cy, 6, 0, 2 * M_PI);
        cairo_fill(cr);
        break;
    }
    return TRUE;
}

static GtkWidget *build_brush_shapes(App *app)
{
    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 2);
    GtkRadioButton *group = nullptr;

    for (int i = 0; i < BRUSH_COUNT; i++) {
        GtkWidget *btn = gtk_radio_button_new_from_widget(group);
        group = GTK_RADIO_BUTTON(btn);
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(btn), FALSE);

        GtkWidget *nib = gtk_drawing_area_new();
        gtk_widget_set_size_request(nib, 22, 22);
        g_object_set_data(G_OBJECT(nib), "shape", GINT_TO_POINTER(i));
        g_signal_connect(nib, "draw", G_CALLBACK(on_nib_draw), app);
        gtk_container_add(GTK_CONTAINER(btn), nib);

        gtk_widget_set_tooltip_text(btn, BRUSH_NAMES[i]);
        g_object_set_data(G_OBJECT(btn), "shape", GINT_TO_POINTER(i));
        g_signal_connect(btn, "toggled", G_CALLBACK(on_brush_shape), app);
        gtk_box_pack_start(GTK_BOX(box), btn, FALSE, FALSE, 0);
        if (i == BRUSH_CIRCLE)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(btn), TRUE);
    }
    return box;
}

/* A live sample of the stroke the current nib and line size will make. */
static gboolean on_brush_preview_draw(GtkWidget *widget, cairo_t *cr,
                                      gpointer data)
{
    App *app = static_cast<App *>(data);
    GtkAllocation a;
    gtk_widget_get_allocation(widget, &a);

    cairo_set_source_rgb(cr, 0.97, 0.97, 0.97);
    cairo_paint(cr);

    cairo_save(cr);
    cairo_set_line_width(cr, 1.0);
    cairo_set_source_rgba(cr, 0.0, 0.0, 0.0, 0.25);
    cairo_rectangle(cr, 0.5, 0.5, std::max(0, a.width - 1),
                    std::max(0, a.height - 1));
    cairo_stroke(cr);
    cairo_restore(cr);

    if (a.width < 14 || a.height < 12)
        return TRUE;

    const double left = 10.0;
    const double right = a.width - 10.0;
    const double mid = a.height / 2.0;

    cairo_save(cr);
    if (app->brush_shape == BRUSH_SLASH || app->brush_shape == BRUSH_BSLASH) {
        paint_diagonal_nib(app, cr, left, mid + 6, right, mid - 6, app->fg,
                           app->brush_shape == BRUSH_BSLASH);
    } else {
        stroke_setup(app, cr, app->fg);
        cairo_move_to(cr, left, mid + 4);
        cairo_curve_to(cr, left + (right - left) * 0.33, mid - 10,
                       left + (right - left) * 0.66, mid + 10,
                       right, mid - 4);
        cairo_stroke(cr);
    }
    cairo_restore(cr);

    return TRUE;
}

/* ------------------------------------------------------------------ *\
 * Tool icons
 *
 * The eighteen toolbox pictures are 48 px PNGs kept in icons/.  They are
 * also packed into a separate shared library — paintbrush-icons.dll on
 * Windows, libpaintbrush-icons.so on Linux — and that is what the program
 * normally uses.  If neither is found the buttons fall back to text labels,
 * which still works and keeps the program running on its own.
\* ------------------------------------------------------------------ */

#ifdef _WIN32
#define ICON_LIB_NAME "paintbrush-icons.dll"
#else
#define ICON_LIB_NAME "libpaintbrush-icons.so"
#endif

struct IconPack {
    GModule *module = nullptr;
    int (*count)() = nullptr;
    const unsigned char *(*png)(int, unsigned long *) = nullptr;
    const char *(*version)() = nullptr;
};

static IconPack g_icon_pack;
static std::vector<std::string> g_icon_dirs;

static std::string join_path(const std::string &dir, const std::string &name)
{
    if (dir.empty())
        return name;
    char last = dir[dir.size() - 1];
    if (last == '/' || last == '\\')
        return dir + name;
    return dir + "/" + name;
}

static std::string executable_dir()
{
#ifdef _WIN32
    char buf[4096];
    DWORD n = GetModuleFileNameA(nullptr, buf, (DWORD)sizeof buf);
    std::string path = n > 0 ? std::string(buf, n) : std::string();
#else
    char buf[4096];
    ssize_t n = readlink("/proc/self/exe", buf, sizeof buf - 1);
    std::string path;
    if (n > 0)
        path.assign(buf, (size_t)n);
#endif
    size_t slash = path.find_last_of("/\\");
    return slash == std::string::npos ? std::string() : path.substr(0, slash);
}

static void load_icon_pack()
{
    std::string exe = executable_dir();

    std::vector<std::string> candidates;
    if (!exe.empty())
        candidates.push_back(join_path(exe, ICON_LIB_NAME));
    candidates.push_back(ICON_LIB_NAME);

    for (size_t i = 0; i < candidates.size() && !g_icon_pack.module; i++) {
        GModule *module = g_module_open(candidates[i].c_str(),
                                        G_MODULE_BIND_LAZY);
        if (!module)
            continue;

        gpointer symbol = nullptr;
        if (!g_module_symbol(module, "paintbrush_icon_png", &symbol)) {
            g_module_close(module);
            continue;
        }

        IconPack pack;
        pack.png = reinterpret_cast<const unsigned char *(*)(int, unsigned long *)>(
            symbol);
        if (g_module_symbol(module, "paintbrush_icon_count", &symbol))
            pack.count = reinterpret_cast<int (*)()>(symbol);
        if (g_module_symbol(module, "paintbrush_icon_pack_version", &symbol))
            pack.version = reinterpret_cast<const char *(*)()>(symbol);
        pack.module = module;
        g_icon_pack = pack;
    }

    /* Where the bare PNG files may live, in order of preference. */
    if (!exe.empty())
        g_icon_dirs.push_back(join_path(exe, "icons"));
    g_icon_dirs.push_back("icons");
    g_icon_dirs.push_back(join_path(exe, "../icons"));
}

static GdkPixbuf *load_tool_icon(int index)
{
    if (index < 0 || index >= TOOL_COUNT)
        return nullptr;

    if (g_icon_pack.png) {
        unsigned long length = 0;
        const unsigned char *data = g_icon_pack.png(index, &length);
        if (data && length) {
            GdkPixbufLoader *loader = gdk_pixbuf_loader_new();
            gboolean ok =
                gdk_pixbuf_loader_write(loader, data, (gsize)length, nullptr) &&
                gdk_pixbuf_loader_close(loader, nullptr);
            GdkPixbuf *pixbuf = nullptr;
            if (ok) {
                GdkPixbuf *loaded = gdk_pixbuf_loader_get_pixbuf(loader);
                if (loaded)
                    pixbuf = GDK_PIXBUF(g_object_ref(loaded));
            }
            g_object_unref(loader);
            if (pixbuf)
                return pixbuf;
        }
    }

    std::string file = std::string(TOOL_ICONS[index]) + ".png";
    for (size_t i = 0; i < g_icon_dirs.size(); i++) {
        std::string path = join_path(g_icon_dirs[i], file);
        if (!g_file_test(path.c_str(), G_FILE_TEST_EXISTS))
            continue;
        GError *error = nullptr;
        GdkPixbuf *pixbuf = gdk_pixbuf_new_from_file(path.c_str(), &error);
        if (!pixbuf && error)
            g_error_free(error);
        if (pixbuf)
            return pixbuf;
    }
    return nullptr;
}

static GtkWidget *build_sidebar(App *app)
{
    /* The panel scrolls on short screens, as in AzPainter. */
    GtkWidget *scroll = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(scroll),
                                   GTK_POLICY_NEVER, GTK_POLICY_AUTOMATIC);
    /* Keep the panel narrow: its labels must wrap instead of widening it. */
    gtk_scrolled_window_set_propagate_natural_width(GTK_SCROLLED_WINDOW(scroll),
                                                    FALSE);
    gtk_widget_set_size_request(scroll, SIDEBAR_W, -1);
    gtk_scrolled_window_set_shadow_type(GTK_SCROLLED_WINDOW(scroll),
                                        GTK_SHADOW_NONE);

    GtkWidget *frame = gtk_frame_new(nullptr);
    gtk_frame_set_shadow_type(GTK_FRAME(frame), GTK_SHADOW_NONE);

    GtkWidget *box = gtk_box_new(GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_set_border_width(GTK_CONTAINER(box), 8);
    gtk_container_add(GTK_CONTAINER(frame), box);
    gtk_container_add(GTK_CONTAINER(scroll), frame);

    GtkWidget *tools_label = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(tools_label), "<b>Tools</b>");
    gtk_widget_set_halign(tools_label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), tools_label, FALSE, FALSE, 0);

    /* Paintbrush's tool box: two columns of nine plain pictures. */
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 3);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 2);
    gtk_grid_set_row_homogeneous(GTK_GRID(grid), TRUE);
    gtk_grid_set_column_homogeneous(GTK_GRID(grid), TRUE);
    gtk_widget_set_name(grid, "tool-grid");
    gtk_widget_set_halign(grid, GTK_ALIGN_CENTER);
    gtk_box_pack_start(GTK_BOX(box), grid, FALSE, FALSE, 0);

    GtkRadioButton *group = nullptr;
    for (int i = 0; i < TOOL_COUNT; i++) {
        GtkWidget *btn = gtk_radio_button_new(nullptr);
        if (group)
            gtk_radio_button_join_group(GTK_RADIO_BUTTON(btn), group);
        group = GTK_RADIO_BUTTON(btn);

        /* No radio dot: the picture is the whole button, as in Paintbrush. */
        gtk_toggle_button_set_mode(GTK_TOGGLE_BUTTON(btn), FALSE);
        g_object_set_data(G_OBJECT(btn), "tool-id", GINT_TO_POINTER(i));
        gtk_widget_set_tooltip_text(btn, TOOL_TIPS[i]);
        gtk_widget_set_halign(btn, GTK_ALIGN_FILL);
        gtk_widget_set_valign(btn, GTK_ALIGN_FILL);
        /* A real 48 x 48 pixel icon and nothing else: the tool box is a grid
           of pictures, the descriptions live in the tooltips. */
        GdkPixbuf *pixbuf = load_tool_icon(i);
        if (pixbuf) {
            GtkWidget *image = gtk_image_new_from_pixbuf(pixbuf);
            g_object_unref(pixbuf);
            gtk_container_add(GTK_CONTAINER(btn), image);
            gtk_widget_set_size_request(btn, ICON_SIZE + 8, ICON_SIZE + 8);
        } else {
            gtk_button_set_label(GTK_BUTTON(btn), TOOL_LABELS[i]);
        }

        gtk_grid_attach(GTK_GRID(grid), btn, i % 2, i / 2, 1, 1);
        g_signal_connect(btn, "toggled", G_CALLBACK(on_tool_toggled), app);
        app->tool_buttons[i] = btn;
        if (i == TOOL_BRUSH)
            gtk_toggle_button_set_active(GTK_TOGGLE_BUTTON(btn), TRUE);
    }

    gtk_box_pack_start(GTK_BOX(box),
        gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);

    /* Line size */
    GtkWidget *size_title = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(size_title), "<b>Line size</b>");
    gtk_widget_set_halign(size_title, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), size_title, FALSE, FALSE, 0);

    app->size_combo = gtk_combo_box_text_new();
    for (int i = 0; i < LINE_SIZE_COUNT; i++) {
        char *t = g_strdup_printf("%d px", LINE_SIZES[i]);
        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->size_combo), t);
        g_free(t);
    }
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->size_combo), app->size_index);
    gtk_widget_set_tooltip_text(app->size_combo, "[ and ] change the line size");
    g_signal_connect(app->size_combo, "changed", G_CALLBACK(on_size_changed), app);
    gtk_box_pack_start(GTK_BOX(box), app->size_combo, FALSE, FALSE, 0);

    /* Brush shapes */
    GtkWidget *brush_title = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(brush_title), "<b>Brush shape</b>");
    gtk_widget_set_halign(brush_title, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), brush_title, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(box), build_brush_shapes(app), FALSE, FALSE, 0);

    /* Live nib preview. */
    app->brush_preview = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->brush_preview, 90, 34);
    gtk_widget_set_hexpand(app->brush_preview, TRUE);
    gtk_widget_set_tooltip_text(app->brush_preview,
        "The current nib at the current line size");
    g_signal_connect(app->brush_preview, "draw",
                     G_CALLBACK(on_brush_preview_draw), app);
    gtk_box_pack_start(GTK_BOX(box), app->brush_preview, FALSE, FALSE, 0);

    gtk_box_pack_start(GTK_BOX(box),
        gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);

    /* Zoom level, as a picker instead of only in/out steps. */
    GtkWidget *zoom_title = gtk_label_new(nullptr);
    gtk_label_set_markup(GTK_LABEL(zoom_title), "<b>Zoom</b>");
    gtk_widget_set_halign(zoom_title, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(box), zoom_title, FALSE, FALSE, 0);

    app->zoom_combo = gtk_combo_box_text_new();
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->zoom_combo), "25%");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->zoom_combo), "50%");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->zoom_combo), "100%");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->zoom_combo), "200%");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->zoom_combo), "400%");
    gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(app->zoom_combo), "800%");
    gtk_combo_box_set_active(GTK_COMBO_BOX(app->zoom_combo),
                             zoom_index(app->zoom));
    gtk_widget_set_tooltip_text(app->zoom_combo,
        "Ctrl + wheel zooms around the pointer");
    g_signal_connect(app->zoom_combo, "changed",
                     G_CALLBACK(on_zoom_changed), app);
    gtk_box_pack_start(GTK_BOX(box), app->zoom_combo, FALSE, FALSE, 0);

    gtk_widget_show_all(frame);
    return scroll;
}

/* ------------------------------------------------------------------ *\
 * Startup
\* ------------------------------------------------------------------ */

static void on_activate(GtkApplication *gtk_app, gpointer data)
{
    (void)data;
    App *app = new App();

    load_icon_pack();

    app->colors.assign(PALETTE_CLASSIC, PALETTE_CLASSIC + NUM_COLORS);
    app->tool = TOOL_BRUSH;
    app->surface = surface_new(CANVAS_W, CANVAS_H);
    app->mask.assign((size_t)CANVAS_W * CANVAS_H, 0);

    app->window = gtk_application_window_new(gtk_app);
    gtk_window_set_default_size(GTK_WINDOW(app->window), 1024, 760);
    gtk_window_set_position(GTK_WINDOW(app->window), GTK_WIN_POS_CENTER);
    update_title(app);

    GtkAccelGroup *accel = gtk_accel_group_new();
    gtk_window_add_accel_group(GTK_WINDOW(app->window), accel);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add(GTK_CONTAINER(app->window), vbox);

    gtk_box_pack_start(GTK_BOX(vbox), build_menubar(app, accel), FALSE, FALSE, 0);

    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start(GTK_BOX(vbox), hbox, TRUE, TRUE, 0);

    /* A fixed-width holder keeps the panel at its intended width. */
    GtkWidget *side_holder = gtk_box_new(GTK_ORIENTATION_VERTICAL, 0);
    gtk_widget_set_size_request(side_holder, SIDEBAR_W, -1);
    gtk_widget_set_hexpand(side_holder, FALSE);
    gtk_box_pack_start(GTK_BOX(side_holder), build_sidebar(app), TRUE, TRUE, 0);
    gtk_box_pack_start(GTK_BOX(hbox), side_holder, FALSE, FALSE, 0);

    app->darea = gtk_drawing_area_new();
    gtk_widget_set_size_request(app->darea, CANVAS_W, CANVAS_H);
    gtk_widget_add_events(app->darea,
        GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK |
        GDK_POINTER_MOTION_MASK | GDK_LEAVE_NOTIFY_MASK | GDK_SCROLL_MASK);
    g_signal_connect(app->darea, "draw", G_CALLBACK(on_draw), app);
    g_signal_connect(app->darea, "button-press-event",
                     G_CALLBACK(on_button_press), app);
    g_signal_connect(app->darea, "button-release-event",
                     G_CALLBACK(on_button_release), app);
    g_signal_connect(app->darea, "motion-notify-event",
                     G_CALLBACK(on_motion), app);
    g_signal_connect(app->darea, "leave-notify-event",
                     G_CALLBACK(on_leave), app);
    g_signal_connect(app->darea, "scroll-event",
                     G_CALLBACK(on_scroll), app);
    gtk_widget_set_can_focus(app->darea, TRUE);

    app->scrolled = gtk_scrolled_window_new(nullptr, nullptr);
    gtk_scrolled_window_set_policy(GTK_SCROLLED_WINDOW(app->scrolled),
                                   GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add(GTK_CONTAINER(app->scrolled), app->darea);
    gtk_widget_set_hexpand(app->scrolled, TRUE);
    gtk_widget_set_halign(app->scrolled, GTK_ALIGN_FILL);
    gtk_box_pack_start(GTK_BOX(hbox), app->scrolled, TRUE, TRUE, 0);

    /* Colours sit in their own bar under the canvas. */
    gtk_box_pack_start(GTK_BOX(vbox),
        gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), build_color_bar(app), FALSE, FALSE, 0);

    GtkWidget *status_box = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_container_set_border_width(GTK_CONTAINER(status_box), 6);
    app->status_label = gtk_label_new(nullptr);
    gtk_widget_set_halign(app->status_label, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(status_box), app->status_label, FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox),
        gtk_separator_new(GTK_ORIENTATION_HORIZONTAL), FALSE, FALSE, 0);
    gtk_box_pack_start(GTK_BOX(vbox), status_box, FALSE, FALSE, 0);

    g_signal_connect(app->window, "key-press-event",
                     G_CALLBACK(on_key_press), app);
    g_signal_connect(app->window, "key-release-event",
                     G_CALLBACK(on_key_release), app);
    g_signal_connect(app->window, "focus-out-event",
                     G_CALLBACK(on_window_focus_out), app);
    g_signal_connect_swapped(app->window, "destroy",
                             G_CALLBACK(+[](App *a) {
                                 sel_drop_float(a);
                                 free_history(a);
                                 if (a->clip)
                                     cairo_surface_destroy(a->clip);
                                 if (a->surface)
                                     cairo_surface_destroy(a->surface);
                                 if (g_icon_pack.module)
                                     g_module_close(g_icon_pack.module);
                                 delete a;
                             }), app);

    update_status(app);
    gtk_widget_show_all(app->window);
    update_cursor(app);
    gtk_widget_grab_focus(app->darea);
}

int main(int argc, char **argv)
{
    /* Run from the folder Paint sits in, so the toolbox pictures next to the
       .exe are found however Windows started the program. */
    win_use_executable_dir();

    /* Every program in the shell takes its look from themes\current;
       gtk_load_default_css() installs that gtk.css and follows theme
       switches while the program runs.  The toolbox has no CSS of its
       own, so its buttons are styled by the theme like every other
       button. */
    gtk_init(&argc, &argv);
    gtk_load_default_css();

#if GLIB_CHECK_VERSION(2, 74, 0)
    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_DEFAULT_FLAGS);
#else
    GtkApplication *app = gtk_application_new(APP_ID, G_APPLICATION_FLAGS_NONE);
#endif

    g_signal_connect(app, "activate", G_CALLBACK(on_activate), nullptr);

    int status = g_application_run(G_APPLICATION(app), argc, argv);
    g_object_unref(app);
    return status;
}
