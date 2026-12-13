/*
 * charmap - the Character Map (Zeichentabelle).
 *
 * A port of the MATE character map to this shell's GTK3 setup: pick a font and
 * a Unicode block, click a character, then either copy it or append it to the
 * "Characters to copy" line.  Every character is a normal GTK button, so the
 * window follows the active theme like the rest of the shell.
 */
#include "gtkui.h"

#include <gtk/gtk.h>
#include <string.h>

typedef struct {
    const char *name;
    gunichar first;
    gunichar last;
} CharBlock;

/* The usual starting points of a character map.  Ranges stop before the
 * control characters and never include a surrogate. */
static const CharBlock blocks[] = {
    { "Basic Latin",            0x0020, 0x007E },
    { "Latin-1 Supplement",     0x00A0, 0x00FF },
    { "Latin Extended-A",       0x0100, 0x017F },
    { "Latin Extended-B",       0x0180, 0x024F },
    { "Greek",                  0x0370, 0x03FF },
    { "Cyrillic",               0x0400, 0x04FF },
    { "Hebrew",                 0x0590, 0x05FF },
    { "Arabic",                 0x0600, 0x06FF },
    { "General Punctuation",    0x2000, 0x206F },
    { "Currency Symbols",       0x20A0, 0x20BF },
    { "Letterlike Symbols",     0x2100, 0x214F },
    { "Arrows",                 0x2190, 0x21FF },
    { "Mathematical Operators", 0x2200, 0x22FF },
    { "Box Drawing",            0x2500, 0x257F },
    { "Block Elements",         0x2580, 0x259F },
    { "Geometric Shapes",       0x25A0, 0x25FF },
    { "Miscellaneous Symbols",  0x2600, 0x26FF },
    { "Dingbats",               0x2700, 0x27BF },
};

#define BLOCK_COLUMNS 16

static GtkWidget *window = NULL;
static GtkWidget *grid = NULL;
static GtkWidget *font_button = NULL;
static GtkWidget *block_combo = NULL;
static GtkWidget *preview_label = NULL;
static GtkWidget *info_label = NULL;
static GtkWidget *entry = NULL;
static GtkWidget *select_button = NULL;
static GtkWidget *copy_button = NULL;

static gunichar selected_char = 0;

/* Family and size of the current font, kept so the preview can use the same
 * face at a larger size.  Empty until the font button reports its value. */
static gchar *font_family = NULL;

/* Apply only a font family (plus an optional size) to a label without going
 * through the deprecated gtk_widget_override_font(). */
static void
apply_label_font (GtkWidget *label, const char *family, int point_size)
{
    if (!label || !GTK_IS_LABEL (label))
        return;

    PangoAttrList *attrs = pango_attr_list_new ();

    if (family && *family)
        pango_attr_list_insert (attrs, pango_attr_family_new (family));
    if (point_size > 0)
        pango_attr_list_insert (attrs, pango_attr_size_new (point_size * PANGO_SCALE));

    gtk_label_set_attributes (GTK_LABEL (label), attrs);
    pango_attr_list_unref (attrs);
}

static const CharBlock *
active_block (void)
{
    gint index = block_combo ? gtk_combo_box_get_active (GTK_COMBO_BOX (block_combo)) : 0;

    if (index < 0 || index >= (gint) G_N_ELEMENTS (blocks))
        index = 0;

    return &blocks[index];
}

static void
update_selection (void)
{
    gchar utf8[8] = { 0 };

    if (!selected_char)
        return;

    g_unichar_to_utf8 (selected_char, utf8);

    gtk_label_set_text (GTK_LABEL (preview_label), utf8);
    apply_label_font (preview_label, font_family, 48);

    gchar *text = g_strdup_printf ("U+%04X \xC2\xB7 %u decimal",
                                   (unsigned) selected_char,
                                   (unsigned) selected_char);
    gtk_label_set_text (GTK_LABEL (info_label), text);
    g_free (text);

    gtk_widget_set_sensitive (select_button, TRUE);
    gtk_widget_set_sensitive (copy_button, TRUE);
}

static void
on_char_clicked (GtkButton *button, gpointer user_data)
{
    (void) user_data;

    selected_char = (gunichar) GPOINTER_TO_UINT (
        g_object_get_data (G_OBJECT (button), "codepoint"));

    update_selection ();
}

static void
fill_grid (void)
{
    const CharBlock *block = active_block ();

    GList *children = gtk_container_get_children (GTK_CONTAINER (grid));
    for (GList *item = children; item; item = item->next)
        gtk_widget_destroy (GTK_WIDGET (item->data));
    g_list_free (children);

    for (gunichar ch = block->first; ch <= block->last; ch++)
    {
        const guint offset = (guint) (ch - block->first);
        const guint row = offset / BLOCK_COLUMNS;
        const guint column = offset % BLOCK_COLUMNS;

        gchar utf8[8] = { 0 };
        g_unichar_to_utf8 (ch, utf8);

        const gboolean usable = g_unichar_isdefined (ch) && !g_unichar_iscntrl (ch);

        GtkWidget *button = gtk_button_new_with_label (usable ? utf8 : "\xC2\xB7");
        gtk_widget_set_size_request (button, 34, 30);
        gtk_widget_set_hexpand (button, TRUE);

        gchar *tip = g_strdup_printf ("U+%04X", (unsigned) ch);
        gtk_widget_set_tooltip_text (button, tip);
        g_free (tip);

        if (usable)
        {
            g_object_set_data (G_OBJECT (button), "codepoint", GUINT_TO_POINTER (ch));
            g_signal_connect (button, "clicked", G_CALLBACK (on_char_clicked), NULL);
        }
        else
        {
            gtk_widget_set_sensitive (button, FALSE);
        }

        apply_label_font (gtk_bin_get_child (GTK_BIN (button)), font_family, 0);

        gtk_grid_attach (GTK_GRID (grid), button, column, row, 1, 1);
    }

    gtk_widget_show_all (grid);

    /* Start on the first character of the block so the preview is never
     * empty, even before the user clicks anything. */
    selected_char = block->first;
    update_selection ();
}

static void
on_block_changed (GtkComboBox *combo, gpointer user_data)
{
    (void) combo;
    (void) user_data;

    fill_grid ();
}

static void
on_font_set (GtkFontButton *button, gpointer user_data)
{
    (void) user_data;

    gchar *font = gtk_font_chooser_get_font (GTK_FONT_CHOOSER (button));
    PangoFontDescription *description = pango_font_description_from_string (font ? font : "Sans 12");
    g_free (font);

    g_free (font_family);
    font_family = NULL;

    if (description)
    {
        const char *family = pango_font_description_get_family (description);
        if (family && *family)
            font_family = g_strdup (family);
        pango_font_description_free (description);
    }

    fill_grid ();
}

static void
on_select_clicked (GtkButton *button, gpointer user_data)
{
    (void) button;
    (void) user_data;

    if (!selected_char)
        return;

    gchar utf8[8] = { 0 };
    g_unichar_to_utf8 (selected_char, utf8);

    /* Append to the text the user is building, like the Windows Character
     * Map's "Select" button. */
    const gchar *current = gtk_entry_get_text (GTK_ENTRY (entry));
    gchar *combined = g_strconcat (current ? current : "", utf8, NULL);
    gtk_entry_set_text (GTK_ENTRY (entry), combined);
    gtk_editable_set_position (GTK_EDITABLE (entry), -1);
    g_free (combined);
}

static void
on_copy_clicked (GtkButton *button, gpointer user_data)
{
    (void) button;
    (void) user_data;

    GtkClipboard *clipboard = gtk_clipboard_get (GDK_SELECTION_CLIPBOARD);
    const gchar *text = gtk_entry_get_text (GTK_ENTRY (entry));

    if (text && *text)
    {
        gtk_clipboard_set_text (clipboard, text, -1);
        return;
    }

    if (!selected_char)
        return;

    gchar utf8[8] = { 0 };
    g_unichar_to_utf8 (selected_char, utf8);
    gtk_clipboard_set_text (clipboard, utf8, -1);
}

static GtkWidget *
build_window (void)
{
    GtkWidget *main_window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (main_window), "Character Map");
    gtk_window_set_default_size (GTK_WINDOW (main_window), 620, 460);
    gtk_container_set_border_width (GTK_CONTAINER (main_window), 8);
    g_signal_connect (main_window, "destroy", G_CALLBACK (gtk_main_quit), NULL);

    GtkWidget *vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 8);
    gtk_container_add (GTK_CONTAINER (main_window), vbox);

    /* --- font and block chooser ---------------------------------------- */
    GtkWidget *top = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);

    GtkWidget *font_label = gtk_label_new ("Font:");
    gtk_box_pack_start (GTK_BOX (top), font_label, FALSE, FALSE, 0);

    font_button = gtk_font_button_new_with_font ("Sans 12");
    gtk_font_button_set_use_font (GTK_FONT_BUTTON (font_button), TRUE);
    gtk_box_pack_start (GTK_BOX (top), font_button, TRUE, TRUE, 0);
    g_signal_connect (font_button, "font-set", G_CALLBACK (on_font_set), NULL);

    GtkWidget *block_label = gtk_label_new ("Block:");
    gtk_box_pack_start (GTK_BOX (top), block_label, FALSE, FALSE, 0);

    block_combo = gtk_combo_box_text_new ();
    for (guint i = 0; i < G_N_ELEMENTS (blocks); i++)
        gtk_combo_box_text_append_text (GTK_COMBO_BOX_TEXT (block_combo), blocks[i].name);
    gtk_combo_box_set_active (GTK_COMBO_BOX (block_combo), 0);
    gtk_box_pack_start (GTK_BOX (top), block_combo, FALSE, FALSE, 0);
    g_signal_connect (block_combo, "changed", G_CALLBACK (on_block_changed), NULL);

    gtk_box_pack_start (GTK_BOX (vbox), top, FALSE, FALSE, 0);

    /* --- character table ------------------------------------------------ */
    GtkWidget *scroller = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scroller),
                                    GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (scroller),
                                         GTK_SHADOW_ETCHED_IN);
    gtk_widget_set_vexpand (scroller, TRUE);

    grid = gtk_grid_new ();
    gtk_grid_set_row_spacing (GTK_GRID (grid), 2);
    gtk_grid_set_column_spacing (GTK_GRID (grid), 2);
    gtk_container_set_border_width (GTK_CONTAINER (grid), 4);
    gtk_container_add (GTK_CONTAINER (scroller), grid);

    gtk_box_pack_start (GTK_BOX (vbox), scroller, TRUE, TRUE, 0);

    /* --- preview, code point and "characters to copy" ------------------- */
    GtkWidget *bottom = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 10);

    preview_label = gtk_label_new ("");
    gtk_widget_set_size_request (preview_label, 64, 64);
    gtk_box_pack_start (GTK_BOX (bottom), preview_label, FALSE, FALSE, 0);

    GtkWidget *right = gtk_box_new (GTK_ORIENTATION_VERTICAL, 4);
    info_label = gtk_label_new ("");
    gtk_label_set_xalign (GTK_LABEL (info_label), 0.0f);
    gtk_box_pack_start (GTK_BOX (right), info_label, FALSE, FALSE, 0);

    entry = gtk_entry_new ();
    gtk_entry_set_placeholder_text (GTK_ENTRY (entry), "Characters to copy");
    gtk_box_pack_start (GTK_BOX (right), entry, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (bottom), right, TRUE, TRUE, 0);
    gtk_box_pack_start (GTK_BOX (vbox), bottom, FALSE, FALSE, 0);

    /* --- buttons -------------------------------------------------------- */
    GtkWidget *buttons = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);

    select_button = gtk_button_new_with_label ("Select");
    gtk_widget_set_sensitive (select_button, FALSE);
    g_signal_connect (select_button, "clicked", G_CALLBACK (on_select_clicked), NULL);
    gtk_box_pack_end (GTK_BOX (buttons), select_button, FALSE, FALSE, 0);

    copy_button = gtk_button_new_with_label ("Copy");
    gtk_widget_set_sensitive (copy_button, FALSE);
    g_signal_connect (copy_button, "clicked", G_CALLBACK (on_copy_clicked), NULL);
    gtk_box_pack_end (GTK_BOX (buttons), copy_button, FALSE, FALSE, 0);

    gtk_box_pack_start (GTK_BOX (vbox), buttons, FALSE, FALSE, 0);

    return main_window;
}

int
main (int argc, char *argv[])
{
    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    window = build_window ();
    fill_grid ();

    gtk_widget_show_all (window);
    gtk_main ();

    g_free (font_family);

    return 0;
}
