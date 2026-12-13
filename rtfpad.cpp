/*
 * RTFPad -- a rich text editor built on the small textpad.cpp editor.
 *
 * RTFPad keeps the plain-text editor in textpad.cpp as it was (one document,
 * Find, word wrap, Open and Save dialogs).  On top of it this version adds:
 *
 *   Format   Bold, Italic, Underline, Strikethrough
 *            Font family and size, text colour, highlight colour
 *            Align left / centre / right / justify, Clear formatting
 *   File     Save / Save As write RTF (font, size, style, colour, alignment,
 *            paper size and page margins), Open reads RTF back
 *            Page Setup (paper size, orientation, margins)
 *            Print Preview, Print, Export PDF
 *   View     Word Wrap, Show Page Margins, Font (the default font)
 *
 * The buffer is UTF-8 and carries GTK text tags for the formatting.  RTF is
 * written and read by the code in this file, so no extra library is needed.
 * Printing, print preview and PDF export all use one layout pass that draws
 * the tagged buffer with Pango and Cairo.
 *
 * On Windows the Open, Save and Export PDF dialogs are the real system
 * dialogs (GetOpenFileNameW / GetSaveFileNameW).  Other systems use the GTK
 * dialog.
 *
 * Build (MSYS2 / MinGW-w64):
 *   g++ -std=c++17 -O2 rtfpad.cpp -o rtfpad.exe \
 *       $(pkg-config --cflags --libs gtk+-3.0) -lcomdlg32 -mwindows
 *
 * Build (Linux, for testing):
 *   g++ -std=c++17 -O2 rtfpad.cpp -o rtfpad \
 *       $(pkg-config --cflags --libs gtk+-3.0)
 */

#include <gtk/gtk.h>
#include <pango/pangocairo.h>
#include <cairo.h>
#include <cairo-pdf.h>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <commdlg.h>
#include <gdk/gdkwin32.h>
#endif

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>
#include <string>
#include <vector>

/* ---------- formatting model ---------- */

struct CharStyle
{
    std::string family;
    double size;
    bool bold;
    bool italic;
    bool underline;
    bool strike;
    std::string fg;   /* "rrggbb", empty means the default colour */
    std::string bg;   /* "rrggbb", empty means no highlight */

    CharStyle ()
        : family ("Calibri"), size (11.0), bold (false), italic (false),
          underline (false), strike (false) {}

    bool operator== (const CharStyle &o) const
    {
        return family == o.family && std::fabs (size - o.size) < 0.01 &&
               bold == o.bold && italic == o.italic &&
               underline == o.underline && strike == o.strike &&
               fg == o.fg && bg == o.bg;
    }
    bool operator!= (const CharStyle &o) const { return !(*this == o); }
};

struct PageSetup
{
    int paper;        /* 0 A4, 1 Letter, 2 Legal */
    bool landscape;
    double ml, mr, mt, mb;   /* margins in mm */

    PageSetup () : paper (0), landscape (false), ml (20), mr (20), mt (25), mb (25) {}
};

static const char *PAPER_LABELS[3] = {
    "A4 (210 x 297 mm)",
    "Letter (216 x 279 mm)",
    "Legal (216 x 356 mm)"
};
static const char *PAPER_NAMES[3] = { "iso_a4", "na_letter", "na_legal" };

static void paper_size_mm (int idx, double *w, double *h)
{
    if (idx == 1)      { *w = 215.9; *h = 279.4; }
    else if (idx == 2) { *w = 215.9; *h = 355.6; }
    else               { *w = 210.0; *h = 297.0; }
}

static double mm_to_pt (double mm) { return mm * 72.0 / 25.4; }
static double mm_to_px (double mm) { return mm * 96.0 / 25.4; }

/* ---------- runs and paragraphs ---------- */

struct Run
{
    int start;
    int end;
    CharStyle style;
};

struct ParaRange
{
    int start;
    int end;
    int align;
};

/* ---------- globals ---------- */

static GtkWidget *window;
static GtkWidget *textview;
static GtkWidget *statusbar;
static GtkWidget *find_bar;
static GtkWidget *find_entry;
static GtkWidget *wrap_item;
static GtkWidget *margin_item;
static GtkWidget *btn_bold, *btn_italic, *btn_underline, *btn_strike;
static GtkWidget *combo_family, *combo_size;
static GtkWidget *btn_color, *btn_highlight;
static GtkTextBuffer *buffer;
static guint status_context;

static std::string file_path;    /* UTF-8, empty for an unnamed document */
static CharStyle base_style;     /* default font of the document */
static PageSetup page;
static bool show_margins = true;
static bool syncing_ui = false;
static GtkCssProvider *style_provider;

/* Fonts the user can pick, and the font and size for text typed next when
 * nothing is selected.  This lets one document hold several fonts. */
static std::vector<std::string> font_families;
static CharStyle typing_style;
static bool typing_active = false;
static bool insert_guard = false;
static int insert_offset = 0;
static int insert_length = 0;

/* ---------- small helpers ---------- */

static std::string base_name (const std::string &path)
{
    std::string::size_type slash = path.find_last_of ("/\\");
    return slash == std::string::npos ? path : path.substr (slash + 1);
}

static std::string lower_ext (const std::string &path)
{
    std::string::size_type dot = path.find_last_of ('.');
    if (dot == std::string::npos)
        return std::string ();
    std::string ext = path.substr (dot);
    for (auto &c : ext)
        c = (char) g_ascii_tolower (c);
    return ext;
}

static GdkRGBA rgba_from_hex (const std::string &hex)
{
    GdkRGBA c;
    c.red = 0; c.green = 0; c.blue = 0; c.alpha = 1;
    unsigned r = 0, g = 0, b = 0;
    if (hex.size () >= 6 && sscanf (hex.c_str (), "%02x%02x%02x", &r, &g, &b) == 3)
    {
        c.red = r / 255.0;
        c.green = g / 255.0;
        c.blue = b / 255.0;
    }
    return c;
}

static std::string hex_from_rgba (const GdkRGBA &c)
{
    char buf[16];
    snprintf (buf, sizeof buf, "%02x%02x%02x",
              (int) (c.red * 255.0 + 0.5),
              (int) (c.green * 255.0 + 0.5),
              (int) (c.blue * 255.0 + 0.5));
    return buf;
}

static std::string buffer_text ()
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds (buffer, &start, &end);
    gchar *text = gtk_text_buffer_get_text (buffer, &start, &end, FALSE);
    std::string result = text ? text : "";
    g_free (text);
    return result;
}

static std::string text_range (int start, int end)
{
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_offset (buffer, &a, start);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, end);
    gchar *text = gtk_text_buffer_get_text (buffer, &a, &b, FALSE);
    std::string result = text ? text : "";
    g_free (text);
    return result;
}

static void show_error (const char *format, ...)
{
    va_list args;
    va_start (args, format);
    gchar *message = g_strdup_vprintf (format, args);
    va_end (args);

    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
        GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK, "%s", message);
    gtk_window_set_title (GTK_WINDOW (dialog), "RTFPad");
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
    g_free (message);
}

static void set_status_hint (const char *text)
{
    gtk_statusbar_pop (GTK_STATUSBAR (statusbar), status_context);
    gtk_statusbar_push (GTK_STATUSBAR (statusbar), status_context, text);
}

/* ---------- font list ---------- */

static bool family_less (const std::string &a, const std::string &b)
{
    return g_ascii_strcasecmp (a.c_str (), b.c_str ()) < 0;
}

static int find_family (const std::string &family)
{
    for (size_t i = 0; i < font_families.size (); i++)
        if (!g_ascii_strcasecmp (font_families[i].c_str (), family.c_str ()))
            return (int) i;
    return -1;
}

/* The list holds the common fonts that are installed, then every other
 * installed font in A-Z order, so a document can mix many fonts. */
static void build_font_list ()
{
    static const char *common[] = {
        "Calibri", "Cambria", "Arial", "Times New Roman", "Georgia",
        "Verdana", "Tahoma", "Segoe UI", "Consolas", "Courier New"
    };

    font_families.clear ();

    PangoFontFamily **families = NULL;
    int count = 0;
    pango_font_map_list_families (pango_cairo_font_map_get_default (),
                                  &families, &count);

    std::vector<std::string> installed;
    for (int i = 0; i < count; i++)
    {
        const char *name = pango_font_family_get_name (families[i]);
        if (name && *name)
            installed.push_back (name);
    }
    g_free (families);
    std::sort (installed.begin (), installed.end (), family_less);

    auto add = [&] (const std::string &name)
    {
        if (!name.empty () && find_family (name) < 0)
            font_families.push_back (name);
    };

    /* Common names first, but only when the system really has the font. */
    for (size_t i = 0; i < sizeof common / sizeof common[0]; i++)
        for (auto &name : installed)
            if (!g_ascii_strcasecmp (name.c_str (), common[i]))
            {
                add (name);
                break;
            }
    for (auto &name : installed)
        add (name);
    add (base_style.family);
}

static void populate_font_combo ()
{
    if (!combo_family)
        return;

    bool was_syncing = syncing_ui;
    syncing_ui = true;
    gtk_combo_box_text_remove_all (GTK_COMBO_BOX_TEXT (combo_family));
    for (auto &name : font_families)
        gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (combo_family),
                                        name.c_str ());
    syncing_ui = was_syncing;
}

/* ---------- file dialogs ---------- */

static const wchar_t OPEN_FILTER[] =
    L"Rich Text and Text Files\0*.rtf;*.txt;*.md;*.log\0"
    L"Rich Text Files (*.rtf)\0*.rtf\0"
    L"Text Files (*.txt;*.md;*.log)\0*.txt;*.md;*.log\0"
    L"All Files (*.*)\0*.*\0\0";

static const wchar_t SAVE_FILTER[] =
    L"Rich Text Files (*.rtf)\0*.rtf\0"
    L"Text Files (*.txt)\0*.txt\0"
    L"All Files (*.*)\0*.*\0\0";

static const wchar_t PDF_FILTER[] =
    L"PDF Files (*.pdf)\0*.pdf\0\0";

#ifdef _WIN32

/* The Windows system dialogs.  They handle long paths, the network places,
 * and the usual Save, Cancel and overwrite questions. */

static std::wstring to_wide (const std::string &text)
{
    glong written = 0;
    gunichar2 *u = g_utf8_to_utf16 (text.c_str (), -1, NULL, &written, NULL);
    std::wstring out;
    if (u)
    {
        out.assign ((const wchar_t *) u, (size_t) written);
        g_free (u);
    }
    return out;
}

static std::string from_wide (const wchar_t *text)
{
    gchar *u = g_utf16_to_utf8 ((const gunichar2 *) text, -1, NULL, NULL, NULL);
    std::string out = u ? u : "";
    g_free (u);
    return out;
}

static HWND dialog_owner ()
{
    GdkWindow *gdk_window = window ? gtk_widget_get_window (window) : NULL;
    return gdk_window ? (HWND) GDK_WINDOW_HWND (gdk_window) : NULL;
}

static bool choose_open_path (std::string &path)
{
    std::vector<wchar_t> buffer (4096, 0);

    OPENFILENAMEW ofn;
    ZeroMemory (&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = dialog_owner ();
    ofn.lpstrFilter = OPEN_FILTER;
    ofn.lpstrFile = &buffer[0];
    ofn.nMaxFile = (DWORD) buffer.size ();
    ofn.lpstrTitle = L"Open";
    ofn.Flags = OFN_EXPLORER | OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST |
                OFN_NOCHANGEDIR;

    if (!GetOpenFileNameW (&ofn))
        return false;

    path = from_wide (&buffer[0]);
    return !path.empty ();
}

static bool choose_save_path (std::string &path, const std::string &suggested,
                              const char *title, const wchar_t *filter,
                              const wchar_t *def_ext)
{
    std::vector<wchar_t> buffer (4096, 0);
    std::wstring start = to_wide (suggested);
    size_t copy = std::min (start.size (), buffer.size () - 1);
    std::copy (start.begin (), start.begin () + copy, buffer.begin ());

    std::wstring wide_title = to_wide (title);

    OPENFILENAMEW ofn;
    ZeroMemory (&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = dialog_owner ();
    ofn.lpstrFilter = filter;
    ofn.lpstrFile = &buffer[0];
    ofn.nMaxFile = (DWORD) buffer.size ();
    ofn.lpstrTitle = wide_title.c_str ();
    ofn.lpstrDefExt = def_ext;
    ofn.Flags = OFN_EXPLORER | OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST |
                OFN_NOCHANGEDIR;

    if (!GetSaveFileNameW (&ofn))
        return false;

    path = from_wide (&buffer[0]);
    return !path.empty ();
}

#else  /* other systems: the GTK dialog */

static void add_filter (GtkFileChooser *chooser, const char *name,
                        const char *pattern)
{
    GtkFileFilter *filter = gtk_file_filter_new ();
    gtk_file_filter_set_name (filter, name);
    gtk_file_filter_add_pattern (filter, pattern);
    gtk_file_chooser_add_filter (chooser, filter);
}

static bool choose_open_path (std::string &path)
{
    GtkFileChooserNative *chooser = gtk_file_chooser_native_new (
        "Open", GTK_WINDOW (window), GTK_FILE_CHOOSER_ACTION_OPEN,
        "_Open", "_Cancel");

    add_filter (GTK_FILE_CHOOSER (chooser), "Rich Text Files (*.rtf)", "*.rtf");
    add_filter (GTK_FILE_CHOOSER (chooser), "Text Files (*.txt;*.md;*.log)",
                "*.txt");
    add_filter (GTK_FILE_CHOOSER (chooser), "Text Files (*.txt;*.md;*.log)",
                "*.md");
    add_filter (GTK_FILE_CHOOSER (chooser), "Text Files (*.txt;*.md;*.log)",
                "*.log");
    add_filter (GTK_FILE_CHOOSER (chooser), "All Files", "*");

    bool chosen = false;
    if (gtk_native_dialog_run (GTK_NATIVE_DIALOG (chooser)) == GTK_RESPONSE_ACCEPT)
    {
        gchar *name = gtk_file_chooser_get_filename (GTK_FILE_CHOOSER (chooser));
        if (name)
        {
            path = name;
            g_free (name);
            chosen = !path.empty ();
        }
    }
    g_object_unref (chooser);
    return chosen;
}

static bool choose_save_path (std::string &path, const std::string &suggested,
                              const char *title, const wchar_t *filter,
                              const wchar_t *def_ext)
{
    (void) filter;

    GtkFileChooserNative *chooser = gtk_file_chooser_native_new (
        title, GTK_WINDOW (window), GTK_FILE_CHOOSER_ACTION_SAVE,
        "_Save", "_Cancel");
    gtk_file_chooser_set_do_overwrite_confirmation (
        GTK_FILE_CHOOSER (chooser), TRUE);
    gtk_file_chooser_set_current_name (GTK_FILE_CHOOSER (chooser),
                                       suggested.c_str ());

    if (def_ext && !std::wstring (def_ext).compare (L"pdf"))
        add_filter (GTK_FILE_CHOOSER (chooser), "PDF Files (*.pdf)", "*.pdf");
    else
    {
        add_filter (GTK_FILE_CHOOSER (chooser), "Rich Text Files (*.rtf)", "*.rtf");
        add_filter (GTK_FILE_CHOOSER (chooser), "Text Files (*.txt)", "*.txt");
        add_filter (GTK_FILE_CHOOSER (chooser), "All Files", "*");
    }

    bool chosen = false;
    if (gtk_native_dialog_run (GTK_NATIVE_DIALOG (chooser)) == GTK_RESPONSE_ACCEPT)
    {
        gchar *name = gtk_file_chooser_get_filename (GTK_FILE_CHOOSER (chooser));
        if (name)
        {
            path = name;
            g_free (name);
            chosen = !path.empty ();
        }
    }
    g_object_unref (chooser);
    return chosen;
}

#endif

/* ---------- tags ---------- */

static GtkTextTag *tag_lookup (const char *name)
{
    return gtk_text_tag_table_lookup (gtk_text_buffer_get_tag_table (buffer), name);
}

static GtkTextTag *tag_create (const char *name)
{
    GtkTextTag *tag = gtk_text_tag_new (name);
    gtk_text_tag_table_add (gtk_text_buffer_get_tag_table (buffer), tag);
    g_object_unref (tag);
    return tag;
}

/* The tag names are cached: GTK 3.24 has no gtk_text_tag_get_name. */
static std::map<GtkTextTag *, std::string> tag_names;

static const char *tag_name (GtkTextTag *tag)
{
    auto found = tag_names.find (tag);
    if (found != tag_names.end ())
        return found->second.c_str ();

    gchar *name = NULL;
    g_object_get (tag, "name", &name, NULL);
    tag_names[tag] = name ? name : "";
    g_free (name);
    return tag_names[tag].c_str ();
}

static GtkTextTag *ensure_bool_tag (const char *name)
{
    GtkTextTag *tag = tag_lookup (name);
    if (tag)
        return tag;

    tag = tag_create (name);
    if (!strcmp (name, "bold"))
        g_object_set (tag, "weight", PANGO_WEIGHT_BOLD, NULL);
    else if (!strcmp (name, "italic"))
        g_object_set (tag, "style", PANGO_STYLE_ITALIC, NULL);
    else if (!strcmp (name, "underline"))
        g_object_set (tag, "underline", PANGO_UNDERLINE_SINGLE, NULL);
    else if (!strcmp (name, "strike"))
        g_object_set (tag, "strikethrough", TRUE, NULL);
    return tag;
}

static GtkTextTag *ensure_font_tag (const std::string &family, double size)
{
    char name[512];
    snprintf (name, sizeof name, "f:%s:%.2f", family.c_str (), size);

    GtkTextTag *tag = tag_lookup (name);
    if (tag)
        return tag;

    tag = tag_create (name);
    g_object_set (tag,
                  "family", family.c_str (),
                  "size-points", size,
                  NULL);
    return tag;
}

static GtkTextTag *ensure_color_tag (const std::string &hex, bool background)
{
    std::string name = (background ? "h:" : "c:") + hex;

    GtkTextTag *tag = tag_lookup (name.c_str ());
    if (tag)
        return tag;

    GdkRGBA color = rgba_from_hex (hex);
    tag = tag_create (name.c_str ());
    g_object_set (tag, background ? "background-rgba" : "foreground-rgba",
                  &color, NULL);
    return tag;
}

static GtkTextTag *ensure_align_tag (int align)
{
    static const char *names[4] = { "a:left", "a:center", "a:right", "a:justify" };
    static const GtkJustification just[4] = {
        GTK_JUSTIFY_LEFT, GTK_JUSTIFY_CENTER, GTK_JUSTIFY_RIGHT, GTK_JUSTIFY_FILL
    };
    if (align < 0 || align > 3)
        align = 0;

    GtkTextTag *tag = tag_lookup (names[align]);
    if (tag)
        return tag;

    tag = tag_create (names[align]);
    g_object_set (tag, "justification", just[align], NULL);
    return tag;
}

static bool is_char_tag (const char *name)
{
    return !strcmp (name, "bold") || !strcmp (name, "italic") ||
           !strcmp (name, "underline") || !strcmp (name, "strike") ||
           g_str_has_prefix (name, "f:") ||
           g_str_has_prefix (name, "c:") ||
           g_str_has_prefix (name, "h:");
}

struct TagNames
{
    std::vector<std::string> names;
};

static void collect_tag_names (GtkTextTag *tag, gpointer data)
{
    TagNames *out = (TagNames *) data;
            const char *name = tag_name (tag);
        if (name)
        out->names.push_back (name);
}

static CharStyle style_at (GtkTextIter *iter)
{
    CharStyle style = base_style;

    GSList *tags = gtk_text_iter_get_tags (iter);
    for (GSList *l = tags; l; l = l->next)
    {
        const char *name = tag_name (GTK_TEXT_TAG (l->data));
        if (!name)
            continue;

        if (!strcmp (name, "bold"))
            style.bold = true;
        else if (!strcmp (name, "italic"))
            style.italic = true;
        else if (!strcmp (name, "underline"))
            style.underline = true;
        else if (!strcmp (name, "strike"))
            style.strike = true;
        else if (g_str_has_prefix (name, "f:"))
        {
            std::string spec = name + 2;
            std::string::size_type colon = spec.find_last_of (':');
            if (colon != std::string::npos)
            {
                style.family = spec.substr (0, colon);
                style.size = atof (spec.c_str () + colon + 1);
            }
        }
        else if (g_str_has_prefix (name, "c:"))
            style.fg = name + 2;
        else if (g_str_has_prefix (name, "h:"))
            style.bg = name + 2;
    }
    g_slist_free (tags);

    return style;
}

static int alignment_at (GtkTextIter *iter)
{
    int align = 0;
    GSList *tags = gtk_text_iter_get_tags (iter);
    for (GSList *l = tags; l; l = l->next)
    {
        const char *name = tag_name (GTK_TEXT_TAG (l->data));
        if (!name)
            continue;
        if (!strcmp (name, "a:center"))
            align = 1;
        else if (!strcmp (name, "a:right"))
            align = 2;
        else if (!strcmp (name, "a:justify"))
            align = 3;
    }
    g_slist_free (tags);
    return align;
}

/* ---------- Undo and Redo ---------- */

/* A snapshot holds the text and every formatting range, so Undo puts the
 * styles back as well as the words. */
struct Snapshot
{
    std::string text;
    std::vector<Run> runs;
    std::vector<ParaRange> paras;
};

static std::vector<Snapshot> undo_stack;
static std::vector<Snapshot> redo_stack;
static Snapshot last_snapshot;
static bool undo_busy = false;
static int edit_depth = 0;

static void update_title ();
static void update_status ();
static void update_format_ui ();
static void record_snapshot ();
static void restore_snapshot (const Snapshot &snapshot);

static void collect_document (std::string &text, std::vector<Run> &runs,
                              std::vector<ParaRange> &paras)
{
    runs.clear ();
    paras.clear ();
    text = buffer_text ();

    GtkTextIter it, end;
    gtk_text_buffer_get_start_iter (buffer, &it);
    gtk_text_buffer_get_end_iter (buffer, &end);

    while (!gtk_text_iter_equal (&it, &end))
    {
        CharStyle style = style_at (&it);
        GtkTextIter run_end = it;
        while (!gtk_text_iter_equal (&run_end, &end))
        {
            if (!gtk_text_iter_equal (&run_end, &it) &&
                !(style_at (&run_end) == style))
                break;
            gtk_text_iter_forward_char (&run_end);
        }

        Run run;
        run.start = gtk_text_iter_get_offset (&it);
        run.end = gtk_text_iter_get_offset (&run_end);
        run.style = style;
        runs.push_back (run);
        it = run_end;
    }

    int total = gtk_text_buffer_get_char_count (buffer);
    int para_start = 0;
    for (int offset = 0; offset < total; offset++)
    {
        GtkTextIter probe;
        gtk_text_buffer_get_iter_at_offset (buffer, &probe, offset);
        if (gtk_text_iter_get_char (&probe) == '\n')
        {
            GtkTextIter first;
            gtk_text_buffer_get_iter_at_offset (buffer, &first, para_start);
            ParaRange para;
            para.start = para_start;
            para.end = offset;
            para.align = alignment_at (&first);
            paras.push_back (para);
            para_start = offset + 1;
        }
    }
    {
        GtkTextIter first;
        gtk_text_buffer_get_iter_at_offset (buffer, &first, para_start);
        ParaRange para;
        para.start = para_start;
        para.end = total;
        para.align = alignment_at (&first);
        paras.push_back (para);
    }
}

static Snapshot capture_snapshot ()
{
    Snapshot snapshot;
    collect_document (snapshot.text, snapshot.runs, snapshot.paras);
    return snapshot;
}

static bool same_snapshot (const Snapshot &a, const Snapshot &b)
{
    if (a.text != b.text || a.runs.size () != b.runs.size () ||
        a.paras.size () != b.paras.size ())
        return false;

    for (size_t i = 0; i < a.runs.size (); i++)
        if (a.runs[i].start != b.runs[i].start ||
            a.runs[i].end != b.runs[i].end ||
            !(a.runs[i].style == b.runs[i].style))
            return false;

    for (size_t i = 0; i < a.paras.size (); i++)
        if (a.paras[i].start != b.paras[i].start ||
            a.paras[i].end != b.paras[i].end ||
            a.paras[i].align != b.paras[i].align)
            return false;

    return true;
}

static void record_snapshot ()
{
    if (undo_busy || edit_depth > 0)
        return;

    Snapshot now = capture_snapshot ();
    if (same_snapshot (now, last_snapshot))
        return;

    undo_stack.push_back (last_snapshot);
    if (undo_stack.size () > 100)
        undo_stack.erase (undo_stack.begin ());
    redo_stack.clear ();
    last_snapshot = now;
}

static void begin_edit () { edit_depth++; }
static void end_edit ()
{
    if (edit_depth > 0)
        edit_depth--;
    if (edit_depth == 0)
        record_snapshot ();
}

static void remove_char_tags (GtkTextIter *start, GtkTextIter *end)
{
    TagNames names;
    gtk_text_tag_table_foreach (gtk_text_buffer_get_tag_table (buffer),
                                collect_tag_names, &names);
    for (auto &name : names.names)
        if (is_char_tag (name.c_str ()))
            gtk_text_buffer_remove_tag_by_name (buffer, name.c_str (), start, end);
}

static void apply_style_range (GtkTextIter *start, GtkTextIter *end,
                               const CharStyle &style)
{
    if (gtk_text_iter_compare (start, end) == 0)
        return;

    begin_edit ();
    remove_char_tags (start, end);

    if (style.bold)
        gtk_text_buffer_apply_tag (buffer, ensure_bool_tag ("bold"), start, end);
    if (style.italic)
        gtk_text_buffer_apply_tag (buffer, ensure_bool_tag ("italic"), start, end);
    if (style.underline)
        gtk_text_buffer_apply_tag (buffer, ensure_bool_tag ("underline"), start, end);
    if (style.strike)
        gtk_text_buffer_apply_tag (buffer, ensure_bool_tag ("strike"), start, end);

    gtk_text_buffer_apply_tag (buffer,
        ensure_font_tag (style.family, style.size), start, end);

    if (!style.fg.empty ())
        gtk_text_buffer_apply_tag (buffer, ensure_color_tag (style.fg, false),
                                   start, end);
    if (!style.bg.empty ())
        gtk_text_buffer_apply_tag (buffer, ensure_color_tag (style.bg, true),
                                   start, end);

    end_edit ();
}

static void apply_style_offsets (int start, int end, const CharStyle &style)
{
    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_offset (buffer, &a, start);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, end);
    apply_style_range (&a, &b, style);
}

static void set_paragraph_alignment (GtkTextIter *start, GtkTextIter *end,
                                     int align)
{
    if (gtk_text_iter_compare (start, end) == 0)
        return;

    begin_edit ();
    static const char *names[4] = { "a:left", "a:center", "a:right", "a:justify" };
    for (int i = 0; i < 4; i++)
    {
        GtkTextTag *tag = tag_lookup (names[i]);
        if (tag)
            gtk_text_buffer_remove_tag (buffer, tag, start, end);
    }
    gtk_text_buffer_apply_tag (buffer, ensure_align_tag (align), start, end);
    end_edit ();
}

static void restore_snapshot (const Snapshot &snapshot)
{
    undo_busy = true;

    gtk_text_buffer_set_text (buffer, snapshot.text.c_str (),
                              (gint) snapshot.text.size ());
    for (auto &run : snapshot.runs)
        apply_style_offsets (run.start, run.end, run.style);
    for (auto &para : snapshot.paras)
    {
        if (para.end <= para.start)
            continue;
        GtkTextIter a, b;
        gtk_text_buffer_get_iter_at_offset (buffer, &a, para.start);
        gtk_text_buffer_get_iter_at_offset (buffer, &b, para.end);
        set_paragraph_alignment (&a, &b, para.align);
    }

    undo_busy = false;
    last_snapshot = snapshot;
    gtk_text_buffer_set_modified (buffer, TRUE);
    update_title ();
    update_status ();
    update_format_ui ();
}

/* The range the format commands work on: the selection, or the word under
 * the cursor when nothing is selected. */
static bool target_range (GtkTextIter *start, GtkTextIter *end)
{
    if (gtk_text_buffer_get_has_selection (buffer))
    {
        gtk_text_buffer_get_selection_bounds (buffer, start, end);
        return gtk_text_iter_compare (start, end) != 0;
    }

    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark (buffer, &cursor,
                                      gtk_text_buffer_get_insert (buffer));
    if (!gtk_text_iter_inside_word (&cursor))
        return false;

    GtkTextIter s = cursor, e = cursor;
    if (!gtk_text_iter_starts_word (&s))
        gtk_text_iter_backward_word_start (&s);
    if (!gtk_text_iter_ends_word (&e))
        gtk_text_iter_forward_word_end (&e);

    *start = s;
    *end = e;
    return gtk_text_iter_compare (start, end) != 0;
}

/* ---------- RTF writer ---------- */

static void rtf_append_text (std::string &out, const std::string &utf8)
{
    const gchar *p = utf8.c_str ();
    while (*p)
    {
        gunichar c = g_utf8_get_char (p);
        p = g_utf8_next_char (p);

        if (c == '\\' || c == '{' || c == '}')
        {
            out += '\\';
            out += (char) c;
        }
        else if (c == '\t')
            out += "\\tab ";
        else if (c == '\n')
            out += "\\par\n";
        else if (c < 0x20)
            continue;
        else if (c < 0x80)
            out += (char) c;
        else if (c <= 0xFFFF)
        {
            char buf[32];
            int v = (int) c;
            if (v > 32767)
                v -= 65536;
            snprintf (buf, sizeof buf, "\\u%d?", v);
            out += buf;
        }
        else
        {
            gunichar v = c - 0x10000;
            int hi = 0xD800 + (int) (v >> 10);
            int lo = 0xDC00 + (int) (v & 0x3FF);
            char buf[48];
            snprintf (buf, sizeof buf, "\\u%d?\\u%d?", hi - 65536, lo - 65536);
            out += buf;
        }
    }
}

static std::string rtf_from_buffer ()
{
    /* ---- pass 1: runs and paragraphs ---- */
    std::string plain;
    std::vector<Run> runs;
    std::vector<ParaRange> paras;
    collect_document (plain, runs, paras);

    /* ---- pass 2: font and colour tables ---- */
    std::vector<std::string> fonts;
    std::vector<std::string> colors;
    colors.push_back ("");   /* index 0 is "auto" */

    auto font_index = [&] (const std::string &family) -> int
    {
        for (size_t i = 0; i < fonts.size (); i++)
            if (fonts[i] == family)
                return (int) i;
        fonts.push_back (family);
        return (int) fonts.size () - 1;
    };
    auto color_index = [&] (const std::string &hex) -> int
    {
        if (hex.empty ())
            return 0;
        for (size_t i = 1; i < colors.size (); i++)
            if (colors[i] == hex)
                return (int) i;
        colors.push_back (hex);
        return (int) colors.size () - 1;
    };

    /* Font 0 is the document default, so \deff0 points at it. */
    font_index (base_style.family);
    for (auto &run : runs)
    {
        font_index (run.style.family);
        color_index (run.style.fg);
        color_index (run.style.bg);
    }

    /* ---- pass 3: the document ---- */
    std::string out = "{\\rtf1\\ansi\\ansicpg1252\\deff0\\uc1\n";

    out += "{\\fonttbl";
    for (size_t i = 0; i < fonts.size (); i++)
    {
        char buf[512];
        snprintf (buf, sizeof buf, "{\\f%u\\fnil\\fcharset0 %s;}", (unsigned) i,
                  fonts[i].c_str ());
        out += buf;
    }
    out += "}\n";

    out += "{\\colortbl ;";
    for (size_t i = 1; i < colors.size (); i++)
    {
        GdkRGBA c = rgba_from_hex (colors[i]);
        char buf[64];
        snprintf (buf, sizeof buf, "\\red%d\\green%d\\blue%d;",
                  (int) (c.red * 255 + 0.5),
                  (int) (c.green * 255 + 0.5),
                  (int) (c.blue * 255 + 0.5));
        out += buf;
    }
    out += "}\n";

    double pw_mm, ph_mm;
    paper_size_mm (page.paper, &pw_mm, &ph_mm);
    if (page.landscape)
        std::swap (pw_mm, ph_mm);

    char header[512];
    snprintf (header, sizeof header,
              "\\paperw%d\\paperh%d\\margl%d\\margr%d\\margt%d\\margb%d\n",
              (int) (pw_mm / 25.4 * 1440.0 + 0.5),
              (int) (ph_mm / 25.4 * 1440.0 + 0.5),
              (int) (page.ml / 25.4 * 1440.0 + 0.5),
              (int) (page.mr / 25.4 * 1440.0 + 0.5),
              (int) (page.mt / 25.4 * 1440.0 + 0.5),
              (int) (page.mb / 25.4 * 1440.0 + 0.5));
    out += header;

    /* Editor settings that other RTF readers ignore. */
    bool wrap_on = wrap_item
        ? gtk_check_menu_item_get_active (GTK_CHECK_MENU_ITEM (wrap_item)) : true;
    snprintf (header, sizeof header,
              "{\\*\\richpad\\papersize%d\\landscape%d\\showmargin%d\\viewwrap%d}\n",
              page.paper, page.landscape ? 1 : 0,
              show_margins ? 1 : 0, wrap_on ? 1 : 0);
    out += header;

    out += "\\viewkind4\\uc1\n";

    static const char *align_cmd[4] = { "\\ql", "\\qc", "\\qr", "\\qj" };

    size_t run_index = 0;
    for (auto &para : paras)
    {
        out += "\\pard";
        out += align_cmd[para.align < 0 || para.align > 3 ? 0 : para.align];
        out += " ";

        int pos = para.start;
        while (pos < para.end)
        {
            while (run_index + 1 < runs.size () && runs[run_index].end <= pos)
                run_index++;
            if (run_index >= runs.size ())
                break;

            int seg_end = std::min (para.end, runs[run_index].end);
            if (seg_end <= pos)
                break;

            const CharStyle &style = runs[run_index].style;
            int f = font_index (style.family);
            int cf = color_index (style.fg);
            int hl = color_index (style.bg);

            char buf[256];
            snprintf (buf, sizeof buf, "{\\f%d\\fs%d\\b%d\\i%d\\ul%d\\strike%d\\cf%d\\highlight%d ",
                      f, (int) (style.size * 2 + 0.5),
                      style.bold ? 1 : 0, style.italic ? 1 : 0,
                      style.underline ? 1 : 0, style.strike ? 1 : 0,
                      cf, hl);
            out += buf;
            rtf_append_text (out, text_range (pos, seg_end));
            out += "}";

            pos = seg_end;
        }
        out += "\\par\n";
    }

    out += "}\n";
    return out;
}

/* ---------- RTF reader ---------- */

struct RtfState
{
    int font = 0;
    double size = 11.0;
    bool bold = false, italic = false, underline = false, strike = false;
    int cf = 0, highlight = 0;
    int align = 0;
};

struct RtfParse
{
    std::string text;
    std::vector<Run> runs;
    std::vector<ParaRange> paras;
    PageSetup page;
    bool has_page = false;
    bool has_showmargin = false;
    bool show_margin = true;
    bool has_wrap = false;
    bool wrap = true;
};

static bool is_destination (const std::string &word)
{
    static const char *names[] = {
        "info", "pict", "object", "header", "headerl", "headerr", "headerf",
        "footer", "footerl", "footerr", "footerf", "stylesheet", "listtable",
        "listoverridetable", "rsidtbl", "generator", "themedata",
        "colorschememapping", "datastore", "latentstyles", "xmlnstbl",
        "filetbl", "revtbl", "fldinst", "mmathPr", "pgdsctbl", "pnseclvl",
        "wgrffmtfilter", "fchars", "panose", "falt", "bkmkstart", "bkmkend",
        "field", "nonshppict", "shppict", "shpinst", "sp", "sn", "sv"
    };
    for (size_t i = 0; i < sizeof names / sizeof names[0]; i++)
        if (word == names[i])
            return true;
    return false;
}

static std::string cp1252_to_utf8 (int byte)
{
    /* 0x80..0x9F differ from Latin-1; the rest matches it. */
    static const gunichar high[32] = {
        0x20AC, 0x0081, 0x201A, 0x0192, 0x201E, 0x2026, 0x2020, 0x2021,
        0x02C6, 0x2030, 0x0160, 0x2039, 0x0152, 0x008D, 0x017D, 0x008F,
        0x0090, 0x2018, 0x2019, 0x201C, 0x201D, 0x2022, 0x2013, 0x2014,
        0x02DC, 0x2122, 0x0161, 0x203A, 0x0153, 0x009D, 0x017E, 0x0178
    };
    gunichar c;
    if (byte >= 0x80 && byte <= 0x9F)
        c = high[byte - 0x80];
    else
        c = (gunichar) byte;

    gchar buf[8];
    int len = g_unichar_to_utf8 (c, buf);
    return std::string (buf, len);
}

static bool parse_rtf (const std::string &src, RtfParse &out)
{
    std::map<int, std::string> fonts;
    std::vector<std::string> colors;   /* index by RTF colour number */
    long tw_w = 0, tw_h = 0;          /* paper size in twips */

    RtfState st;
    std::vector<RtfState> stack;
    int depth = 0;
    int skip_depth = -1;
    int fonttbl_depth = -1;
    int colortbl_depth = -1;
    bool pending_star = false;
    int pending_font = -1;
    std::string pending_name;
    int red = 0, green = 0, blue = 0;

    CharStyle cur;
    int run_start = 0;
    bool run_open = false;
    int pos = 0;
    int uc_count = 1;         /* \ucN: fallback characters to drop */
    int pending_uc = 0;
    gunichar pending_high = 0; /* first half of a UTF-16 surrogate pair */

    out.paras.push_back (ParaRange { 0, 0, 0 });

    auto style_from_state = [&] () -> CharStyle
    {
        CharStyle s;
        auto f = fonts.find (st.font);
        s.family = (f != fonts.end () && !f->second.empty ()) ? f->second : base_style.family;
        s.size = st.size > 0 ? st.size : base_style.size;
        s.bold = st.bold;
        s.italic = st.italic;
        s.underline = st.underline;
        s.strike = st.strike;
        if (st.cf > 0 && st.cf < (int) colors.size ())
            s.fg = colors[st.cf];
        if (st.highlight > 0 && st.highlight < (int) colors.size ())
            s.bg = colors[st.highlight];
        return s;
    };

    auto append_text = [&] (const std::string &chunk)
    {
        if (chunk.empty ())
            return;

        CharStyle now = style_from_state ();
        if (!run_open)
        {
            cur = now;
            run_start = pos;
            run_open = true;
        }
        else if (now != cur)
        {
            out.runs.push_back (Run { run_start, pos, cur });
            run_start = pos;
            cur = now;
        }

        if (out.paras.back ().start == pos)
            out.paras.back ().align = st.align;

        out.text += chunk;
        pos += (int) g_utf8_strlen (chunk.c_str (), (gssize) chunk.size ());
    };

    /* Raw text from the file, minus the \uN fallback characters. */
    auto append_literal = [&] (const std::string &chunk)
    {
        std::string kept;
        const gchar *p = chunk.c_str ();
        while (*p)
        {
            const gchar *next = g_utf8_next_char (p);
            if (pending_uc > 0)
                pending_uc--;
            else
                kept.append (p, (size_t) (next - p));
            p = next;
        }
        if (!kept.empty ())
            append_text (kept);
    };

    auto new_paragraph = [&] ()
    {
        if (run_open)
        {
            out.runs.push_back (Run { run_start, pos, cur });
            run_open = false;
        }
        out.text += '\n';
        pos++;
        out.paras.back ().end = pos - 1;
        out.paras.push_back (ParaRange { pos, pos, 0 });
    };

    auto handle_control = [&] (const std::string &word, long param, bool has_param)
    {
        if (pending_star)
        {
            pending_star = false;
            if (word == "richpad")
                return;                 /* our own settings group */

            /* \* marks a destination that a reader may ignore.  We skip the
             * whole group, as the RTF rule says, so text is never doubled. */
            skip_depth = depth;
            return;
        }

        if (skip_depth >= 0)
            return;

        if (word == "fonttbl") { fonttbl_depth = depth; return; }
        if (word == "colortbl") { colortbl_depth = depth; return; }
        if (is_destination (word)) { skip_depth = depth; return; }

        if (word == "par" || word == "line") { new_paragraph (); return; }
        if (word == "tab") { append_text ("\t"); return; }
        if (word == "pard") { st.align = 0; return; }
        if (word == "plain")
        {
            st.bold = st.italic = st.underline = st.strike = false;
            st.cf = 0;
            st.highlight = 0;
            return;
        }

        if (word == "b") { st.bold = !has_param || param != 0; return; }
        if (word == "i") { st.italic = !has_param || param != 0; return; }
        if (word == "ul") { st.underline = !has_param || param != 0; return; }
        if (word == "ulnone") { st.underline = false; return; }
        if (word == "strike") { st.strike = !has_param || param != 0; return; }
        if (word == "fs" && has_param) { st.size = param / 2.0; return; }
        if (word == "uc" && has_param) { uc_count = (int) param; return; }
        if (word == "u" && has_param)
        {
            gunichar c = (gunichar) (param < 0 ? param + 65536 : param);
            pending_uc = uc_count;

            if (c >= 0xD800 && c <= 0xDBFF)
            {
                pending_high = c;
                return;
            }
            if (c >= 0xDC00 && c <= 0xDFFF && pending_high)
            {
                c = 0x10000 + ((pending_high - 0xD800) << 10) + (c - 0xDC00);
                pending_high = 0;
            }
            gchar buf[8];
            int len = g_unichar_to_utf8 (c, buf);
            append_text (std::string (buf, len));
            return;
        }
        if (word == "f" && has_param)
        {
            st.font = (int) param;
            if (fonttbl_depth >= 0)
            {
                pending_font = (int) param;
                pending_name.clear ();
            }
            return;
        }
        if (word == "cf" && has_param) { st.cf = (int) param; return; }
        if (word == "highlight" && has_param) { st.highlight = (int) param; return; }

        if (word == "ql") { st.align = 0; return; }
        if (word == "qc") { st.align = 1; return; }
        if (word == "qr") { st.align = 2; return; }
        if (word == "qj") { st.align = 3; return; }

        if (colortbl_depth >= 0)
        {
            if (word == "red" && has_param) { red = (int) param; return; }
            if (word == "green" && has_param) { green = (int) param; return; }
            if (word == "blue" && has_param) { blue = (int) param; return; }
        }

        if (word == "paperw" && has_param)
        {
            tw_w = param;
            return;
        }
        if (word == "paperh" && has_param)
        {
            tw_h = param;
            return;
        }
        if (word == "margl" && has_param) { out.page.ml = param / 1440.0 * 25.4; out.has_page = true; return; }
        if (word == "margr" && has_param) { out.page.mr = param / 1440.0 * 25.4; out.has_page = true; return; }
        if (word == "margt" && has_param) { out.page.mt = param / 1440.0 * 25.4; out.has_page = true; return; }
        if (word == "margb" && has_param) { out.page.mb = param / 1440.0 * 25.4; out.has_page = true; return; }

        if (word == "papersize" && has_param)
        {
            if (param >= 0 && param <= 2)
                out.page.paper = (int) param;
            return;
        }
        if (word == "landscape" && has_param)
        {
            out.page.landscape = param != 0;
            return;
        }
        if (word == "showmargin" && has_param)
        {
            out.has_showmargin = true;
            out.show_margin = param != 0;
            return;
        }
        if (word == "viewwrap" && has_param)
        {
            out.has_wrap = true;
            out.wrap = param != 0;
            return;
        }
    };

    size_t i = 0;
    while (i < src.size ())
    {
        unsigned char c = (unsigned char) src[i];

        if (c == '{')
        {
            stack.push_back (st);
            depth++;
            i++;
        }
        else if (c == '}')
        {
            if (!stack.empty ())
            {
                st = stack.back ();
                stack.pop_back ();
            }
            depth--;
            if (skip_depth >= 0 && depth <= skip_depth)
                skip_depth = -1;
            if (fonttbl_depth >= 0 && depth < fonttbl_depth)
                fonttbl_depth = -1;
            if (colortbl_depth >= 0 && depth < colortbl_depth)
                colortbl_depth = -1;
            i++;
        }
        else if (c == '\\')
        {
            i++;
            if (i >= src.size ())
                break;

            unsigned char n = (unsigned char) src[i];
            if (g_ascii_isalpha (n))
            {
                size_t word_start = i;
                while (i < src.size () && g_ascii_isalpha ((unsigned char) src[i]))
                    i++;
                std::string word = src.substr (word_start, i - word_start);

                bool negative = false;
                if (i < src.size () && src[i] == '-')
                {
                    negative = true;
                    i++;
                }
                long param = 0;
                bool has_param = false;
                while (i < src.size () && g_ascii_isdigit ((unsigned char) src[i]))
                {
                    has_param = true;
                    param = param * 10 + (src[i] - '0');
                    i++;
                }
                if (negative)
                    param = -param;
                if (i < src.size () && src[i] == ' ')
                    i++;

                handle_control (word, param, has_param);
            }
            else if (n == '\'')
            {
                i++;
                if (i + 1 < src.size ())
                {
                    std::string hex = src.substr (i, 2);
                    int value = (int) strtol (hex.c_str (), NULL, 16);
                    i += 2;
                    if (skip_depth < 0 && fonttbl_depth < 0 && colortbl_depth < 0)
                        append_literal (cp1252_to_utf8 (value));
                }
            }
            else
            {
                switch (n)
                {
                case '\\':
                case '{':
                case '}':
                    if (skip_depth < 0 && fonttbl_depth < 0 && colortbl_depth < 0)
                        append_literal (std::string (1, (char) n));
                    break;
                case '~':
                    if (skip_depth < 0 && fonttbl_depth < 0 && colortbl_depth < 0)
                        append_literal ("\xC2\xA0");
                    break;
                case '_':
                    if (skip_depth < 0 && fonttbl_depth < 0 && colortbl_depth < 0)
                        append_literal ("-");
                    break;
                case '*':
                    pending_star = true;
                    break;
                default:
                    break;
                }
                i++;
            }
        }
        else if (c == '\r' || c == '\n')
        {
            i++;
        }
        else
        {
            size_t text_start = i;
            while (i < src.size () && src[i] != '{' && src[i] != '}' &&
                   src[i] != '\\' && src[i] != '\r' && src[i] != '\n')
                i++;
            std::string chunk = src.substr (text_start, i - text_start);

            if (skip_depth < 0)
            {
                if (fonttbl_depth >= 0)
                {
                    pending_name += chunk;
                    std::string::size_type semi = pending_name.find (';');
                    if (semi != std::string::npos)
                    {
                        std::string name = pending_name.substr (0, semi);
                        while (!name.empty () &&
                               g_ascii_isspace ((unsigned char) name.back ()))
                            name.erase (name.size () - 1);
                        if (pending_font >= 0)
                            fonts[pending_font] = name;
                        pending_name = pending_name.substr (semi + 1);
                    }
                }
                else if (colortbl_depth >= 0)
                {
                    for (char ch : chunk)
                    {
                        if (ch == ';')
                        {
                            char buf[16];
                            snprintf (buf, sizeof buf, "%02x%02x%02x",
                                      red & 0xFF, green & 0xFF, blue & 0xFF);
                            colors.push_back (buf);
                            red = green = blue = 0;
                        }
                    }
                }
                else
                    append_literal (chunk);
            }
        }
    }

    if (run_open)
        out.runs.push_back (Run { run_start, pos, cur });

    /* Work out the paper size and orientation from \paperw and \paperh. */
    if (tw_w > 0 && tw_h > 0)
    {
        double w_mm = tw_w / 1440.0 * 25.4;
        double h_mm = tw_h / 1440.0 * 25.4;
        out.has_page = true;
        out.page.landscape = w_mm > h_mm;
        if (out.page.landscape)
            std::swap (w_mm, h_mm);

        int best = 0;
        double best_diff = 1e9;
        for (int i = 0; i < 3; i++)
        {
            double pw, ph;
            paper_size_mm (i, &pw, &ph);
            double diff = std::fabs (pw - w_mm) + std::fabs (ph - h_mm);
            if (diff < best_diff)
            {
                best_diff = diff;
                best = i;
            }
        }
        if (best_diff < 60.0)
            out.page.paper = best;
    }

    /* The last \par only ends the last paragraph; drop the empty tail. */
    if (!out.text.empty () && out.text.back () == '\n')
    {
        out.text.erase (out.text.size () - 1);
        if (out.paras.size () > 1)
            out.paras.pop_back ();
        out.paras.back ().end = (int) g_utf8_strlen (out.text.c_str (), -1);
    }

    return !out.text.empty () || !out.runs.empty ();
}

/* ---------- document load and save ---------- */

static std::string normalize_newlines (const std::string &text)
{
    std::string out;
    out.reserve (text.size ());
    for (std::string::size_type i = 0; i < text.size (); i++)
    {
        if (text[i] == '\r')
        {
            out += '\n';
            if (i + 1 < text.size () && text[i + 1] == '\n')
                i++;
        }
        else
            out += text[i];
    }
    return out;
}

static std::string to_crlf (const std::string &text)
{
    std::string out;
    out.reserve (text.size () + text.size () / 20);
    for (std::string::size_type i = 0; i < text.size (); i++)
    {
        if (text[i] == '\n' && (i == 0 || text[i - 1] != '\r'))
            out += '\r';
        out += text[i];
    }
    return out;
}

static void reset_buffer (const std::string &text)
{
    undo_busy = true;
    gtk_text_buffer_set_text (buffer, text.c_str (), (gint) text.size ());
    undo_busy = false;

    gtk_text_buffer_set_modified (buffer, FALSE);
    typing_active = false;

    undo_stack.clear ();
    redo_stack.clear ();
    last_snapshot = capture_snapshot ();
}

static void apply_parsed (const RtfParse &doc)
{
    reset_buffer (doc.text);
    undo_busy = true;

    for (auto &run : doc.runs)
        apply_style_offsets (run.start, run.end, run.style);

    for (auto &para : doc.paras)
    {
        int end = para.end;
        if (end <= para.start)
            continue;
        GtkTextIter a, b;
        gtk_text_buffer_get_iter_at_offset (buffer, &a, para.start);
        gtk_text_buffer_get_iter_at_offset (buffer, &b, end);
        set_paragraph_alignment (&a, &b, para.align);
    }

    if (doc.has_page && doc.page.paper >= 0 && doc.page.paper <= 2)
        page = doc.page;
    if (doc.has_showmargin)
    {
        show_margins = doc.show_margin;
        if (margin_item)
            gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (margin_item),
                                            show_margins);
    }
    if (doc.has_wrap && wrap_item)
        gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (wrap_item), doc.wrap);

    typing_active = false;
    undo_busy = false;
    gtk_text_buffer_set_modified (buffer, FALSE);
    last_snapshot = capture_snapshot ();
}

static bool load_document (const std::string &path)
{
    gchar *contents = NULL;
    gsize length = 0;
    GError *error = NULL;

    if (!g_file_get_contents (path.c_str (), &contents, &length, &error))
    {
        show_error ("Could not open \"%s\":\n%s", path.c_str (),
                    error ? error->message : "unknown error");
        if (error)
            g_error_free (error);
        return false;
    }

    std::string raw (contents, length);
    g_free (contents);

    if (raw.size () >= 3 &&
        (unsigned char) raw[0] == 0xEF &&
        (unsigned char) raw[1] == 0xBB &&
        (unsigned char) raw[2] == 0xBF)
        raw.erase (0, 3);

    bool is_rtf = raw.compare (0, 5, "{\\rtf") == 0 ||
                  lower_ext (path) == ".rtf";

    if (is_rtf)
    {
        RtfParse doc;
        if (!parse_rtf (raw, doc))
        {
            show_error ("\"%s\" is not a readable RTF file.", path.c_str ());
            return false;
        }
        apply_parsed (doc);
    }
    else
    {
        std::string text = raw;
        if (!g_utf8_validate (text.c_str (), (gssize) text.size (), NULL))
        {
            gsize written = 0;
            gchar *converted = g_locale_to_utf8 (text.c_str (), (gssize) text.size (),
                                                 NULL, &written, NULL);
            if (converted)
            {
                text = converted;
                g_free (converted);
            }
        }
        reset_buffer (normalize_newlines (text));
    }

    GtkTextIter start;
    gtk_text_buffer_get_start_iter (buffer, &start);
    gtk_text_buffer_place_cursor (buffer, &start);
    gtk_text_view_scroll_to_iter (GTK_TEXT_VIEW (textview), &start, 0.0, FALSE, 0.0, 0.0);

    file_path = path;
    gtk_text_buffer_set_modified (buffer, FALSE);
    return true;
}

static bool save_document (bool save_as)
{
    std::string path = file_path;

    if (save_as || path.empty ())
    {
        std::string suggested = path.empty () ? "Untitled.rtf" : base_name (path);

        if (!choose_save_path (path, suggested, "Save As", SAVE_FILTER, L"rtf"))
            return false;

        if (lower_ext (path).empty ())
            path += ".rtf";
    }

    std::string ext = lower_ext (path);
    std::string data;
    if (ext == ".rtf")
        data = rtf_from_buffer ();
    else
        data = to_crlf (buffer_text ());

    GError *error = NULL;
    if (!g_file_set_contents (path.c_str (), data.data (), (gssize) data.size (), &error))
    {
        show_error ("Could not save the file:\n%s",
                    error ? error->message : "unknown error");
        if (error)
            g_error_free (error);
        return false;
    }

    file_path = path;
    gtk_text_buffer_set_modified (buffer, FALSE);
    return true;
}

/* ---------- page layout for print, preview and PDF ---------- */

struct Seg
{
    int start;      /* byte offsets in the layout text */
    int end;
    std::string fg;
    std::string bg;
};

struct ParaLayout
{
    PangoLayout *layout = NULL;
    std::vector<Seg> segs;
    int align = 0;
    int text_bytes = 0;
};

struct PageLine
{
    int para;
    int line;
    double x;
    double y;
};

static std::vector<ParaLayout> para_layouts;
static std::vector<std::vector<PageLine> > pages;
static double print_width = 0;
static double print_height = 0;

static void free_layouts ()
{
    for (auto &p : para_layouts)
        if (p.layout)
            g_object_unref (p.layout);
    para_layouts.clear ();
    pages.clear ();
}

static std::string escape_markup_text (const std::string &text)
{
    std::string out;
    for (char c : text)
    {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else if (c == '>')
            out += "&gt;";
        else
            out += c;
    }
    return out;
}

static std::string escape_markup_attr (const std::string &text)
{
    std::string out;
    for (char c : text)
    {
        if (c == '&')
            out += "&amp;";
        else if (c == '<')
            out += "&lt;";
        else if (c == '>')
            out += "&gt;";
        else if (c == '"')
            out += "&quot;";
        else
            out += c;
    }
    return out;
}

static ParaLayout layout_paragraph (PangoContext *context,
                                    GtkTextIter pstart, GtkTextIter pend,
                                    double width_pt, int align)
{
    std::string markup;
    std::vector<Seg> segs;
    int plain = 0;

    GtkTextIter it = pstart;
    while (!gtk_text_iter_equal (&it, &pend))
    {
        CharStyle style = style_at (&it);

        GtkTextIter run_end = it;
        while (!gtk_text_iter_equal (&run_end, &pend))
        {
            if (!gtk_text_iter_equal (&run_end, &it) &&
                !(style_at (&run_end) == style))
                break;
            gtk_text_iter_forward_char (&run_end);
        }

        gchar *raw = gtk_text_buffer_get_text (buffer, &it, &run_end, FALSE);
        std::string text = raw ? raw : "";
        g_free (raw);

        /* Tabs become spaces so the layout needs no tab stops. */
        std::string spaced;
        for (char c : text)
        {
            if (c == '\t')
                spaced += "    ";
            else
                spaced += c;
        }

        char font_desc[256];
        snprintf (font_desc, sizeof font_desc, "%s %.2f",
                  style.family.c_str (), style.size);

        markup += "<span font_desc=\"";
        markup += escape_markup_attr (font_desc);
        markup += "\"";
        if (style.bold)
            markup += " weight=\"bold\"";
        if (style.italic)
            markup += " style=\"italic\"";
        if (style.underline)
            markup += " underline=\"single\"";
        if (style.strike)
            markup += " strikethrough=\"true\"";
        markup += ">";

        int seg_start = plain;
        markup += escape_markup_text (spaced);
        plain += (int) spaced.size ();
        markup += "</span>";

        Seg seg;
        seg.start = seg_start;
        seg.end = plain;
        seg.fg = style.fg;
        seg.bg = style.bg;
        segs.push_back (seg);

        it = run_end;
    }

    PangoLayout *layout = pango_layout_new (context);
    char base_desc[256];
    snprintf (base_desc, sizeof base_desc, "%s %.2f",
              base_style.family.c_str (), base_style.size);
    PangoFontDescription *desc =
        pango_font_description_from_string (base_desc);
    pango_layout_set_font_description (layout, desc);
    pango_font_description_free (desc);

    pango_layout_set_width (layout, (int) (width_pt * PANGO_SCALE));
    pango_layout_set_wrap (layout, PANGO_WRAP_WORD_CHAR);
    pango_layout_set_justify (layout, align == 3);
    pango_layout_set_markup (layout, markup.c_str (), -1);

    ParaLayout result;
    result.layout = layout;
    result.segs = segs;
    result.align = align;
    result.text_bytes = plain;
    return result;
}

static void paginate (double width, double height)
{
    free_layouts ();
    print_width = width;
    print_height = height;

    PangoContext *context = pango_font_map_create_context (
        pango_cairo_font_map_get_default ());
    pango_cairo_context_set_resolution (context, 72.0);

    std::vector<PageLine> current;
    double y = 0;

    GtkTextIter it, end;
    gtk_text_buffer_get_start_iter (buffer, &it);
    gtk_text_buffer_get_end_iter (buffer, &end);

    bool first = true;
    while (first || !gtk_text_iter_equal (&it, &end))
    {
        first = false;

        GtkTextIter pstart = it;
        GtkTextIter pend = it;
        while (!gtk_text_iter_equal (&pend, &end) &&
               gtk_text_iter_get_char (&pend) != '\n')
            gtk_text_iter_forward_char (&pend);

        int align = alignment_at (&pstart);
        ParaLayout pl = layout_paragraph (context, pstart, pend, width, align);
        int para_index = (int) para_layouts.size ();
        para_layouts.push_back (pl);

        int line_count = pango_layout_get_line_count (pl.layout);
        for (int i = 0; i < line_count; i++)
        {
            PangoLayoutLine *line = pango_layout_get_line_readonly (pl.layout, i);
            PangoRectangle lr;
            pango_layout_line_get_pixel_extents (line, NULL, &lr);

            double line_height = lr.height > 0 ? lr.height : 12.0;

            if (y + line_height > height && !current.empty ())
            {
                pages.push_back (current);
                current.clear ();
                y = 0;
            }

            double x = 0;
            if (align == 1)
                x = (width - lr.width) / 2.0;
            else if (align == 2)
                x = width - lr.width;
            if (x < 0)
                x = 0;

            PageLine item;
            item.para = para_index;
            item.line = i;
            item.x = x;
            item.y = y;
            current.push_back (item);

            y += line_height;
        }

        if (gtk_text_iter_equal (&pend, &end))
            break;
        it = pend;
        gtk_text_iter_forward_char (&it);
    }

    pages.push_back (current);
    g_object_unref (context);
}

static double index_x (PangoLayout *layout, int index)
{
    PangoRectangle rect;
    pango_layout_index_to_pos (layout, index, &rect);
    return rect.x / (double) PANGO_SCALE;
}

static void draw_page_content (cairo_t *cr, int page_number)
{
    if (page_number < 0 || page_number >= (int) pages.size ())
        return;

    for (auto &item : pages[page_number])
    {
        ParaLayout &pl = para_layouts[item.para];
        PangoLayoutLine *line = pango_layout_get_line_readonly (pl.layout, item.line);
        if (!line)
            continue;

        PangoRectangle lr;
        pango_layout_line_get_pixel_extents (line, NULL, &lr);

        double origin_x = item.x - lr.x;
        double origin_y = item.y - lr.y;

        int line_start = pango_layout_line_get_start_index (line);
        int line_end = pl.text_bytes;
        if (item.line + 1 < pango_layout_get_line_count (pl.layout))
        {
            PangoLayoutLine *next_line = pango_layout_get_line_readonly (
                pl.layout, item.line + 1);
            line_end = pango_layout_line_get_start_index (next_line);
        }

        /* Highlight boxes first, then the text on top. */
        for (auto &seg : pl.segs)
        {
            if (seg.bg.empty ())
                continue;
            if (seg.end <= line_start || seg.start >= line_end)
                continue;

            int s0 = std::max (seg.start, line_start);
            int s1 = std::min (seg.end, line_end);
            if (s1 <= s0)
                continue;

            double x0 = index_x (pl.layout, s0);
            double x1 = index_x (pl.layout, s1);

            GdkRGBA color = rgba_from_hex (seg.bg);
            cairo_set_source_rgba (cr, color.red, color.green, color.blue, 1.0);
            cairo_rectangle (cr, origin_x + x0, item.y,
                             x1 - x0, lr.height > 0 ? lr.height : 12.0);
            cairo_fill (cr);
        }

        for (auto &seg : pl.segs)
        {
            if (seg.end <= line_start || seg.start >= line_end)
                continue;

            int s0 = std::max (seg.start, line_start);
            int s1 = std::min (seg.end, line_end);
            if (s1 <= s0)
                continue;

            double x0 = index_x (pl.layout, s0);
            double x1 = index_x (pl.layout, s1);

            GdkRGBA color = seg.fg.empty () ? rgba_from_hex ("000000")
                                            : rgba_from_hex (seg.fg);

            cairo_save (cr);
            cairo_rectangle (cr, origin_x + x0 - 1.0, item.y - 2.0,
                             (x1 - x0) + 2.0,
                             (lr.height > 0 ? lr.height : 12.0) + 4.0);
            cairo_clip (cr);
            cairo_set_source_rgba (cr, color.red, color.green, color.blue, 1.0);
            cairo_move_to (cr, origin_x, origin_y);
            pango_cairo_show_layout_line (cr, line);
            cairo_restore (cr);
        }
    }
}

/* ---------- print, preview, PDF ---------- */

static GtkPageSetup *make_page_setup ()
{
    GtkPageSetup *setup = gtk_page_setup_new ();

    GtkPaperSize *paper = gtk_paper_size_new (PAPER_NAMES[page.paper]);
    gtk_page_setup_set_paper_size (setup, paper);
    gtk_paper_size_free (paper);

    gtk_page_setup_set_orientation (setup,
        page.landscape ? GTK_PAGE_ORIENTATION_LANDSCAPE
                       : GTK_PAGE_ORIENTATION_PORTRAIT);

    gtk_page_setup_set_top_margin (setup, mm_to_pt (page.mt), GTK_UNIT_POINTS);
    gtk_page_setup_set_bottom_margin (setup, mm_to_pt (page.mb), GTK_UNIT_POINTS);
    gtk_page_setup_set_left_margin (setup, mm_to_pt (page.ml), GTK_UNIT_POINTS);
    gtk_page_setup_set_right_margin (setup, mm_to_pt (page.mr), GTK_UNIT_POINTS);

    return setup;
}

static void on_begin_print (GtkPrintOperation *operation,
                            GtkPrintContext *context, gpointer)
{
    GtkPageSetup *setup = gtk_print_operation_get_default_page_setup (operation);
    double width = gtk_print_context_get_width (context);
    double height = gtk_print_context_get_height (context);

    if (width <= 0 || height <= 0)
    {
        width = gtk_page_setup_get_page_width (setup, GTK_UNIT_POINTS) -
                gtk_page_setup_get_left_margin (setup, GTK_UNIT_POINTS) -
                gtk_page_setup_get_right_margin (setup, GTK_UNIT_POINTS);
        height = gtk_page_setup_get_page_height (setup, GTK_UNIT_POINTS) -
                 gtk_page_setup_get_top_margin (setup, GTK_UNIT_POINTS) -
                 gtk_page_setup_get_bottom_margin (setup, GTK_UNIT_POINTS);
    }

    paginate (width, height);
    gtk_print_operation_set_n_pages (operation, (int) pages.size ());
}

static void on_draw_page (GtkPrintOperation *, GtkPrintContext *context,
                          gint page_number, gpointer)
{
    cairo_t *cr = gtk_print_context_get_cairo_context (context);

    cairo_set_source_rgb (cr, 1, 1, 1);
    cairo_paint (cr);

    draw_page_content (cr, page_number);
}

static void on_end_print (GtkPrintOperation *, GtkPrintContext *, gpointer)
{
    free_layouts ();
}

/* PDF export uses Cairo directly, so the same page layout lands in the file
 * without going through a printer driver. */
static bool export_pdf (const std::string &path, std::string &message,
                        int *page_count)
{
    double paper_w_mm, paper_h_mm;
    paper_size_mm (page.paper, &paper_w_mm, &paper_h_mm);
    if (page.landscape)
        std::swap (paper_w_mm, paper_h_mm);

    double paper_w = mm_to_pt (paper_w_mm);
    double paper_h = mm_to_pt (paper_h_mm);
    double left = mm_to_pt (page.ml);
    double top = mm_to_pt (page.mt);
    double width = paper_w - left - mm_to_pt (page.mr);
    double height = paper_h - top - mm_to_pt (page.mb);

    if (width <= 10 || height <= 10)
    {
        message = "The page margins leave no room for text.";
        return false;
    }

    cairo_surface_t *surface = cairo_pdf_surface_create (path.c_str (),
                                                         paper_w, paper_h);
    cairo_t *cr = cairo_create (surface);

    paginate (width, height);
    if (page_count)
        *page_count = (int) pages.size ();

    if (pages.empty ())
    {
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_paint (cr);
        cairo_show_page (cr);
    }

    for (size_t i = 0; i < pages.size (); i++)
    {
        cairo_save (cr);
        cairo_set_source_rgb (cr, 1, 1, 1);
        cairo_paint (cr);
        cairo_translate (cr, left, top);
        draw_page_content (cr, (int) i);
        cairo_restore (cr);
        cairo_show_page (cr);
    }

    cairo_destroy (cr);
    cairo_surface_finish (surface);
    cairo_status_t status = cairo_surface_status (surface);
    cairo_surface_destroy (surface);
    free_layouts ();

    if (status != CAIRO_STATUS_SUCCESS)
    {
        message = cairo_status_to_string (status);
        return false;
    }
    return true;
}

static void print_output (GtkPrintOperationAction action,
                          const std::string &pdf_path)
{
    GtkPageSetup *setup = make_page_setup ();
    GtkPrintSettings *settings = gtk_print_settings_new ();

    GtkPrintOperation *operation = gtk_print_operation_new ();
    gtk_print_operation_set_unit (operation, GTK_UNIT_POINTS);
    gtk_print_operation_set_default_page_setup (operation, setup);
    gtk_print_operation_set_print_settings (operation, settings);
    gtk_print_operation_set_use_full_page (operation, FALSE);
    gtk_print_operation_set_show_progress (operation, TRUE);

    g_signal_connect (operation, "begin-print", G_CALLBACK (on_begin_print), NULL);
    g_signal_connect (operation, "draw-page", G_CALLBACK (on_draw_page), NULL);
    g_signal_connect (operation, "end-print", G_CALLBACK (on_end_print), NULL);

    if (!pdf_path.empty ())
        gtk_print_operation_set_export_filename (operation, pdf_path.c_str ());

    GError *error = NULL;
    GtkPrintOperationResult result =
        gtk_print_operation_run (operation, action, GTK_WINDOW (window), &error);

    if (result == GTK_PRINT_OPERATION_RESULT_ERROR)
    {
        show_error ("Could not print:\n%s",
                    error ? error->message : "unknown error");
        if (error)
            g_error_free (error);
    }

    g_object_unref (operation);
    g_object_unref (settings);
    g_object_unref (setup);
    free_layouts ();
}

/* ---------- page view in the editor ---------- */

static void apply_editor_style ()
{
    if (!textview)
        return;

    char css[512];
    snprintf (css, sizeof css,
              ".page-view { font-family: \"%s\"; font-size: %.1fpt; }\n",
              base_style.family.c_str (), base_style.size);

    if (!style_provider)
    {
        style_provider = gtk_css_provider_new ();
        gtk_style_context_add_provider_for_screen (gdk_screen_get_default (),
            GTK_STYLE_PROVIDER (style_provider),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    }
    gtk_css_provider_load_from_data (style_provider, css, -1, NULL);
}

static void apply_page_margins ()
{
    if (!textview)
        return;

    if (!show_margins)
    {
        gtk_text_view_set_left_margin (GTK_TEXT_VIEW (textview), 6);
        gtk_text_view_set_right_margin (GTK_TEXT_VIEW (textview), 6);
        gtk_text_view_set_top_margin (GTK_TEXT_VIEW (textview), 4);
        gtk_text_view_set_bottom_margin (GTK_TEXT_VIEW (textview), 4);
    }
    else
    {
        gtk_text_view_set_left_margin (GTK_TEXT_VIEW (textview),
                                       (gint) mm_to_px (page.ml));
        gtk_text_view_set_right_margin (GTK_TEXT_VIEW (textview),
                                        (gint) mm_to_px (page.mr));
        gtk_text_view_set_top_margin (GTK_TEXT_VIEW (textview),
                                      (gint) mm_to_px (page.mt));
        gtk_text_view_set_bottom_margin (GTK_TEXT_VIEW (textview),
                                         (gint) mm_to_px (page.mb));
    }
    gtk_widget_queue_draw (textview);
}

static gboolean on_textview_draw (GtkWidget *widget, cairo_t *cr, gpointer)
{
    if (!show_margins)
        return FALSE;

    GtkAllocation alloc;
    gtk_widget_get_allocation (widget, &alloc);

    double left = mm_to_px (page.ml);
    double right = alloc.width - mm_to_px (page.mr);
    if (right <= left)
        return FALSE;

    const double dash[2] = { 4.0, 4.0 };
    cairo_save (cr);
    cairo_set_source_rgba (cr, 0.55, 0.55, 0.55, 0.7);
    cairo_set_line_width (cr, 1.0);
    cairo_set_dash (cr, dash, 2, 0.0);

    cairo_move_to (cr, left + 0.5, 0);
    cairo_line_to (cr, left + 0.5, alloc.height);
    cairo_move_to (cr, right + 0.5, 0);
    cairo_line_to (cr, right + 0.5, alloc.height);
    cairo_stroke (cr);
    cairo_restore (cr);

    return FALSE;
}

/* ---------- status and title ---------- */

static void update_title ()
{
    std::string name = file_path.empty () ? "Untitled" : base_name (file_path);
    std::string title = name;
    if (gtk_text_buffer_get_modified (buffer))
        title += "*";
    title += " - RTFPad";
    gtk_window_set_title (GTK_WINDOW (window), title.c_str ());
}

static void update_status ()
{
    GtkTextMark *insert = gtk_text_buffer_get_insert (buffer);
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark (buffer, &iter, insert);

    CharStyle style = style_at (&iter);
    if (typing_active)
    {
        style.family = typing_style.family;
        style.size = typing_style.size;
    }
    int paper = page.paper >= 0 && page.paper <= 2 ? page.paper : 0;

    char message[320];
    snprintf (message, sizeof message,
              "Ln %d, Col %d    %s %.1f    %s    margins %.0f/%.0f/%.0f/%.0f mm    %s",
              gtk_text_iter_get_line (&iter) + 1,
              gtk_text_iter_get_line_offset (&iter) + 1,
              style.family.c_str (), style.size,
              PAPER_LABELS[paper],
              page.ml, page.mr, page.mt, page.mb,
              gtk_text_buffer_get_modified (buffer) ? "Modified" : "Saved");

    gtk_statusbar_pop (GTK_STATUSBAR (statusbar), status_context);
    gtk_statusbar_push (GTK_STATUSBAR (statusbar), status_context, message);
}

static void update_format_ui ()
{
    GtkTextIter cursor;
    gtk_text_buffer_get_iter_at_mark (buffer, &cursor,
                                      gtk_text_buffer_get_insert (buffer));
    CharStyle style = style_at (&cursor);

    /* With no selection the combo boxes show the font for text typed next. */
    if (typing_active)
    {
        style.family = typing_style.family;
        style.size = typing_style.size;
    }

    syncing_ui = true;

    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (btn_bold), style.bold);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (btn_italic), style.italic);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (btn_underline), style.underline);
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (btn_strike), style.strike);

    int family_index = find_family (style.family);
    if (family_index < 0)
    {
        font_families.push_back (style.family);
        gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (combo_family),
                                        style.family.c_str ());
        family_index = (int) font_families.size () - 1;
    }
    gtk_combo_box_set_active (GTK_COMBO_BOX (combo_family), family_index);

    gtk_combo_box_text_remove_all (GTK_COMBO_BOX_TEXT (combo_size));

    static const int sizes[] = { 8, 9, 10, 11, 12, 14, 16, 18, 20, 24, 28, 36, 48, 72 };
    int size_index = -1;
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++)
    {
        char label[16];
        snprintf (label, sizeof label, "%d", sizes[i]);
        gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (combo_size), label);
        if (std::fabs (style.size - sizes[i]) < 0.5)
            size_index = (int) i;
    }
    if (size_index < 0)
    {
        char label[16];
        snprintf (label, sizeof label, "%.1f", style.size);
        gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (combo_size), label);
        size_index = (int) (sizeof sizes / sizeof sizes[0]);
    }
    gtk_combo_box_set_active (GTK_COMBO_BOX (combo_size), size_index);

    GdkRGBA color = rgba_from_hex (style.fg.empty () ? "000000" : style.fg);
    gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (btn_color), &color);

    syncing_ui = false;
}

/* ---------- formatting commands ---------- */

static void toggle_style (const char *tag_name)
{
    GtkTextIter start, end;
    if (!target_range (&start, &end))
    {
        set_status_hint ("Select text to change its style.");
        update_format_ui ();
        return;
    }

    CharStyle style = style_at (&start);
    bool on = false;
    if (!strcmp (tag_name, "bold"))
    {
        on = !style.bold;
        style.bold = on;
    }
    else if (!strcmp (tag_name, "italic"))
    {
        on = !style.italic;
        style.italic = on;
    }
    else if (!strcmp (tag_name, "underline"))
    {
        on = !style.underline;
        style.underline = on;
    }
    else if (!strcmp (tag_name, "strike"))
    {
        on = !style.strike;
        style.strike = on;
    }

    apply_style_range (&start, &end, style);
    update_format_ui ();
    update_status ();
}

static void on_bold (GtkWidget *, gpointer) { if (!syncing_ui) toggle_style ("bold"); }
static void on_italic (GtkWidget *, gpointer) { if (!syncing_ui) toggle_style ("italic"); }
static void on_underline (GtkWidget *, gpointer) { if (!syncing_ui) toggle_style ("underline"); }
static void on_strike (GtkWidget *, gpointer) { if (!syncing_ui) toggle_style ("strike"); }

static void on_family_changed (GtkWidget *widget, gpointer)
{
    if (syncing_ui)
        return;

    gchar *family = gtk_combo_box_text_get_active_text (GTK_COMBO_BOX_TEXT (widget));
    if (!family)
        return;

    GtkTextIter start, end;
    if (target_range (&start, &end))
    {
        CharStyle style = style_at (&start);
        style.family = family;
        apply_style_range (&start, &end, style);
    }
    else
    {
        /* Nothing to change: the font applies to the text typed next.  The
         * rest of the document keeps its own fonts. */
        GtkTextIter cursor;
        gtk_text_buffer_get_iter_at_mark (buffer, &cursor,
                                          gtk_text_buffer_get_insert (buffer));
        typing_style = style_at (&cursor);
        typing_style.family = family;
        typing_active = true;
    }

    g_free (family);
    update_format_ui ();
    update_status ();
}

static void on_size_changed (GtkWidget *widget, gpointer)
{
    if (syncing_ui)
        return;

    gchar *text = gtk_combo_box_text_get_active_text (GTK_COMBO_BOX_TEXT (widget));
    if (!text)
        return;

    double size = atof (text);
    g_free (text);
    if (size < 4 || size > 200)
        return;

    GtkTextIter start, end;
    if (target_range (&start, &end))
    {
        CharStyle style = style_at (&start);
        style.size = size;
        apply_style_range (&start, &end, style);
    }
    else
    {
        GtkTextIter cursor;
        gtk_text_buffer_get_iter_at_mark (buffer, &cursor,
                                          gtk_text_buffer_get_insert (buffer));
        typing_style = style_at (&cursor);
        typing_style.size = size;
        typing_active = true;
    }

    update_format_ui ();
    update_status ();
}

static bool set_text_color (const GdkRGBA &color)
{
    GtkTextIter start, end;
    if (!target_range (&start, &end))
    {
        set_status_hint ("Select text to change its colour.");
        return false;
    }

    CharStyle style = style_at (&start);
    style.fg = hex_from_rgba (color);
    apply_style_range (&start, &end, style);
    update_status ();
    return true;
}

static bool set_highlight_color (const GdkRGBA &color)
{
    GtkTextIter start, end;
    if (!target_range (&start, &end))
    {
        set_status_hint ("Select text to highlight it.");
        return false;
    }

    CharStyle style = style_at (&start);
    style.bg = hex_from_rgba (color);
    apply_style_range (&start, &end, style);
    return true;
}

static void on_text_color (GtkColorButton *button, gpointer)
{
    if (syncing_ui)
        return;
    GdkRGBA color;
    gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (button), &color);
    set_text_color (color);
}

static void on_highlight_color (GtkColorButton *button, gpointer)
{
    if (syncing_ui)
        return;
    GdkRGBA color;
    gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (button), &color);
    set_highlight_color (color);
}

static void on_menu_text_color (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_color_chooser_dialog_new ("Text Colour",
                                                      GTK_WINDOW (window));
    GtkTextIter start, end;
    if (target_range (&start, &end))
    {
        CharStyle style = style_at (&start);
        GdkRGBA current = rgba_from_hex (style.fg.empty () ? "000000" : style.fg);
        gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (dialog), &current);
    }

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        GdkRGBA color;
        gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (dialog), &color);
        set_text_color (color);
    }
    gtk_widget_destroy (dialog);
}

static void on_menu_highlight_color (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_color_chooser_dialog_new ("Highlight Colour",
                                                      GTK_WINDOW (window));
    GdkRGBA yellow = rgba_from_hex ("ffff00");
    gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (dialog), &yellow);

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        GdkRGBA color;
        gtk_color_chooser_get_rgba (GTK_COLOR_CHOOSER (dialog), &color);
        set_highlight_color (color);
    }
    gtk_widget_destroy (dialog);
}

static void on_clear_highlight (GtkWidget *, gpointer)
{
    GtkTextIter start, end;
    if (!target_range (&start, &end))
        return;

    CharStyle style = style_at (&start);
    style.bg.clear ();
    apply_style_range (&start, &end, style);
}

static void on_clear_format (GtkWidget *, gpointer)
{
    GtkTextIter start, end;
    if (!target_range (&start, &end))
        return;

    CharStyle style;
    style.family = base_style.family;
    style.size = base_style.size;
    apply_style_range (&start, &end, style);
    update_format_ui ();
    update_status ();
}

static void on_align (GtkWidget *, gpointer data)
{
    int align = GPOINTER_TO_INT (data);

    GtkTextIter start, end;
    if (gtk_text_buffer_get_has_selection (buffer))
        gtk_text_buffer_get_selection_bounds (buffer, &start, &end);
    else
    {
        GtkTextIter cursor;
        gtk_text_buffer_get_iter_at_mark (buffer, &cursor,
                                          gtk_text_buffer_get_insert (buffer));
        start = end = cursor;
        gtk_text_iter_set_line_offset (&start, 0);
        if (!gtk_text_iter_ends_line (&end))
            gtk_text_iter_forward_to_line_end (&end);
    }

    if (gtk_text_iter_compare (&start, &end) == 0)
        return;

    set_paragraph_alignment (&start, &end, align);
}

/* ---------- File menu ---------- */

static bool confirm_discard ()
{
    if (!gtk_text_buffer_get_modified (buffer))
        return true;

    std::string name = file_path.empty () ? "Untitled" : base_name (file_path);
    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
        GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
        "Save the changes to \"%s\"?", name.c_str ());
    gtk_window_set_title (GTK_WINDOW (dialog), "RTFPad");
    gtk_dialog_add_buttons (GTK_DIALOG (dialog),
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Discard", GTK_RESPONSE_NO,
        "_Save", GTK_RESPONSE_YES, NULL);
    gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_YES);

    gint response = gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);

    if (response == GTK_RESPONSE_YES)
        return save_document (false);
    if (response == GTK_RESPONSE_NO)
        return true;
    return false;
}

static void on_new (GtkWidget *, gpointer)
{
    if (!confirm_discard ())
        return;

    reset_buffer ("");
    file_path.clear ();
    page = PageSetup ();
    apply_page_margins ();
    update_title ();
    update_status ();
    update_format_ui ();
}

static void on_open (GtkWidget *, gpointer)
{
    if (!confirm_discard ())
        return;

    std::string path;
    if (choose_open_path (path))
        load_document (path);

    apply_page_margins ();
    update_title ();
    update_status ();
    update_format_ui ();
}

static void on_save (GtkWidget *, gpointer)
{
    if (save_document (false))
    {
        update_title ();
        update_status ();
    }
}

static void on_save_as (GtkWidget *, gpointer)
{
    if (save_document (true))
    {
        update_title ();
        update_status ();
    }
}

static void on_quit (GtkWidget *, gpointer)
{
    if (!confirm_discard ())
        return;
    gtk_widget_destroy (window);
}

/* ---------- page setup ---------- */

static void on_page_setup (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_dialog_new_with_buttons ("Page Setup",
        GTK_WINDOW (window), GTK_DIALOG_MODAL,
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_OK", GTK_RESPONSE_OK, NULL);
    gtk_window_set_default_size (GTK_WINDOW (dialog), 340, -1);

    GtkWidget *grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 6);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 8);
    gtk_container_set_border_width (GTK_CONTAINER (grid), 12);
    gtk_box_pack_start (GTK_BOX (gtk_dialog_get_content_area (GTK_DIALOG (dialog))),
                        grid, TRUE, TRUE, 0);

    GtkWidget *paper_combo = gtk_combo_box_text_new ();
    for (int i = 0; i < 3; i++)
        gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (paper_combo),
                                        PAPER_LABELS[i]);
    gtk_combo_box_set_active (GTK_COMBO_BOX (paper_combo), page.paper);
    gtk_grid_attach (GTK_GRID (grid), gtk_label_new ("Paper size:"), 0, 0, 1, 1);
    gtk_grid_attach (GTK_GRID (grid), paper_combo, 1, 0, 1, 1);

    GtkWidget *landscape = gtk_check_button_new_with_label ("Landscape");
    gtk_toggle_button_set_active (GTK_TOGGLE_BUTTON (landscape), page.landscape);
    gtk_grid_attach (GTK_GRID (grid), landscape, 1, 1, 1, 1);

    GtkWidget *spin[4];
    const char *labels[4] = { "Left margin (mm):", "Right margin (mm):",
                              "Top margin (mm):", "Bottom margin (mm):" };
    double values[4] = { page.ml, page.mr, page.mt, page.mb };
    for (int i = 0; i < 4; i++)
    {
        spin[i] = gtk_spin_button_new_with_range (0, 100, 1);
        gtk_spin_button_set_value (GTK_SPIN_BUTTON (spin[i]), values[i]);
        gtk_grid_attach (GTK_GRID (grid), gtk_label_new (labels[i]), 0, 2 + i, 1, 1);
        gtk_grid_attach (GTK_GRID (grid), spin[i], 1, 2 + i, 1, 1);
    }

    gtk_widget_show_all (dialog);

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        page.paper = gtk_combo_box_get_active (GTK_COMBO_BOX (paper_combo));
        if (page.paper < 0)
            page.paper = 0;
        page.landscape = gtk_toggle_button_get_active (GTK_TOGGLE_BUTTON (landscape));
        page.ml = gtk_spin_button_get_value (GTK_SPIN_BUTTON (spin[0]));
        page.mr = gtk_spin_button_get_value (GTK_SPIN_BUTTON (spin[1]));
        page.mt = gtk_spin_button_get_value (GTK_SPIN_BUTTON (spin[2]));
        page.mb = gtk_spin_button_get_value (GTK_SPIN_BUTTON (spin[3]));

        apply_page_margins ();
        update_status ();
    }

    gtk_widget_destroy (dialog);
}

/* ---------- print, preview, PDF ---------- */

static void on_print (GtkWidget *, gpointer)
{
    print_output (GTK_PRINT_OPERATION_ACTION_PRINT_DIALOG, std::string ());
}

static void on_print_preview (GtkWidget *, gpointer)
{
    print_output (GTK_PRINT_OPERATION_ACTION_PREVIEW, std::string ());
}

static void on_export_pdf (GtkWidget *, gpointer)
{
    std::string suggested = "Untitled.pdf";
    if (!file_path.empty ())
    {
        suggested = base_name (file_path);
        std::string::size_type dot = suggested.find_last_of ('.');
        if (dot != std::string::npos)
            suggested = suggested.substr (0, dot);
        suggested += ".pdf";
    }

    std::string path;
    if (!choose_save_path (path, suggested, "Export PDF", PDF_FILTER, L"pdf"))
        return;

    if (lower_ext (path) != ".pdf")
        path += ".pdf";

    std::string message;
    if (!export_pdf (path, message, NULL))
        show_error ("Could not export the PDF:\n%s", message.c_str ());
}

/* ---------- Edit menu ---------- */

static void on_undo (GtkWidget *, gpointer)
{
    if (undo_stack.empty ())
        return;

    redo_stack.push_back (last_snapshot);
    Snapshot previous = undo_stack.back ();
    undo_stack.pop_back ();
    restore_snapshot (previous);
}

static void on_redo (GtkWidget *, gpointer)
{
    if (redo_stack.empty ())
        return;

    undo_stack.push_back (last_snapshot);
    Snapshot next = redo_stack.back ();
    redo_stack.pop_back ();
    restore_snapshot (next);
}

static void on_cut (GtkWidget *, gpointer)
{
    gtk_text_buffer_cut_clipboard (buffer,
        gtk_clipboard_get (GDK_SELECTION_CLIPBOARD),
        gtk_text_view_get_editable (GTK_TEXT_VIEW (textview)));
}

static void on_copy (GtkWidget *, gpointer)
{
    gtk_text_buffer_copy_clipboard (buffer, gtk_clipboard_get (GDK_SELECTION_CLIPBOARD));
}

static void on_paste (GtkWidget *, gpointer)
{
    gtk_text_buffer_paste_clipboard (buffer,
        gtk_clipboard_get (GDK_SELECTION_CLIPBOARD), NULL,
        gtk_text_view_get_editable (GTK_TEXT_VIEW (textview)));
}

static void on_delete (GtkWidget *, gpointer)
{
    if (gtk_text_buffer_get_has_selection (buffer))
        gtk_text_buffer_delete_selection (buffer, TRUE,
            gtk_text_view_get_editable (GTK_TEXT_VIEW (textview)));
}

static void on_select_all (GtkWidget *, gpointer)
{
    GtkTextIter start, end;
    gtk_text_buffer_get_bounds (buffer, &start, &end);
    gtk_text_buffer_select_range (buffer, &start, &end);
}

/* ---------- Search ---------- */

static void find_next ()
{
    const char *needle = gtk_entry_get_text (GTK_ENTRY (find_entry));
    if (!needle || !*needle)
        return;

    GtkTextSearchFlags flags = (GtkTextSearchFlags)
        (GTK_TEXT_SEARCH_VISIBLE_ONLY | GTK_TEXT_SEARCH_TEXT_ONLY |
         GTK_TEXT_SEARCH_CASE_INSENSITIVE);

    GtkTextIter start, match_start, match_end;
    GtkTextMark *insert = gtk_text_buffer_get_insert (buffer);
    gtk_text_buffer_get_iter_at_mark (buffer, &start, insert);

    if (!gtk_text_iter_forward_search (&start, needle, flags,
                                       &match_start, &match_end, NULL))
    {
        gtk_text_buffer_get_start_iter (buffer, &start);
        if (!gtk_text_iter_forward_search (&start, needle, flags,
                                           &match_start, &match_end, NULL))
            return;
    }

    gtk_text_buffer_select_range (buffer, &match_start, &match_end);
    gtk_text_view_scroll_to_iter (GTK_TEXT_VIEW (textview), &match_start,
                                  0.0, TRUE, 0.5, 0.5);
}

static void on_find_next (GtkWidget *, gpointer)
{
    find_next ();
}

static void show_find_bar (bool show)
{
    if (show)
    {
        gtk_widget_show (find_bar);
        gtk_widget_grab_focus (find_entry);
        gtk_editable_select_region (GTK_EDITABLE (find_entry), 0, -1);
    }
    else
    {
        gtk_widget_hide (find_bar);
        gtk_widget_grab_focus (textview);
    }
}

static void on_find (GtkWidget *, gpointer) { show_find_bar (true); }
static void on_find_activate (GtkWidget *, gpointer) { find_next (); }
static void on_find_stop (GtkWidget *, gpointer) { show_find_bar (false); }

/* ---------- View menu ---------- */

static void on_word_wrap (GtkCheckMenuItem *item, gpointer)
{
    gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (textview),
        gtk_check_menu_item_get_active (item) ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
}

static void on_show_margins (GtkCheckMenuItem *item, gpointer)
{
    show_margins = gtk_check_menu_item_get_active (item);
    apply_page_margins ();
}

static void on_font (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_font_chooser_dialog_new ("Default Font",
                                                     GTK_WINDOW (window));

    char spec[256];
    snprintf (spec, sizeof spec, "%s %.1f", base_style.family.c_str (),
              base_style.size);
    gtk_font_chooser_set_font (GTK_FONT_CHOOSER (dialog), spec);

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        gchar *font = gtk_font_chooser_get_font (GTK_FONT_CHOOSER (dialog));
        if (font)
        {
            PangoFontDescription *desc = pango_font_description_from_string (font);
            const char *family = pango_font_description_get_family (desc);
            int size = pango_font_description_get_size (desc);
            if (family)
                base_style.family = family;
            if (size > 0)
                base_style.size = size / (double) PANGO_SCALE;
            pango_font_description_free (desc);
            g_free (font);

            apply_editor_style ();
            update_status ();
            update_format_ui ();
        }
    }

    gtk_widget_destroy (dialog);
}

/* ---------- Help ---------- */

static void on_about (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog),
                                       "RTFPad");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "2.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
        "A small rich text editor in the spirit of Leafpad and Mousepad. "
        "Bold, italic, underline, strikethrough, font, size, colour, "
        "highlight and alignment are saved in RTF files together with the "
        "paper size and page margins. Print preview, printing and PDF export "
        "use the same page layout. A document can hold many fonts: select "
        "text and pick a font, or pick a font with no selection to set the "
        "font of the text typed next. When no text is selected, a format "
        "command applies to the word under the cursor.");
    gtk_about_dialog_set_license_type (GTK_ABOUT_DIALOG (dialog), GTK_LICENSE_GPL_2_0);
    gtk_window_set_transient_for (GTK_WINDOW (dialog), GTK_WINDOW (window));
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
}

/* ---------- window ---------- */

static void on_modified_changed (GtkTextBuffer *, gpointer)
{
    update_title ();
    update_status ();
}

static void on_cursor_moved (GtkTextBuffer *, GtkTextIter *, GtkTextMark *, gpointer)
{
    /* A new place in the text drops the "font for the next words" choice, so
     * typing continues in the font of the text around the cursor. */
    if (!insert_guard)
        typing_active = false;

    update_status ();
    update_format_ui ();
}

static void on_buffer_edited (GtkTextBuffer *, gpointer)
{
    if (undo_busy)
        return;

    gtk_text_buffer_set_modified (buffer, TRUE);
    record_snapshot ();
}

/* When the user picked a font with nothing selected, the text typed next
 * gets that font.  This keeps several fonts in one document. */
static void on_insert_start (GtkTextBuffer *, GtkTextIter *location,
                             gchar *text, gint len, gpointer)
{
    if (!typing_active || !text || len <= 0)
        return;

    insert_guard = true;
    insert_offset = gtk_text_iter_get_offset (location);
    insert_length = (int) g_utf8_strlen (text, len);
    begin_edit ();
}

static void on_insert_finish (GtkTextBuffer *, GtkTextIter *, gchar *, gint,
                              gpointer)
{
    if (!insert_guard)
        return;

    insert_guard = false;
    if (typing_active && insert_length > 0)
        apply_style_offsets (insert_offset, insert_offset + insert_length,
                             typing_style);
    insert_length = 0;
    end_edit ();
}

static GtkWidget *add_menu (GtkWidget *menu_bar, const char *label)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic (label);
    GtkWidget *menu = gtk_menu_new ();
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (item), menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu_bar), item);
    return menu;
}

static GtkWidget *add_menu_item (GtkWidget *menu, const char *label,
                                 GCallback callback, gpointer data = NULL)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic (label);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
    if (callback)
        g_signal_connect (item, "activate", callback, data);
    return item;
}

static gboolean on_delete_event (GtkWidget *, GdkEvent *, gpointer)
{
    return confirm_discard () ? FALSE : TRUE;
}

static GtkWidget *tool_button (GtkWidget *box, const char *label,
                               const char *tooltip)
{
    GtkWidget *button = gtk_toggle_button_new_with_label (label);
    gtk_widget_set_tooltip_text (button, tooltip);
    gtk_box_pack_start (GTK_BOX (box), button, FALSE, FALSE, 0);
    return button;
}

/* ---------- self test ---------- */

static int run_selftest (const char *rtf_path, const char *pdf_path)
{
    int failures = 0;
    auto check = [&] (bool ok, const char *what)
    {
        printf ("%s: %s\n", ok ? "ok  " : "FAIL", what);
        if (!ok)
            failures++;
    };

    /* Build a small rich document. */
    reset_buffer ("Title line\nBold and italic text\nColoured text\nCentred line\n");
    page.paper = 0;
    page.ml = 25; page.mr = 25; page.mt = 20; page.mb = 20;

    GtkTextIter a, b;
    gtk_text_buffer_get_iter_at_offset (buffer, &a, 0);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 10);
    CharStyle title;
    title.size = 20;
    title.bold = true;
    apply_style_range (&a, &b, title);

    gtk_text_buffer_get_iter_at_offset (buffer, &a, 11);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 15);
    CharStyle bold;
    bold.bold = true;
    apply_style_range (&a, &b, bold);

    gtk_text_buffer_get_iter_at_offset (buffer, &a, 20);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 24);
    CharStyle italic;
    italic.italic = true;
    italic.underline = true;
    apply_style_range (&a, &b, italic);

    gtk_text_buffer_get_iter_at_offset (buffer, &a, 36);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 43);
    CharStyle red;
    red.fg = "cc0000";
    red.bg = "ffff00";
    apply_style_range (&a, &b, red);

    gtk_text_buffer_get_iter_at_offset (buffer, &a, 46);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 58);
    set_paragraph_alignment (&a, &b, 1);

    std::string before = buffer_text ();

    /* Write RTF. */
    std::string rtf = rtf_from_buffer ();
    check (rtf.compare (0, 5, "{\\rtf") == 0, "RTF header written");
    check (rtf.find ("\\fonttbl") != std::string::npos, "font table written");
    check (rtf.find ("\\colortbl") != std::string::npos, "colour table written");
    check (rtf.find ("\\paperw") != std::string::npos, "paper size written");
    check (rtf.find ("\\margl") != std::string::npos, "margins written");
    check (rtf.find ("\\b1") != std::string::npos, "bold written");
    check (rtf.find ("\\fs40") != std::string::npos, "20 pt size written");
    check (rtf.find ("\\qc") != std::string::npos, "centre alignment written");

    GError *error = NULL;
    check (g_file_set_contents (rtf_path, rtf.data (), (gssize) rtf.size (), &error),
           "RTF file written");

    /* Read it back. */
    gchar *contents = NULL;
    gsize length = 0;
    check (g_file_get_contents (rtf_path, &contents, &length, &error),
           "RTF file read");
    std::string reloaded = contents ? std::string (contents, length) : "";
    g_free (contents);

    RtfParse doc;
    check (parse_rtf (reloaded, doc), "RTF parsed");
    check (doc.text == before, "text round trip");
    check (doc.runs.size () >= 5, "formatting runs found");
    check (std::fabs (doc.page.ml - 25.0) < 0.5, "left margin round trip");
    check (std::fabs (doc.page.mb - 20.0) < 0.5, "bottom margin round trip");
    check (doc.page.paper == 0, "paper size round trip");

    bool found_bold = false, found_red = false, found_big = false;
    for (auto &run : doc.runs)
    {
        if (run.style.bold && std::fabs (run.style.size - 20.0) < 0.1)
            found_big = true;
        if (run.style.bold && std::fabs (run.style.size - 11.0) < 0.1)
            found_bold = true;
        if (run.style.fg == "cc0000" && run.style.bg == "ffff00")
            found_red = true;
    }
    check (found_big, "bold 20 pt style round trip");
    check (found_bold, "bold 11 pt style round trip");
    check (found_red, "colour and highlight round trip");

    bool found_centre = false;
    for (auto &para : doc.paras)
        if (para.align == 1)
            found_centre = true;
    check (found_centre, "centre alignment round trip");

    /* Unicode and the \'hh escape. */
    RtfParse unicode_doc;
    std::string unicode_rtf =
        "{\\rtf1\\ansi\\uc1\\'43af\\'e9 \\u233?\\u8364? end}";
    check (parse_rtf (unicode_rtf, unicode_doc), "unicode RTF parsed");
    check (unicode_doc.text == "Caf\xC3\xA9 \xC3\xA9\xE2\x82\xAC end",
           "unicode escapes decoded");

    /* A \* destination group must not add text (Word files are full of them). */
    RtfParse star_doc;
    std::string star_rtf =
        "{\\rtf1\\ansi{\\*\\generator Riched20 10.0;}Hello\\par}";
    check (parse_rtf (star_rtf, star_doc), "RTF with a \\* group parsed");
    check (star_doc.text == "Hello", "\\* group text is not shown");

    /* Apply the parsed document and check the buffer again. */
    apply_parsed (doc);
    check (buffer_text () == before, "buffer restored from RTF");

    GtkTextIter probe;
    gtk_text_buffer_get_iter_at_offset (buffer, &probe, 1);
    CharStyle s = style_at (&probe);
    check (s.bold && std::fabs (s.size - 20.0) < 0.1, "title tag applied");

    /* PDF export. */
    std::string pdf_message;
    int page_count = 0;
    bool exported = export_pdf (pdf_path, pdf_message, &page_count);
    check (exported, "PDF export ran");
    if (!exported)
        printf ("     PDF error: %s\n", pdf_message.c_str ());
    check (page_count == 1, "one page laid out");

    gchar *pdf = NULL;
    gsize pdf_len = 0;
    bool pdf_ok = g_file_get_contents (pdf_path, &pdf, &pdf_len, &error);
    g_free (pdf);
    check (pdf_ok && pdf_len > 1000, "PDF file written and not empty");
    if (pdf_ok)
        printf ("     PDF size: %lu bytes, pages: %d\n",
                (unsigned long) pdf_len, page_count);

    /* A long document must run onto more than one page. */
    std::string many;
    for (int i = 0; i < 120; i++)
        many += "Line of text that fills the page.\n";
    reset_buffer (many);
    int multi = 0;
    std::string multi_path = std::string (pdf_path) + ".long.pdf";
    bool multi_ok = export_pdf (multi_path, pdf_message, &multi);
    check (multi_ok && multi > 1, "long document spans several pages");
    printf ("     pages for 120 lines: %d\n", multi);

    /* Two fonts in one document. */
    reset_buffer ("Alpha text\nBeta text\n");
    page = PageSetup ();

    gtk_text_buffer_get_iter_at_offset (buffer, &a, 0);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 5);
    CharStyle arial;
    arial.family = "Arial";
    apply_style_range (&a, &b, arial);

    gtk_text_buffer_get_iter_at_offset (buffer, &a, 11);
    gtk_text_buffer_get_iter_at_offset (buffer, &b, 15);
    CharStyle georgia;
    georgia.family = "Georgia";
    georgia.size = 16;
    apply_style_range (&a, &b, georgia);

    std::string mixed = rtf_from_buffer ();
    check (mixed.find ("Arial") != std::string::npos &&
           mixed.find ("Georgia") != std::string::npos,
           "two font names written to the RTF");

    RtfParse mixed_doc;
    check (parse_rtf (mixed, mixed_doc), "mixed font RTF parsed");

    bool run_arial = false, run_georgia = false;
    for (auto &run : mixed_doc.runs)
    {
        if (run.start == 0 && run.style.family == "Arial")
            run_arial = true;
        if (run.style.family == "Georgia" &&
            std::fabs (run.style.size - 16.0) < 0.1)
            run_georgia = true;
    }
    check (run_arial, "first run keeps Arial after the round trip");
    check (run_georgia, "second run keeps Georgia 16 pt after the round trip");

    apply_parsed (mixed_doc);
    GtkTextIter probe2;
    gtk_text_buffer_get_iter_at_offset (buffer, &probe2, 1);
    check (style_at (&probe2).family == "Arial", "Arial in the first word");
    gtk_text_buffer_get_iter_at_offset (buffer, &probe2, 11);
    check (style_at (&probe2).family == "Georgia", "Georgia in the second word");

    std::string mixed_path = std::string (pdf_path) + ".fonts.pdf";
    int mixed_pages = 0;
    check (export_pdf (mixed_path, pdf_message, &mixed_pages),
           "mixed font PDF exported");

    /* A font picked with nothing selected applies to the text typed next. */
    reset_buffer ("");
    typing_style = CharStyle ();
    typing_style.family = "Courier New";
    typing_style.size = 14;
    typing_active = true;

    GtkTextIter typed_at;
    gtk_text_buffer_get_end_iter (buffer, &typed_at);
    gtk_text_buffer_insert (buffer, &typed_at, "Typed", -1);

    gtk_text_buffer_get_iter_at_offset (buffer, &typed_at, 1);
    CharStyle typed = style_at (&typed_at);
    check (typed.family == "Courier New", "typed text takes the chosen font");
    check (std::fabs (typed.size - 14.0) < 0.1, "typed text takes the chosen size");
    typing_active = false;

    printf ("%s\n", failures == 0 ? "SELFTEST OK" : "SELFTEST FAILED");
    return failures == 0 ? 0 : 1;
}

/* ---------- main ---------- */

int main (int argc, char *argv[])
{
    bool selftest = argc > 1 && !strcmp (argv[1], "--selftest");

    /* A display is needed for the editor window.  The self test also runs
     * without one, so the file code can be checked on a build machine. */
    bool has_display = gtk_init_check (&argc, &argv);
    if (!has_display)
    {
        if (!selftest)
        {
            fprintf (stderr, "This program needs a display to run.\n");
            return 1;
        }

        buffer = gtk_text_buffer_new (NULL);

        /* The window code connects these; the self test needs them too. */
        g_signal_connect (buffer, "insert-text",
                          G_CALLBACK (on_insert_start), NULL);
        g_signal_connect_after (buffer, "insert-text",
                                G_CALLBACK (on_insert_finish), NULL);

        const char *rtf_path = argc > 2 ? argv[2] : "/tmp/rtfpad_selftest.rtf";
        const char *pdf_path = argc > 3 ? argv[3] : "/tmp/rtfpad_selftest.pdf";
        int result = run_selftest (rtf_path, pdf_path);
        g_object_unref (buffer);
        return result;
    }

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Untitled - RTFPad");
    gtk_window_set_default_size (GTK_WINDOW (window), 900, 640);
    gtk_window_set_position (GTK_WINDOW (window), GTK_WIN_POS_CENTER);
    g_signal_connect (window, "delete-event", G_CALLBACK (on_delete_event), NULL);
    g_signal_connect (window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

    GtkAccelGroup *accel = gtk_accel_group_new ();
    gtk_window_add_accel_group (GTK_WINDOW (window), accel);

    GtkWidget *main_box = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);

    /* ---- menus ---- */
    GtkWidget *menu_bar = gtk_menu_bar_new ();
    gtk_box_pack_start (GTK_BOX (main_box), menu_bar, FALSE, FALSE, 0);
    GtkWidget *item;

    GtkWidget *file_menu = add_menu (menu_bar, "_File");
    item = add_menu_item (file_menu, "_New", G_CALLBACK (on_new));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_N,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (file_menu, "_Open...", G_CALLBACK (on_open));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_O,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (file_menu, "_Save", G_CALLBACK (on_save));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_S,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (file_menu, "Save _As...", G_CALLBACK (on_save_as));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_S,
                                (GdkModifierType) (GDK_CONTROL_MASK | GDK_SHIFT_MASK),
                                GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());
    item = add_menu_item (file_menu, "Page Set_up...", G_CALLBACK (on_page_setup));
    item = add_menu_item (file_menu, "Print Pre_view", G_CALLBACK (on_print_preview));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_P,
                                (GdkModifierType) (GDK_CONTROL_MASK | GDK_SHIFT_MASK),
                                GTK_ACCEL_VISIBLE);
    item = add_menu_item (file_menu, "_Print...", G_CALLBACK (on_print));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_P,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (file_menu, "Export _PDF...", G_CALLBACK (on_export_pdf));
    gtk_menu_shell_append (GTK_MENU_SHELL (file_menu), gtk_separator_menu_item_new ());
    item = add_menu_item (file_menu, "_Quit", G_CALLBACK (on_quit));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_Q,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);

    GtkWidget *edit_menu = add_menu (menu_bar, "_Edit");
    item = add_menu_item (edit_menu, "_Undo", G_CALLBACK (on_undo));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_Z,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (edit_menu, "_Redo", G_CALLBACK (on_redo));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_Y,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    gtk_menu_shell_append (GTK_MENU_SHELL (edit_menu), gtk_separator_menu_item_new ());
    item = add_menu_item (edit_menu, "Cu_t", G_CALLBACK (on_cut));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_X,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (edit_menu, "_Copy", G_CALLBACK (on_copy));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_C,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (edit_menu, "_Paste", G_CALLBACK (on_paste));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_V,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    add_menu_item (edit_menu, "_Delete", G_CALLBACK (on_delete));
    gtk_menu_shell_append (GTK_MENU_SHELL (edit_menu), gtk_separator_menu_item_new ());
    item = add_menu_item (edit_menu, "Select _All", G_CALLBACK (on_select_all));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_A,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);

    GtkWidget *format_menu = add_menu (menu_bar, "F_ormat");
    item = add_menu_item (format_menu, "_Bold", G_CALLBACK (on_bold));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_B,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (format_menu, "_Italic", G_CALLBACK (on_italic));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_I,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (format_menu, "_Underline", G_CALLBACK (on_underline));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_U,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (format_menu, "_Strikethrough", G_CALLBACK (on_strike));
    gtk_menu_shell_append (GTK_MENU_SHELL (format_menu), gtk_separator_menu_item_new ());
    add_menu_item (format_menu, "Text _Colour...", G_CALLBACK (on_menu_text_color));
    add_menu_item (format_menu, "_Highlight Colour...",
                   G_CALLBACK (on_menu_highlight_color));
    add_menu_item (format_menu, "No _Highlight", G_CALLBACK (on_clear_highlight));
    gtk_menu_shell_append (GTK_MENU_SHELL (format_menu), gtk_separator_menu_item_new ());
    add_menu_item (format_menu, "Align _Left", G_CALLBACK (on_align), GINT_TO_POINTER (0));
    add_menu_item (format_menu, "Align _Centre", G_CALLBACK (on_align), GINT_TO_POINTER (1));
    add_menu_item (format_menu, "Align _Right", G_CALLBACK (on_align), GINT_TO_POINTER (2));
    add_menu_item (format_menu, "Align _Justify", G_CALLBACK (on_align), GINT_TO_POINTER (3));
    gtk_menu_shell_append (GTK_MENU_SHELL (format_menu), gtk_separator_menu_item_new ());
    add_menu_item (format_menu, "_Clear Formatting", G_CALLBACK (on_clear_format));

    GtkWidget *search_menu = add_menu (menu_bar, "_Search");
    item = add_menu_item (search_menu, "_Find...", G_CALLBACK (on_find));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_F,
                                GDK_CONTROL_MASK, GTK_ACCEL_VISIBLE);
    item = add_menu_item (search_menu, "Find _Next", G_CALLBACK (on_find_next));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_F3,
                                (GdkModifierType) 0, GTK_ACCEL_VISIBLE);

    GtkWidget *view_menu = add_menu (menu_bar, "_View");
    wrap_item = gtk_check_menu_item_new_with_mnemonic ("_Word Wrap");
    gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (wrap_item), TRUE);
    gtk_menu_shell_append (GTK_MENU_SHELL (view_menu), wrap_item);
    g_signal_connect (wrap_item, "toggled", G_CALLBACK (on_word_wrap), NULL);

    margin_item = gtk_check_menu_item_new_with_mnemonic ("Show Page _Margins");
    gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (margin_item), TRUE);
    gtk_menu_shell_append (GTK_MENU_SHELL (view_menu), margin_item);
    g_signal_connect (margin_item, "toggled", G_CALLBACK (on_show_margins), NULL);

    gtk_menu_shell_append (GTK_MENU_SHELL (view_menu), gtk_separator_menu_item_new ());
    add_menu_item (view_menu, "_Font...", G_CALLBACK (on_font));

    GtkWidget *help_menu = add_menu (menu_bar, "_Help");
    item = add_menu_item (help_menu, "_About", G_CALLBACK (on_about));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_F1,
                                (GdkModifierType) 0, GTK_ACCEL_VISIBLE);

    /* ---- formatting toolbar ---- */
    GtkWidget *toolbar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width (GTK_CONTAINER (toolbar), 4);
    gtk_box_pack_start (GTK_BOX (main_box), toolbar, FALSE, FALSE, 0);

    btn_bold = tool_button (toolbar, "B", "Bold (Ctrl+B)");
    g_signal_connect (btn_bold, "toggled", G_CALLBACK (on_bold), NULL);
    btn_italic = tool_button (toolbar, "I", "Italic (Ctrl+I)");
    g_signal_connect (btn_italic, "toggled", G_CALLBACK (on_italic), NULL);
    btn_underline = tool_button (toolbar, "U", "Underline (Ctrl+U)");
    g_signal_connect (btn_underline, "toggled", G_CALLBACK (on_underline), NULL);
    btn_strike = tool_button (toolbar, "S", "Strikethrough");
    g_signal_connect (btn_strike, "toggled", G_CALLBACK (on_strike), NULL);

    gtk_box_pack_start (GTK_BOX (toolbar), gtk_separator_new (GTK_ORIENTATION_VERTICAL),
                        FALSE, FALSE, 2);

    combo_family = gtk_combo_box_text_new ();
    gtk_widget_set_tooltip_text (combo_family, "Font of the selection or of the text typed next");
    gtk_box_pack_start (GTK_BOX (toolbar), combo_family, FALSE, FALSE, 0);
    g_signal_connect (combo_family, "changed", G_CALLBACK (on_family_changed), NULL);
    build_font_list ();
    populate_font_combo ();

    combo_size = gtk_combo_box_text_new ();
    gtk_widget_set_tooltip_text (combo_size, "Font size");
    gtk_box_pack_start (GTK_BOX (toolbar), combo_size, FALSE, FALSE, 0);
    g_signal_connect (combo_size, "changed", G_CALLBACK (on_size_changed), NULL);

    gtk_box_pack_start (GTK_BOX (toolbar), gtk_separator_new (GTK_ORIENTATION_VERTICAL),
                        FALSE, FALSE, 2);

    btn_color = gtk_color_button_new ();
    gtk_widget_set_tooltip_text (btn_color, "Text colour");
    gtk_color_chooser_set_use_alpha (GTK_COLOR_CHOOSER (btn_color), FALSE);
    gtk_box_pack_start (GTK_BOX (toolbar), btn_color, FALSE, FALSE, 0);
    g_signal_connect (btn_color, "color-set", G_CALLBACK (on_text_color), NULL);

    btn_highlight = gtk_color_button_new ();
    gtk_widget_set_tooltip_text (btn_highlight, "Highlight colour");
    gtk_color_chooser_set_use_alpha (GTK_COLOR_CHOOSER (btn_highlight), FALSE);
    GdkRGBA yellow = rgba_from_hex ("ffff00");
    gtk_color_chooser_set_rgba (GTK_COLOR_CHOOSER (btn_highlight), &yellow);
    gtk_box_pack_start (GTK_BOX (toolbar), btn_highlight, FALSE, FALSE, 0);
    g_signal_connect (btn_highlight, "color-set", G_CALLBACK (on_highlight_color), NULL);

    gtk_box_pack_start (GTK_BOX (toolbar), gtk_separator_new (GTK_ORIENTATION_VERTICAL),
                        FALSE, FALSE, 2);

    GtkWidget *align_box = gtk_button_box_new (GTK_ORIENTATION_HORIZONTAL);
    gtk_button_box_set_layout (GTK_BUTTON_BOX (align_box), GTK_BUTTONBOX_START);
    gtk_box_set_spacing (GTK_BOX (align_box), 2);
    gtk_box_pack_start (GTK_BOX (toolbar), align_box, FALSE, FALSE, 0);

    static const char *align_labels[4] = { "Left", "Centre", "Right", "Justify" };
    for (int i = 0; i < 4; i++)
    {
        GtkWidget *button = gtk_button_new_with_label (align_labels[i]);
        gtk_widget_set_tooltip_text (button, "Align paragraph");
        gtk_container_add (GTK_CONTAINER (align_box), button);
        g_signal_connect (button, "clicked", G_CALLBACK (on_align),
                          GINT_TO_POINTER (i));
    }

    /* ---- text view ---- */
    textview = gtk_text_view_new ();
    buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (textview));
    gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (textview), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_pixels_above_lines (GTK_TEXT_VIEW (textview), 1);

    gtk_style_context_add_class (gtk_widget_get_style_context (textview),
                                 "page-view");
    apply_editor_style ();
    apply_page_margins ();
    g_signal_connect_after (textview, "draw", G_CALLBACK (on_textview_draw), NULL);

    GtkWidget *scrolled = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scrolled),
                                    GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add (GTK_CONTAINER (scrolled), textview);
    gtk_box_pack_start (GTK_BOX (main_box), scrolled, TRUE, TRUE, 0);

    /* ---- search bar ---- */
    find_bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width (GTK_CONTAINER (find_bar), 4);
    gtk_box_pack_start (GTK_BOX (find_bar), gtk_label_new ("Find:"), FALSE, FALSE, 0);

    find_entry = gtk_search_entry_new ();
    gtk_box_pack_start (GTK_BOX (find_bar), find_entry, TRUE, TRUE, 0);
    g_signal_connect (find_entry, "activate", G_CALLBACK (on_find_activate), NULL);
    g_signal_connect (find_entry, "stop-search", G_CALLBACK (on_find_stop), NULL);

    GtkWidget *find_button = gtk_button_new_with_label ("Find Next");
    gtk_box_pack_start (GTK_BOX (find_bar), find_button, FALSE, FALSE, 0);
    g_signal_connect (find_button, "clicked", G_CALLBACK (on_find_next), NULL);

    gtk_box_pack_start (GTK_BOX (main_box), find_bar, FALSE, FALSE, 0);
    gtk_widget_hide (find_bar);

    /* ---- status bar ---- */
    statusbar = gtk_statusbar_new ();
    status_context = gtk_statusbar_get_context_id (GTK_STATUSBAR (statusbar), "editor");
    gtk_box_pack_end (GTK_BOX (main_box), statusbar, FALSE, FALSE, 0);

    g_signal_connect (buffer, "modified-changed",
                      G_CALLBACK (on_modified_changed), NULL);
    g_signal_connect (buffer, "mark-set", G_CALLBACK (on_cursor_moved), NULL);
    g_signal_connect (buffer, "changed", G_CALLBACK (on_buffer_edited), NULL);
    g_signal_connect (buffer, "apply-tag", G_CALLBACK (on_buffer_edited), NULL);
    g_signal_connect (buffer, "remove-tag", G_CALLBACK (on_buffer_edited), NULL);
    g_signal_connect (buffer, "insert-text", G_CALLBACK (on_insert_start), NULL);
    g_signal_connect_after (buffer, "insert-text",
                            G_CALLBACK (on_insert_finish), NULL);

    gtk_container_add (GTK_CONTAINER (window), main_box);
    gtk_widget_show_all (window);
    gtk_widget_hide (find_bar);
    gtk_widget_grab_focus (textview);

    update_title ();
    update_status ();
    update_format_ui ();

    if (selftest)
    {
        const char *rtf_path = argc > 2 ? argv[2] : "/tmp/rtfpad_selftest.rtf";
        const char *pdf_path = argc > 3 ? argv[3] : "/tmp/rtfpad_selftest.pdf";
        int result = run_selftest (rtf_path, pdf_path);
        gtk_widget_destroy (window);
        return result;
    }

    if (argc > 1)
    {
        gchar *utf8 = g_filename_to_utf8 (argv[1], -1, NULL, NULL, NULL);
        load_document (utf8 ? utf8 : argv[1]);
        g_free (utf8);
        apply_page_margins ();
        update_title ();
        update_status ();
        update_format_ui ();
    }

    gtk_main ();
    return 0;
}
