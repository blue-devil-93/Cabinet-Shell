/* ------------------------------------------------------------------ *
 * make_icons — draws the Paintbrush 3.1 tool box icons.
 *
 * The drawings are made on a 24 x 24 bitmap grid using the Windows
 * 16-colour palette, then blown up x2 with no smoothing, so the result
 * is a chunky 48 x 48 icon in the spirit of the original Paintbrush
 * tool box: black outlines, grey shading, no anti-aliasing.
 *
 *     ./build/make_icons icons
 *
 * writes icons/<tool>.png plus icons/contact-sheet.png.
 * Cairo is used only to encode the PNG files.
 * ------------------------------------------------------------------ */

#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#define GRID  24
#define SCALE 2

/* ---------------- palette: the 16 Windows colours ------------------ */

struct Rgb { unsigned char r, g, b; };

static Rgb colour_of(char c)
{
    switch (c) {
    case 'k': return {0x00, 0x00, 0x00};   /* black        */
    case 'w': return {0xff, 0xff, 0xff};   /* white        */
    case 'l': return {0xc0, 0xc0, 0xc0};   /* light grey   */
    case 'd': return {0x80, 0x80, 0x80};   /* dark grey    */
    case 'r': return {0x80, 0x00, 0x00};   /* maroon       */
    case 'R': return {0xff, 0x00, 0x00};   /* red          */
    case 'g': return {0x00, 0x80, 0x00};   /* green        */
    case 'G': return {0x00, 0xff, 0x00};   /* bright green */
    case 'y': return {0x80, 0x80, 0x00};   /* olive        */
    case 'Y': return {0xff, 0xff, 0x00};   /* yellow       */
    case 'b': return {0x00, 0x00, 0x80};   /* navy         */
    case 'B': return {0x00, 0x00, 0xff};   /* blue         */
    case 'm': return {0x80, 0x00, 0x80};   /* purple       */
    case 'M': return {0xff, 0x00, 0xff};   /* magenta      */
    case 'c': return {0x00, 0x80, 0x80};   /* teal         */
    case 'C': return {0x00, 0xff, 0xff};   /* cyan         */
    default:  return {0, 0, 0};
    }
}

/* ---------------- the drawing grid -------------------------------- */

static char grid[GRID][GRID];

static void clear_grid()
{
    memset(grid, '.', sizeof grid);
}

static void pset(int x, int y, char c)
{
    if (x < 0 || y < 0 || x >= GRID || y >= GRID)
        return;
    grid[y][x] = c;
}

static void hline(int x0, int x1, int y, char c)
{
    if (x1 < x0) { int t = x0; x0 = x1; x1 = t; }
    for (int x = x0; x <= x1; x++)
        pset(x, y, c);
}

static void vline(int x, int y0, int y1, char c)
{
    if (y1 < y0) { int t = y0; y0 = y1; y1 = t; }
    for (int y = y0; y <= y1; y++)
        pset(x, y, c);
}

static void fill_box(int x0, int y0, int x1, int y1, char c)
{
    for (int y = y0; y <= y1; y++)
        hline(x0, x1, y, c);
}

/* An outline made of w pixel-thick rows and columns. */
static void box(int x0, int y0, int x1, int y1, int w, char c)
{
    for (int i = 0; i < w; i++) {
        hline(x0 + i, x1 - i, y0 + i, c);
        hline(x0 + i, x1 - i, y1 - i, c);
        vline(x0 + i, y0 + i, y1 - i, c);
        vline(x1 - i, y0 + i, y1 - i, c);
    }
}

/* One pixel wide Bresenham line. */
static void line(int x0, int y0, int x1, int y1, char c)
{
    int dx = x1 > x0 ? x1 - x0 : x0 - x1;
    int dy = y1 > y0 ? y1 - y0 : y0 - y1;
    int sx = x0 < x1 ? 1 : -1;
    int sy = y0 < y1 ? 1 : -1;
    int err = dx - dy;

    for (;;) {
        pset(x0, y0, c);
        if (x0 == x1 && y0 == y1)
            break;
        int e2 = 2 * err;
        if (e2 > -dy) { err -= dy; x0 += sx; }
        if (e2 < dx)  { err += dx; y0 += sy; }
    }
}

/* A line drawn twice so it reads as 2 x 2 pixels when scaled. */
static void thick_line(int x0, int y0, int x1, int y1, char c)
{
    line(x0, y0, x1, y1, c);
    line(x0 + 1, y0, x1 + 1, y1, c);
    line(x0, y0 + 1, x1, y1 + 1, c);
}

/* ---------------- shape masks ------------------------------------- */

static bool mask[GRID][GRID];

static void mask_clear()
{
    memset(mask, 0, sizeof mask);
}

static void mask_set(int x, int y)
{
    if (x >= 0 && y >= 0 && x < GRID && y < GRID)
        mask[y][x] = true;
}

static void mask_paint(char c)
{
    for (int y = 0; y < GRID; y++)
        for (int x = 0; x < GRID; x++)
            if (mask[y][x])
                pset(x, y, c);
}

/* Paint the border of the mask: thick is the width in grid pixels,
 * at least one. */
static void mask_outline(int thick, char c)
{
    static bool edge[GRID][GRID];
    memset(edge, 0, sizeof edge);
    int r = thick < 1 ? 1 : thick;

    for (int y = 0; y < GRID; y++) {
        for (int x = 0; x < GRID; x++) {
            if (!mask[y][x])
                continue;
            bool border = false;
            for (int dy = -r; dy <= r && !border; dy++) {
                for (int dx = -r; dx <= r; dx++) {
                    int nx = x + dx, ny = y + dy;
                    if (nx < 0 || ny < 0 || nx >= GRID || ny >= GRID ||
                        !mask[ny][nx]) {
                        border = true;
                        break;
                    }
                }
            }
            edge[y][x] = border;
        }
    }

    for (int y = 0; y < GRID; y++)
        for (int x = 0; x < GRID; x++)
            if (edge[y][x])
                pset(x, y, c);
}

static void mask_ellipse(int cx, int cy, int rx, int ry)
{
    long a = (long)rx * rx, b = (long)ry * ry;
    for (int y = 0; y < GRID; y++) {
        for (int x = 0; x < GRID; x++) {
            long dx = x - cx, dy = y - cy;
            if (dx * dx * b + dy * dy * a <= a * b)
                mask_set(x, y);
        }
    }
}

static void mask_round_rect(int x0, int y0, int x1, int y1, int r)
{
    for (int y = y0; y <= y1; y++) {
        for (int x = x0; x <= x1; x++) {
            int cx = x, cy = y;
            if (x < x0 + r) cx = x0 + r;
            if (x > x1 - r) cx = x1 - r;
            if (y < y0 + r) cy = y0 + r;
            if (y > y1 - r) cy = y1 - r;
            long dx = x - cx, dy = y - cy;
            if (dx * dx + dy * dy <= (long)r * r)
                mask_set(x, y);
        }
    }
}

struct Pt { int x, y; };

static void mask_polygon(const std::vector<Pt> &pts)
{
    for (int y = 0; y < GRID; y++) {
        double sy = y + 0.5;
        std::vector<double> hits;
        for (size_t i = 0; i < pts.size(); i++) {
            const Pt &a = pts[i];
            const Pt &b = pts[(i + 1) % pts.size()];
            double ay = a.y, by = b.y;
            if ((ay <= sy && by > sy) || (by <= sy && ay > sy)) {
                double t = (sy - ay) / (by - ay);
                hits.push_back(a.x + t * (b.x - a.x));
            }
        }
        std::sort(hits.begin(), hits.end());
        for (size_t i = 0; i + 1 < hits.size(); i += 2) {
            int xa = (int)ceil(hits[i] - 0.5);
            int xb = (int)floor(hits[i + 1] - 0.5);
            for (int x = xa; x <= xb; x++)
                mask_set(x, y);
        }
    }
}

/* Erase whatever the mask covers. */
static void mask_erase()
{
    for (int y = 0; y < GRID; y++)
        for (int x = 0; x < GRID; x++)
            if (mask[y][x])
                pset(x, y, '.');
}

static void shape_ellipse(int cx, int cy, int rx, int ry, char fill, int thick)
{
    mask_clear();
    mask_ellipse(cx, cy, rx, ry);
    if (fill != '.')
        mask_paint(fill);
    mask_outline(thick, 'k');
}

/* A clean ring: a solid outer shape with the middle cut out, so there
 * are no spikes at the top and bottom of the ellipse. */
static void ring_ellipse(int cx, int cy, int rx, int ry, int thick, char fill)
{
    mask_clear();
    mask_ellipse(cx, cy, rx, ry);
    mask_paint('k');
    if (rx - thick >= 1 && ry - thick >= 1) {
        mask_clear();
        mask_ellipse(cx, cy, rx - thick, ry - thick);
        if (fill == '.')
            mask_erase();
        else
            mask_paint(fill);
    }
}

static void shape_round_rect(int x0, int y0, int x1, int y1, int r,
                             char fill, int thick)
{
    if (fill == '.') {
        mask_clear();
        mask_round_rect(x0, y0, x1, y1, r);
        mask_paint('k');
        mask_clear();
        mask_round_rect(x0 + thick, y0 + thick, x1 - thick, y1 - thick,
                        r > thick ? r - thick : 1);
        mask_erase();
        return;
    }

    mask_clear();
    mask_round_rect(x0, y0, x1, y1, r);
    mask_paint(fill);
    mask_outline(thick, 'k');
}

static void shape_polygon(const std::vector<Pt> &pts, char fill, int thick)
{
    mask_clear();
    mask_polygon(pts);
    if (fill != '.')
        mask_paint(fill);
    mask_outline(thick, 'k');
}

/* A bezier curve plotted with 2 x 2 pixels. */
static void bezier(double x0, double y0, double x1, double y1,
                   double x2, double y2, char c)
{
    int prev_x = -1, prev_y = -1;
    for (int i = 0; i <= 200; i++) {
        double t = i / 200.0, u = 1.0 - t;
        double x = u * u * x0 + 2 * u * t * x1 + t * t * x2;
        double y = u * u * y0 + 2 * u * t * y1 + t * t * y2;
        int ix = (int)floor(x + 0.5), iy = (int)floor(y + 0.5);
        if (ix == prev_x && iy == prev_y)
            continue;
        pset(ix, iy, c);
        pset(ix + 1, iy, c);
        pset(ix, iy + 1, c);
        pset(ix + 1, iy + 1, c);
        prev_x = ix;
        prev_y = iy;
    }
}

/* A little black square grip, as on the original handles. */
static void grip(int x, int y)
{
    fill_box(x - 1, y - 1, x + 1, y + 1, 'k');
}

/* ---------------- the eighteen tools ------------------------------ */

/* Scissors: two arms crossing at a screw, blades up, finger loops down. */
static void icon_scissors()
{
    /* arms crossing at the screw, blades up, finger loops down */
    thick_line(5, 17, 20, 3, 'k');
    thick_line(19, 17, 4, 3, 'k');
    /* blades get a small solid tip */
    fill_box(18, 2, 21, 4, 'k');
    fill_box(2, 2, 5, 4, 'k');
    /* the screw */
    fill_box(11, 9, 13, 11, 'k');
    pset(12, 10, 'l');
    /* finger loops, cut clean through the arms */
    ring_ellipse(4, 19, 3, 3, 1, '.');
    ring_ellipse(20, 19, 3, 3, 1, '.');
}

/* Pick: the classic marching-ants rectangle. */
static void icon_pick()
{
    for (int x = 3; x <= 20; x += 2) {
        pset(x, 5, 'k');
        pset(x + 1, 18, 'k');
    }
    for (int y = 5; y <= 18; y += 2) {
        pset(3, y, 'k');
        pset(20, y + 1, 'k');
    }
    /* a solid corner so it is obvious where the box starts */
    fill_box(2, 4, 5, 7, 'k');
    pset(3, 5, 'w');
    pset(4, 6, 'w');
}

/* Airbrush: a can with a fan of dots. */
static void icon_spray()
{
    /* the spray first, so the can overlaps it */
    pset(17, 7, 'k');
    pset(19, 5, 'k');
    pset(21, 3, 'k');
    pset(22, 6, 'k');
    pset(20, 8, 'k');
    pset(18, 10, 'k');
    pset(22, 9, 'k');
    pset(17, 4, 'k');
    pset(20, 2, 'k');

    /* body */
    fill_box(6, 11, 15, 21, 'l');
    for (int y = 11; y <= 21; y++)
        pset(15, y, 'd');
    fill_box(7, 7, 14, 11, 'l');
    fill_box(8, 5, 13, 7, 'd');

    box(6, 11, 15, 21, 2, 'k');
    box(7, 7, 14, 10, 1, 'k');
    fill_box(8, 4, 12, 5, 'k');
    fill_box(12, 5, 15, 7, 'k');
    pset(14, 5, 'l');
    hline(7, 14, 9, 'd');
}

/* Text: the little "abc" from the Paintbrush box. */
static const char *glyph_a[7] = {
    ".###.",
    "....#",
    ".####",
    "#...#",
    ".####",
};
static const char *glyph_b[7] = {
    "#....",
    "#....",
    "####.",
    "#...#",
    "#...#",
    "#...#",
    "####.",
};
static const char *glyph_c[7] = {
    ".###.",
    "#...#",
    "#....",
    "#....",
    "#...#",
    ".###.",
};

static void blit_glyph(const char **rows, int height, int x, int y)
{
    for (int r = 0; r < height; r++)
        for (int i = 0; rows[r][i]; i++)
            if (rows[r][i] == '#')
                pset(x + i, y + r, 'k');
}

static void icon_text()
{
    blit_glyph(glyph_a, 5, 2, 9);
    blit_glyph(glyph_b, 7, 9, 7);
    blit_glyph(glyph_c, 6, 16, 8);
    /* a text cursor after the letters */
    vline(22, 6, 17, 'k');
}

/* Eraser: the classic leaning block, holder on top, rubber below. */
static std::vector<Pt> eraser_body()
{
    return { {6, 6}, {15, 6}, {20, 19}, {11, 19} };
}

static void eraser_block()
{
    std::vector<Pt> body = eraser_body();
    shape_polygon(body, 'w', 1);

    /* the grey holder across the top */
    std::vector<Pt> band = { {6, 6}, {15, 6}, {16, 9}, {7, 9} };
    mask_clear();
    mask_polygon(band);
    mask_paint('l');

    /* re-touch the outline so the band ends up inside it */
    mask_clear();
    mask_polygon(body);
    mask_outline(1, 'k');
}

static void icon_eraser()
{
    eraser_block();
}

static void icon_colour_eraser()
{
    eraser_block();

    /* a grey checker on the rubber: the colour eraser works on patterns */
    for (int y = 10; y < GRID; y++)
        for (int x = 0; x < GRID; x++)
            if (grid[y][x] == 'w' && ((x / 3 + y / 3) % 2) == 0)
                grid[y][x] = 'd';
}

/* Fill: a paint pail with a drip. */
static void icon_fill()
{
    const double pi = 3.14159265358979323846;

    /* handle */
    for (int i = 0; i <= 90; i++) {
        double a = pi * (i / 90.0);
        int x = 11 - (int)floor(6.5 * cos(a) + 0.5);
        int y = 7 - (int)floor(4.5 * sin(a) + 0.5);
        pset(x, y, 'k');
    }

    /* rim */
    mask_clear();
    mask_ellipse(11, 7, 6, 2);
    mask_paint('l');
    mask_outline(1, 'k');

    /* body */
    std::vector<Pt> body = { {4, 8}, {18, 8}, {16, 21}, {6, 21} };
    shape_polygon(body, 'l', 2);
    /* paint in the bottom half */
    for (int y = 14; y <= 20; y++)
        for (int x = 0; x < GRID; x++)
            if (grid[y][x] == 'l')
                grid[y][x] = 'd';

    /* the drip running off the lip */
    fill_box(17, 9, 18, 11, 'k');
    fill_box(18, 12, 19, 14, 'k');
    fill_box(17, 15, 18, 17, 'k');
}

/* Brush: handle up to the right, bristles down to the left. */
static void icon_brush()
{
    std::vector<Pt> handle = { {16, 2}, {21, 7}, {13, 15}, {8, 10} };
    shape_polygon(handle, 'd', 2);

    std::vector<Pt> ferrule = { {8, 10}, {13, 15}, {9, 19}, {4, 14} };
    shape_polygon(ferrule, 'w', 2);

    std::vector<Pt> bristles = { {4, 14}, {9, 19}, {2, 22} };
    shape_polygon(bristles, 'k', 1);

    /* a highlight down the handle */
    line(17, 5, 11, 12, 'w');
}

/* Curve: a bent line with three grips. */
static void icon_curve()
{
    bezier(3, 20, 6, 5, 20, 6, 'k');
    grip(3, 20);
    grip(20, 6);
    grip(11, 5);
}

/* Line: a straight line with grips at both ends. */
static void icon_line()
{
    thick_line(4, 19, 19, 4, 'k');
    grip(4, 19);
    grip(19, 4);
}

/* The four outline shapes and their filled twins. */
static void icon_rect(bool filled)
{
    if (filled)
        fill_box(4, 6, 19, 18, 'k');
    else
        box(3, 6, 20, 18, 1, 'k');
}

static void icon_round(bool filled)
{
    if (filled)
        shape_round_rect(4, 7, 20, 18, 4, 'k', 1);
    else
        shape_round_rect(3, 6, 20, 19, 4, '.', 1);
}

static void icon_ellipse(bool filled)
{
    if (filled)
        shape_ellipse(12, 12, 9, 7, 'k', 1);
    else
        ring_ellipse(12, 12, 9, 7, 1, '.');
}

/* Polygon: the five-sided pick shape. */
static std::vector<Pt> polygon_shape()
{
    return { {12, 2}, {21, 9}, {17, 21}, {6, 21}, {2, 9} };
}

static void icon_polygon(bool filled)
{
    if (filled)
        shape_polygon(polygon_shape(), 'k', 1);
    else
        shape_polygon(polygon_shape(), '.', 1);
}

/* ---------------- output ------------------------------------------ */

struct IconDef {
    const char *name;
    void (*draw)();
};

static void draw_rect_filled()    { icon_rect(true); }
static void draw_rect_outline()   { icon_rect(false); }
static void draw_round_filled()   { icon_round(true); }
static void draw_round_outline()  { icon_round(false); }
static void draw_ellipse_filled() { icon_ellipse(true); }
static void draw_ellipse_outline(){ icon_ellipse(false); }
static void draw_poly_filled()    { icon_polygon(true); }
static void draw_poly_outline()   { icon_polygon(false); }

/* Order must match TOOL_ICONS in paint.cpp. */
static const IconDef ICONS[] = {
    { "scissors",      icon_scissors },
    { "pick",          icon_pick },
    { "spray",         icon_spray },
    { "text",          icon_text },
    { "colour-eraser", icon_colour_eraser },
    { "eraser",        icon_eraser },
    { "fill",          icon_fill },
    { "brush",         icon_brush },
    { "curve",         icon_curve },
    { "line",          icon_line },
    { "rect",          draw_rect_outline },
    { "rect-filled",   draw_rect_filled },
    { "round",         draw_round_outline },
    { "round-filled",  draw_round_filled },
    { "ellipse",       draw_ellipse_outline },
    { "ellipse-filled", draw_ellipse_filled },
    { "polygon",       draw_poly_outline },
    { "polygon-filled", draw_poly_filled },
};

static const int ICON_COUNT = (int)(sizeof ICONS / sizeof ICONS[0]);

static cairo_surface_t *render_icon(const IconDef &def)
{
    clear_grid();
    def.draw();

    cairo_surface_t *surface = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, GRID * SCALE, GRID * SCALE);
    unsigned char *data = cairo_image_surface_get_data(surface);
    int stride = cairo_image_surface_get_stride(surface);

    memset(data, 0, (size_t)stride * GRID * SCALE);

    for (int y = 0; y < GRID; y++) {
        for (int x = 0; x < GRID; x++) {
            char c = grid[y][x];
            if (c == '.')
                continue;
            Rgb rgb = colour_of(c);
            for (int sy = 0; sy < SCALE; sy++) {
                for (int sx = 0; sx < SCALE; sx++) {
                    unsigned char *p =
                        data + (y * SCALE + sy) * stride +
                        (x * SCALE + sx) * 4;
                    p[0] = rgb.b;
                    p[1] = rgb.g;
                    p[2] = rgb.r;
                    p[3] = 0xff;
                }
            }
        }
    }

    cairo_surface_mark_dirty(surface);
    return surface;
}

static bool write_icon(const std::string &dir, const IconDef &def)
{
    cairo_surface_t *surface = render_icon(def);
    std::string path = dir + "/" + def.name + ".png";
    cairo_status_t status = cairo_surface_write_to_png(surface, path.c_str());
    cairo_surface_destroy(surface);

    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "make_icons: could not write %s: %s\n", path.c_str(),
                cairo_status_to_string(status));
        return false;
    }
    return true;
}

static bool write_contact_sheet(const std::string &dir, int zoom)
{
    const int cols = 6, rows = 3;
    const int cell = 48 * zoom + 16;
    int width = cols * cell, height = rows * (cell + 26);

    cairo_surface_t *sheet = cairo_image_surface_create(
        CAIRO_FORMAT_ARGB32, width, height);
    cairo_t *cr = cairo_create(sheet);

    cairo_set_source_rgb(cr, 0.84, 0.84, 0.84);
    cairo_paint(cr);

    for (int i = 0; i < ICON_COUNT; i++) {
        int cx = (i % cols) * cell;
        int cy = (i / cols) * (cell + 26);

        cairo_set_source_rgb(cr, 0.72, 0.72, 0.72);
        cairo_rectangle(cr, cx + 2, cy + 2, cell - 4, cell - 4);
        cairo_fill(cr);

        cairo_surface_t *icon = render_icon(ICONS[i]);
        cairo_save(cr);
        cairo_translate(cr, cx + (cell - 48 * zoom) / 2.0,
                        cy + (cell - 48 * zoom) / 2.0);
        cairo_scale(cr, zoom, zoom);
        cairo_set_source_surface(cr, icon, 0, 0);
        cairo_pattern_set_filter(cairo_get_source(cr), CAIRO_FILTER_NEAREST);
        cairo_paint(cr);
        cairo_restore(cr);
        cairo_surface_destroy(icon);

        cairo_set_source_rgb(cr, 0, 0, 0);
        cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                               CAIRO_FONT_WEIGHT_NORMAL);
        cairo_set_font_size(cr, 12);
        cairo_text_extents_t ext;
        cairo_text_extents(cr, ICONS[i].name, &ext);
        cairo_move_to(cr, cx + (cell - ext.width) / 2 - ext.x_bearing,
                      cy + cell + 14);
        cairo_show_text(cr, ICONS[i].name);
    }

    cairo_destroy(cr);
    std::string path = dir + "/contact-sheet.png";
    cairo_status_t status = cairo_surface_write_to_png(sheet, path.c_str());
    cairo_surface_destroy(sheet);
    if (status != CAIRO_STATUS_SUCCESS) {
        fprintf(stderr, "make_icons: could not write %s\n", path.c_str());
        return false;
    }
    return true;
}

int main(int argc, char **argv)
{
    std::string dir = argc > 1 ? argv[1] : "icons";
    int zoom = argc > 2 ? atoi(argv[2]) : 3;
    if (zoom < 1)
        zoom = 1;
    bool ok = true;

    for (int i = 0; i < ICON_COUNT; i++)
        ok = write_icon(dir, ICONS[i]) && ok;

    ok = write_contact_sheet(dir, zoom) && ok;

    if (ok)
        printf("Wrote %d icons and the contact sheet to %s/\n", ICON_COUNT,
               dir.c_str());
    return ok ? 0 : 1;
}
