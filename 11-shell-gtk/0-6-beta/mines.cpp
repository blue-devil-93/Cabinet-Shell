/*
 * mines - Minesweeper, modelled on GNOME Mines.
 *
 * The rules and the three boards are GNOME Mines': 8x8 with 10 mines,
 * 16x16 with 40, 30x16 with 99.  The first click is always safe (mines are
 * laid after it, away from the clicked cell), a right click cycles
 * flag -> question mark -> clear, and clicking a revealed number whose
 * neighbouring flags match the number reveals the rest (chording).  The game
 * is won when every non-mine cell is open.
 *
 * GNOME Mines is Vala on libgnome-games-support and cannot be dropped into
 * this Makefile, so this is a fresh implementation of the same game in the
 * shell's own C++/GTK3 style.  The board is painted with Cairo instead of
 * GTK widgets: that is what gives the sunken/raised Win95 cells, the red
 * flags and the coloured numbers without a stylesheet.
 */
#include "winutil.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <windows.h>

#include <algorithm>
#include <vector>
#include <cstdio>
#include <cmath>

#define CELL 16
#define BOARD_PAD 3

enum FaceState { FACE_SMILE, FACE_OOH, FACE_DEAD, FACE_COOL };

struct Board
{
    int cols;
    int rows;
    int mines;
    std::vector<guchar> mine;
    std::vector<guchar> open;
    std::vector<guchar> flag;
    std::vector<guchar> question;
};

static Board board = { 8, 8, 10, {}, {}, {}, {} };

static int flags_used = 0;
static int opened_safe = 0;
static int seconds = 0;
static int exploded = -1;
static gboolean first_click = TRUE;
static gboolean game_over = FALSE;
static gboolean won = FALSE;
static gboolean paused = FALSE;
static gboolean pressed = FALSE;

static FaceState face = FACE_SMILE;

static GtkWidget *window = NULL;
static GtkWidget *board_area = NULL;
static GtkWidget *face_area = NULL;
static GtkWidget *mine_label = NULL;
static GtkWidget *time_label = NULL;
static GtkWidget *status_label = NULL;
static GtkWidget *pause_item = NULL;
static guint timer_id = 0;

static int difficulty = 0;   /* 0 small, 1 medium, 2 large, 3 custom */

/* ------------------------------------------------------------------ */
/* helpers                                                             */
/* ------------------------------------------------------------------ */

static inline int
cell_index (int col, int row)
{
    return row * board.cols + col;
}

static inline gboolean
in_board (int col, int row)
{
    return col >= 0 && row >= 0 && col < board.cols && row < board.rows;
}

static int
neighbour_mines (int col, int row)
{
    int count = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
        {
            if (!dx && !dy)
                continue;
            int c = col + dx, r = row + dy;
            if (in_board (c, r) && board.mine[cell_index (c, r)])
                count++;
        }
    return count;
}

static int
neighbour_flags (int col, int row)
{
    int count = 0;
    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
        {
            if (!dx && !dy)
                continue;
            int c = col + dx, r = row + dy;
            if (in_board (c, r) && board.flag[cell_index (c, r)])
                count++;
        }
    return count;
}

static void set_counter (GtkWidget *label, int value);

static gboolean
update_clock (gpointer data)
{
    (void) data;
    if (!game_over && !paused)
    {
        if (seconds < 999)
            seconds++;
        set_counter (time_label, seconds);
    }
    return G_SOURCE_CONTINUE;
}

static void
start_clock (void)
{
    if (timer_id)
        return;
    timer_id = g_timeout_add (1000, update_clock, NULL);
}

static void
stop_clock (void)
{
    if (timer_id)
    {
        g_source_remove (timer_id);
        timer_id = 0;
    }
}

/* The counters are plain text labels, but they keep the red LED look: setting
 * the text would drop the markup, so every update goes through markup. */
static void
set_counter (GtkWidget *label, int value)
{
    gchar *text = g_strdup_printf ("%03d", value);
    gchar *markup = g_strdup_printf (
        "<span face='monospace' weight='bold' size='x-large' foreground='#B00000'>%s</span>",
        text);
    gtk_label_set_markup (GTK_LABEL (label), markup);
    g_free (markup);
    g_free (text);
}

static void
refresh_counters (void)
{
    set_counter (mine_label, board.mines - flags_used);
    set_counter (time_label, seconds);
}

static void
set_status (const char *text)
{
    gtk_label_set_text (GTK_LABEL (status_label), text);
}

/* ------------------------------------------------------------------ */
/* game                                                                */
/* ------------------------------------------------------------------ */

static void
lay_mines (int safe_col, int safe_row)
{
    std::fill (board.mine.begin (), board.mine.end (), 0);

    std::vector<int> candidates;
    candidates.reserve (board.cols * board.rows);

    /* The first click and its neighbours stay clear, the way GNOME Mines
     * guarantees an opening rather than a lone "1". */
    for (int r = 0; r < board.rows; r++)
        for (int c = 0; c < board.cols; c++)
        {
            if (abs (c - safe_col) <= 1 && abs (r - safe_row) <= 1)
                continue;
            candidates.push_back (cell_index (c, r));
        }

    /* Tiny boards cannot afford the whole 3x3 ring; fall back to "not the
     * clicked cell itself". */
    if ((int) candidates.size () < board.mines)
    {
        candidates.clear ();
        for (int i = 0; i < board.cols * board.rows; i++)
            if (i != cell_index (safe_col, safe_row))
                candidates.push_back (i);
    }

    for (int i = (int) candidates.size () - 1; i > 0; i--)
    {
        int j = g_random_int_range (0, i + 1);
        std::swap (candidates[i], candidates[j]);
    }

    for (int i = 0; i < board.mines && i < (int) candidates.size (); i++)
        board.mine[candidates[i]] = 1;
}

static gboolean
lose (int col, int row)
{
    game_over = TRUE;
    exploded = cell_index (col, row);
    face = FACE_DEAD;
    stop_clock ();
    set_status ("Boom! Click the face for a new game.");
    gtk_widget_queue_draw (board_area);
    gtk_widget_queue_draw (face_area);
    return TRUE;
}

static gboolean
check_win (void)
{
    int total_safe = board.cols * board.rows - board.mines;
    if (opened_safe < total_safe)
        return FALSE;

    game_over = TRUE;
    won = TRUE;
    face = FACE_COOL;
    stop_clock ();
    for (int i = 0; i < board.cols * board.rows; i++)
        if (board.mine[i] && !board.flag[i])
        {
            board.flag[i] = 1;
            flags_used++;
        }
    refresh_counters ();
    set_status ("You win!");
    gtk_widget_queue_draw (board_area);
    gtk_widget_queue_draw (face_area);
    return TRUE;
}

/* Open one cell.  Returns TRUE when a mine ended the game. */
static gboolean
open_cell (int col, int row)
{
    int idx = cell_index (col, row);

    if (board.open[idx] || board.flag[idx])
        return FALSE;

    if (board.mine[idx])
    {
        board.open[idx] = 1;
        return lose (col, row);
    }

    /* Flood fill across zero cells, exactly like the original. */
    std::vector<int> stack;
    stack.push_back (idx);

    while (!stack.empty ())
    {
        int cur = stack.back ();
        stack.pop_back ();

        if (board.open[cur] || board.flag[cur] || board.mine[cur])
            continue;

        board.open[cur] = 1;
        board.question[cur] = 0;
        opened_safe++;

        int c = cur % board.cols;
        int r = cur / board.cols;

        if (neighbour_mines (c, r) != 0)
            continue;

        for (int dy = -1; dy <= 1; dy++)
            for (int dx = -1; dx <= 1; dx++)
            {
                if (!dx && !dy)
                    continue;
                int nc = c + dx, nr = r + dy;
                if (in_board (nc, nr) && !board.open[cell_index (nc, nr)])
                    stack.push_back (cell_index (nc, nr));
            }
    }

    return FALSE;
}

/* A click on a revealed number: open the neighbours when the flags around it
 * already match the number.  A wrong flag blows the game up. */
static gboolean
chord (int col, int row)
{
    int idx = cell_index (col, row);
    if (!board.open[idx])
        return FALSE;

    int number = neighbour_mines (col, row);
    if (number == 0 || neighbour_flags (col, row) != number)
        return FALSE;

    for (int dy = -1; dy <= 1; dy++)
        for (int dx = -1; dx <= 1; dx++)
        {
            if (!dx && !dy)
                continue;
            int c = col + dx, r = row + dy;
            if (!in_board (c, r))
                continue;
            int i = cell_index (c, r);
            if (board.open[i] || board.flag[i])
                continue;
            if (board.mine[i])
            {
                board.open[i] = 1;
                return lose (c, r);
            }
            if (open_cell (c, r))
                return TRUE;
        }

    return check_win ();
}

static void
new_game (void)
{
    board.mine.assign (board.cols * board.rows, 0);
    board.open.assign (board.cols * board.rows, 0);
    board.flag.assign (board.cols * board.rows, 0);
    board.question.assign (board.cols * board.rows, 0);

    flags_used = 0;
    opened_safe = 0;
    seconds = 0;
    exploded = -1;
    first_click = TRUE;
    game_over = FALSE;
    won = FALSE;
    paused = FALSE;
    pressed = FALSE;
    face = FACE_SMILE;

    gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (pause_item), FALSE);
    gtk_widget_set_sensitive (pause_item, TRUE);

    stop_clock ();
    refresh_counters ();
    set_status ("Ready. Right click to flag.");

    gtk_widget_set_size_request (board_area, board.cols * CELL, board.rows * CELL);
    gtk_widget_queue_draw (board_area);
    gtk_widget_queue_draw (face_area);

    if (!gtk_widget_get_realized (window))
        return;
    gtk_window_resize (GTK_WINDOW (window), 1, 1);
}

/* ------------------------------------------------------------------ */
/* drawing                                                             */
/* ------------------------------------------------------------------ */

static void
set_color (cairo_t *cr, double r, double g, double b)
{
    cairo_set_source_rgb (cr, r / 255.0, g / 255.0, b / 255.0);
}

static void
bevel (cairo_t *cr, double x, double y, double w, double h, gboolean raised)
{
    /* top/left */
    set_color (cr, raised ? 255 : 128, raised ? 255 : 128, raised ? 255 : 128);
    cairo_rectangle (cr, x, y, w - 1, 1);
    cairo_rectangle (cr, x, y, 1, h - 1);
    cairo_fill (cr);

    /* bottom/right */
    set_color (cr, raised ? 128 : 255, raised ? 128 : 255, raised ? 128 : 255);
    cairo_rectangle (cr, x, y + h - 1, w, 1);
    cairo_rectangle (cr, x + w - 1, y, 1, h - 1);
    cairo_fill (cr);
}

static void
draw_flag (cairo_t *cr, double x, double y)
{
    set_color (cr, 0, 0, 0);
    cairo_rectangle (cr, x + 7, y + 4, 2, 9);       /* pole   */
    cairo_rectangle (cr, x + 4, y + 12, 8, 2);      /* base   */
    cairo_fill (cr);

    set_color (cr, 255, 0, 0);
    cairo_move_to (cr, x + 9, y + 4);
    cairo_line_to (cr, x + 13, y + 6.5);
    cairo_line_to (cr, x + 9, y + 9);
    cairo_close_path (cr);
    cairo_fill (cr);
}

static void
draw_mine (cairo_t *cr, double x, double y)
{
    double cx = x + CELL / 2.0;
    double cy = y + CELL / 2.0;

    set_color (cr, 0, 0, 0);
    cairo_set_line_width (cr, 1.4);
    for (int i = 0; i < 8; i++)
    {
        double angle = i * G_PI / 4.0;
        cairo_move_to (cr, cx + cos (angle) * 6.5, cy + sin (angle) * 6.5);
        cairo_line_to (cr, cx - cos (angle) * 6.5, cy - sin (angle) * 6.5);
    }
    cairo_stroke (cr);

    cairo_arc (cr, cx, cy, 4.4, 0, 2 * G_PI);
    cairo_fill (cr);

    set_color (cr, 255, 255, 255);
    cairo_rectangle (cr, cx - 3, cy - 3, 2, 2);
    cairo_fill (cr);
}

static void
draw_number (cairo_t *cr, double x, double y, int number)
{
    static const double colors[9][3] = {
        { 0, 0, 0 },
        { 0, 0, 255 }, { 0, 128, 0 }, { 255, 0, 0 }, { 0, 0, 128 },
        { 128, 0, 0 }, { 0, 128, 128 }, { 0, 0, 0 }, { 128, 128, 128 }
    };

    gchar text[2] = { (gchar) ('0' + number), 0 };

    if (number < 1 || number > 8)
        return;

    set_color (cr, colors[number][0], colors[number][1], colors[number][2]);
    cairo_select_font_face (cr, "MS Sans Serif", CAIRO_FONT_SLANT_NORMAL,
                            CAIRO_FONT_WEIGHT_BOLD);
    cairo_set_font_size (cr, 11);
    cairo_text_extents_t extents;
    cairo_text_extents (cr, text, &extents);
    cairo_move_to (cr, x + CELL / 2.0 - extents.width / 2.0 - extents.x_bearing,
                   y + CELL / 2.0 - extents.height / 2.0 - extents.y_bearing);
    cairo_show_text (cr, text);
}

static gboolean
on_board_draw (GtkWidget *widget, cairo_t *cr, gpointer data)
{
    (void) widget;
    (void) data;

    set_color (cr, 192, 192, 192);
    cairo_paint (cr);

    for (int row = 0; row < board.rows; row++)
        for (int col = 0; col < board.cols; col++)
        {
            int idx = cell_index (col, row);
            double x = col * CELL;
            double y = row * CELL;

            set_color (cr, 192, 192, 192);
            cairo_rectangle (cr, x, y, CELL, CELL);
            cairo_fill (cr);

            if (paused)
            {
                bevel (cr, x, y, CELL, CELL, TRUE);
                continue;
            }

            if (board.open[idx] || (game_over && board.mine[idx] && !won))
            {
                /* A revealed cell is flat with a thin sunken edge. */
                bevel (cr, x, y, CELL, CELL, FALSE);

                if (board.mine[idx])
                {
                    if (idx == exploded)
                    {
                        set_color (cr, 255, 0, 0);
                        cairo_rectangle (cr, x + 1, y + 1, CELL - 2, CELL - 2);
                        cairo_fill (cr);
                    }
                    draw_mine (cr, x, y);
                }
                else
                {
                    draw_number (cr, x, y, neighbour_mines (col, row));
                }
                continue;
            }

            bevel (cr, x, y, CELL, CELL, TRUE);

            if (board.flag[idx])
                draw_flag (cr, x, y);
            else if (board.question[idx])
            {
                set_color (cr, 0, 0, 0);
                cairo_select_font_face (cr, "MS Sans Serif", CAIRO_FONT_SLANT_NORMAL,
                                        CAIRO_FONT_WEIGHT_BOLD);
                cairo_set_font_size (cr, 11);
                cairo_move_to (cr, x + 5.5, y + 12);
                cairo_show_text (cr, "?");
            }
        }

    return TRUE;
}

static gboolean
on_face_draw (GtkWidget *widget, cairo_t *cr, gpointer data)
{
    (void) widget;
    (void) data;

    double w = 22, h = 22;

    set_color (cr, 192, 192, 192);
    cairo_paint (cr);

    set_color (cr, 255, 255, 0);
    cairo_arc (cr, w / 2.0, h / 2.0, 8.5, 0, 2 * G_PI);
    cairo_fill_preserve (cr);
    set_color (cr, 0, 0, 0);
    cairo_set_line_width (cr, 1.0);
    cairo_stroke (cr);

    set_color (cr, 0, 0, 0);

    if (face == FACE_DEAD)
    {
        cairo_set_line_width (cr, 1.2);
        cairo_move_to (cr, 7, 7); cairo_line_to (cr, 10, 10);
        cairo_move_to (cr, 10, 7); cairo_line_to (cr, 7, 10);
        cairo_move_to (cr, 12, 7); cairo_line_to (cr, 15, 10);
        cairo_move_to (cr, 15, 7); cairo_line_to (cr, 12, 10);
        cairo_stroke (cr);
        cairo_arc (cr, w / 2.0, 16, 3, G_PI, 2 * G_PI);
        cairo_stroke (cr);
        return TRUE;
    }

    if (face == FACE_COOL)
    {
        /* Sunglasses, the classic win face. */
        cairo_rectangle (cr, 5, 7, 5, 3);
        cairo_rectangle (cr, 12, 7, 5, 3);
        cairo_rectangle (cr, 10, 8, 2, 1);
        cairo_fill (cr);
        cairo_arc (cr, w / 2.0, 12, 4, 0.15 * G_PI, 0.85 * G_PI);
        cairo_stroke (cr);
        return TRUE;
    }

    /* Eyes. */
    cairo_arc (cr, 8, 8.5, 1.2, 0, 2 * G_PI);
    cairo_fill (cr);
    cairo_arc (cr, 14, 8.5, 1.2, 0, 2 * G_PI);
    cairo_fill (cr);

    if (face == FACE_OOH)
    {
        cairo_arc (cr, w / 2.0, 15, 2.2, 0, 2 * G_PI);
        cairo_stroke (cr);
    }
    else
    {
        cairo_arc (cr, w / 2.0, 12, 4, 0.15 * G_PI, 0.85 * G_PI);
        cairo_stroke (cr);
    }

    return TRUE;
}

/* ------------------------------------------------------------------ */
/* input                                                               */
/* ------------------------------------------------------------------ */

static void
position_of (GdkEventButton *event, int *col, int *row)
{
    *col = (int) (event->x / CELL);
    *row = (int) (event->y / CELL);
}

static gboolean
on_board_press (GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    (void) widget;
    (void) data;

    if (game_over || paused)
        return TRUE;

    int col, row;
    position_of (event, &col, &row);
    if (!in_board (col, row))
        return TRUE;

    int idx = cell_index (col, row);

    if (event->button == 1)
    {
        pressed = TRUE;
        face = FACE_OOH;
        gtk_widget_queue_draw (face_area);

        if (!board.open[idx] && !board.flag[idx])
        {
            if (first_click)
            {
                lay_mines (col, row);
                first_click = FALSE;
                start_clock ();
            }
            open_cell (col, row);
            check_win ();
        }
        else if (board.open[idx])
        {
            chord (col, row);
        }

        gtk_widget_queue_draw (board_area);
        return TRUE;
    }

    if (event->button == 3)
    {
        if (board.open[idx])
            return TRUE;

        if (!board.flag[idx] && !board.question[idx])
        {
            board.flag[idx] = 1;
            flags_used++;
        }
        else if (board.flag[idx])
        {
            board.flag[idx] = 0;
            board.question[idx] = 1;
            flags_used--;
        }
        else
        {
            board.question[idx] = 0;
        }

        refresh_counters ();
        gtk_widget_queue_draw (board_area);
        return TRUE;
    }

    if (event->button == 2)
    {
        chord (col, row);
        gtk_widget_queue_draw (board_area);
        return TRUE;
    }

    return TRUE;
}

static gboolean
on_board_release (GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    (void) widget;
    (void) data;

    if (event->button == 1 && pressed)
    {
        pressed = FALSE;
        if (!game_over)
            face = FACE_SMILE;
        gtk_widget_queue_draw (face_area);
    }

    return TRUE;
}

static gboolean
on_face_press (GtkWidget *widget, GdkEventButton *event, gpointer data)
{
    (void) widget;
    (void) data;
    (void) event;
    new_game ();
    return TRUE;
}

/* ------------------------------------------------------------------ */
/* dialogs                                                             */
/* ------------------------------------------------------------------ */

static void
on_about (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;

    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog), "Minesweeper");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "1.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
        "The GNOME Mines boards and rules for this shell: three difficulties, "
        "a safe first click, flags, question marks and chording.\n\n"
        "Rules modelled on GNOME Mines (GPL-3.0); this is a new implementation "
        "in the shell's own C++/GTK3 code.");
    gtk_window_set_transient_for (GTK_WINDOW (dialog), GTK_WINDOW (window));
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
}

static void
apply_difficulty (int which)
{
    difficulty = which;

    if (which == 0)
    {
        board.cols = 8;
        board.rows = 8;
        board.mines = 10;
    }
    else if (which == 1)
    {
        board.cols = 16;
        board.rows = 16;
        board.mines = 40;
    }
    else if (which == 2)
    {
        board.cols = 30;
        board.rows = 16;
        board.mines = 99;
    }

    new_game ();
}

static void
on_difficulty (GtkMenuItem *item, gpointer data)
{
    (void) item;
    apply_difficulty (GPOINTER_TO_INT (data));
}

static void
on_custom (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;

    GtkWidget *dialog = gtk_dialog_new_with_buttons (
        "Custom Board", GTK_WINDOW (window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL, "_OK", GTK_RESPONSE_OK, NULL);

    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 8);
    gtk_container_set_border_width (GTK_CONTAINER (grid), 10);

    GtkWidget *width_label = gtk_label_new ("Width:");
    gtk_label_set_xalign (GTK_LABEL (width_label), 0.0f);
    GtkWidget *height_label = gtk_label_new ("Height:");
    gtk_label_set_xalign (GTK_LABEL (height_label), 0.0f);
    GtkWidget *mines_label = gtk_label_new ("Mines:");
    gtk_label_set_xalign (GTK_LABEL (mines_label), 0.0f);

    GtkWidget *width_spin = gtk_spin_button_new_with_range (9, 30, 1);
    GtkWidget *height_spin = gtk_spin_button_new_with_range (9, 24, 1);
    GtkWidget *mines_spin = gtk_spin_button_new_with_range (10, 668, 1);

    gtk_spin_button_set_value (GTK_SPIN_BUTTON (width_spin), board.cols);
    gtk_spin_button_set_value (GTK_SPIN_BUTTON (height_spin), board.rows);
    gtk_spin_button_set_value (GTK_SPIN_BUTTON (mines_spin), board.mines);

    gtk_grid_attach (GTK_GRID (grid), width_label, 0, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), width_spin, 1, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), height_label, 0, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), height_spin, 1, 1, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), mines_label, 0, 2, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), mines_spin, 1, 2, 1, 1);

    gtk_box_pack_start (GTK_BOX (gtk_dialog_get_content_area (GTK_DIALOG (dialog))),
                        grid, TRUE, TRUE, 0);
    gtk_widget_show_all (dialog);

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        board.cols = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (width_spin));
        board.rows = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (height_spin));
        int mines = gtk_spin_button_get_value_as_int (GTK_SPIN_BUTTON (mines_spin));
        int max_mines = board.cols * board.rows - 9;
        if (mines > max_mines)
            mines = max_mines;
        board.mines = mines;
        apply_difficulty (3);
    }

    gtk_widget_destroy (dialog);
}

static void
on_pause (GtkCheckMenuItem *item, gpointer data)
{
    (void) data;

    if (game_over)
    {
        gtk_check_menu_item_set_active (item, FALSE);
        return;
    }

    paused = gtk_check_menu_item_get_active (item);
    gtk_widget_queue_draw (board_area);
    set_status (paused ? "Paused." : "Ready. Right click to flag.");
}

static void
on_new (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;
    new_game ();
}

static void
on_quit (GtkMenuItem *item, gpointer data)
{
    (void) item;
    (void) data;
    gtk_main_quit ();
}

static void
on_unrealize (GtkWidget *widget, gpointer data)
{
    (void) widget;
    (void) data;
    stop_clock ();
}

/* ------------------------------------------------------------------ */
/* window                                                              */
/* ------------------------------------------------------------------ */

static GtkWidget *
counter_frame (GtkWidget **label_out, const char *initial)
{
    GtkWidget *frame = gtk_frame_new (NULL);
    gtk_frame_set_shadow_type (GTK_FRAME (frame), GTK_SHADOW_IN);

    GtkWidget *label = gtk_label_new (initial);
    gchar *markup = g_strdup_printf (
        "<span face='monospace' weight='bold' size='x-large' foreground='#B00000'>%s</span>",
        initial);
    gtk_label_set_markup (GTK_LABEL (label), markup);
    g_free (markup);
    gtk_widget_set_size_request (label, 44, -1);

    gtk_container_add (GTK_CONTAINER (frame), label);
    *label_out = label;
    return frame;
}

static GtkWidget *
build_menubar (void)
{
    GtkWidget *menubar = gtk_menu_bar_new ();

    GtkWidget *game_item = gtk_menu_item_new_with_mnemonic ("_Game");
    GtkWidget *game_menu = gtk_menu_new ();

    GtkWidget *new_item = gtk_menu_item_new_with_mnemonic ("_New");
    g_signal_connect (new_item, "activate", G_CALLBACK (on_new), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), new_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), gtk_separator_menu_item_new ());

    GtkWidget *small = gtk_radio_menu_item_new_with_mnemonic (NULL, "_Small (8 x 8)");
    GtkWidget *medium = gtk_radio_menu_item_new_with_mnemonic_from_widget (
        GTK_RADIO_MENU_ITEM (small), "_Medium (16 x 16)");
    GtkWidget *large = gtk_radio_menu_item_new_with_mnemonic_from_widget (
        GTK_RADIO_MENU_ITEM (small), "_Large (30 x 16)");

    gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (small), TRUE);

    g_signal_connect (small, "activate", G_CALLBACK (on_difficulty), GINT_TO_POINTER (0));
    g_signal_connect (medium, "activate", G_CALLBACK (on_difficulty), GINT_TO_POINTER (1));
    g_signal_connect (large, "activate", G_CALLBACK (on_difficulty), GINT_TO_POINTER (2));

    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), small);
    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), medium);
    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), large);

    GtkWidget *custom = gtk_menu_item_new_with_mnemonic ("C_ustom...");
    g_signal_connect (custom, "activate", G_CALLBACK (on_custom), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), custom);

    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), gtk_separator_menu_item_new ());

    pause_item = gtk_check_menu_item_new_with_mnemonic ("_Pause");
    g_signal_connect (pause_item, "toggled", G_CALLBACK (on_pause), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), pause_item);

    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), gtk_separator_menu_item_new ());

    GtkWidget *quit_item = gtk_menu_item_new_with_mnemonic ("E_xit");
    g_signal_connect (quit_item, "activate", G_CALLBACK (on_quit), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (game_menu), quit_item);

    gtk_menu_item_set_submenu (GTK_MENU_ITEM (game_item), game_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), game_item);

    GtkWidget *help_item = gtk_menu_item_new_with_mnemonic ("_Help");
    GtkWidget *help_menu = gtk_menu_new ();
    GtkWidget *about_item = gtk_menu_item_new_with_mnemonic ("_About Minesweeper");
    g_signal_connect (about_item, "activate", G_CALLBACK (on_about), NULL);
    gtk_menu_shell_append (GTK_MENU_SHELL (help_menu), about_item);
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (help_item), help_menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menubar), help_item);

    return menubar;
}

int
main (int argc, char **argv)
{
    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    board.cols = 8;
    board.rows = 8;
    board.mines = 10;

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Minesweeper");
    gtk_window_set_resizable (GTK_WINDOW (window), FALSE);
    g_signal_connect (window, "destroy", G_CALLBACK (gtk_main_quit), NULL);
    g_signal_connect (window, "unrealize", G_CALLBACK (on_unrealize), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
    gtk_container_add (GTK_CONTAINER (window), vbox);

    gtk_box_pack_start (GTK_BOX (vbox), build_menubar (), FALSE, FALSE, 0);

    GtkWidget *head = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
    gtk_container_set_border_width (GTK_CONTAINER (head), 4);

    GtkWidget *mine_frame = counter_frame (&mine_label, "010");
    gtk_box_pack_start (GTK_BOX (head), mine_frame, FALSE, FALSE, 0);

    GtkWidget *face_button = gtk_button_new ();
    gtk_button_set_relief (GTK_BUTTON (face_button), GTK_RELIEF_HALF);
    face_area = gtk_drawing_area_new ();
    gtk_widget_set_size_request (face_area, 22, 22);
    gtk_container_add (GTK_CONTAINER (face_button), face_area);
    gtk_widget_add_events (face_area, GDK_BUTTON_PRESS_MASK);
    g_signal_connect (face_area, "draw", G_CALLBACK (on_face_draw), NULL);
    g_signal_connect (face_area, "button-press-event", G_CALLBACK (on_face_press), NULL);
    gtk_box_pack_start (GTK_BOX (head), face_button, TRUE, FALSE, 0);
    gtk_widget_set_tooltip_text (face_button, "New game");

    GtkWidget *time_frame = counter_frame (&time_label, "000");
    gtk_box_pack_start (GTK_BOX (head), time_frame, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (vbox), head, FALSE, FALSE, 0);

    GtkWidget *board_frame = gtk_frame_new (NULL);
    gtk_frame_set_shadow_type (GTK_FRAME (board_frame), GTK_SHADOW_IN);
    gtk_container_set_border_width (GTK_CONTAINER (board_frame), 3);

    board_area = gtk_drawing_area_new ();
    gtk_widget_set_size_request (board_area, board.cols * CELL, board.rows * CELL);
    gtk_widget_add_events (board_area, GDK_BUTTON_PRESS_MASK | GDK_BUTTON_RELEASE_MASK);
    g_signal_connect (board_area, "draw", G_CALLBACK (on_board_draw), NULL);
    g_signal_connect (board_area, "button-press-event", G_CALLBACK (on_board_press), NULL);
    g_signal_connect (board_area, "button-release-event", G_CALLBACK (on_board_release), NULL);
    gtk_container_add (GTK_CONTAINER (board_frame), board_area);

    GtkWidget *center = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 0);
    gtk_box_pack_start (GTK_BOX (center), board_frame, TRUE, FALSE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), center, TRUE, TRUE, 0);

    GtkWidget *status_frame = gtk_frame_new (NULL);
    gtk_frame_set_shadow_type (GTK_FRAME (status_frame), GTK_SHADOW_IN);
    status_label = gtk_label_new ("Ready. Right click to flag.");
    gtk_label_set_xalign (GTK_LABEL (status_label), 0.0f);
    gtk_container_set_border_width (GTK_CONTAINER (status_label), 2);
    gtk_container_add (GTK_CONTAINER (status_frame), status_label);
    gtk_box_pack_start (GTK_BOX (vbox), status_frame, FALSE, FALSE, 2);

    new_game ();
    gtk_widget_show_all (window);
    gtk_main ();

    return 0;
}
