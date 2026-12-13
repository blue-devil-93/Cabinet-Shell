/*
 * Textpad -- the tiny text editor in this tree.
 *
 * The feature set is Leafpad's and Mousepad's, cut down to one document:
 *
 *   File    New, Open, Save, Save As, Quit
 *   Edit    Undo, Redo, Cut, Copy, Paste, Delete, Select All
 *   Search  Find (a search bar like Mousepad's), Find Next
 *   View    Word Wrap, Font
 *   Help    About
 *
 * Files are opened and saved through Microsoft's own dialogs --
 * GetOpenFileNameW / GetSaveFileNameW -- exactly the way imageviewer.c does
 * it, so the editor gets the Explorer-style Open and Save windows instead of
 * GTK's file chooser.  Paths cross that boundary as UTF-16 and are converted
 * with libwinutil.
 *
 * The buffer is UTF-8.  Opening accepts UTF-8 with or without a BOM and
 * falls back to the system code page for older files; line endings are
 * normalised to LF in the buffer and written back the way the file came in
 * (CRLF for new files, as on Windows).  Mousepad's tabs, syntax highlighting
 * and replace dialog are not here -- the point is a small editor that works.
 */

#include "winutil.h"
#include "gtkui.h"

#include <gtk/gtk.h>
#include <windows.h>
#include <commdlg.h>

#include <cstdarg>
#include <cstdio>
#include <cwchar>
#include <string>
#include <vector>

static GtkWidget *window;
static GtkWidget *textview;
static GtkWidget *statusbar;
static GtkWidget *find_bar;
static GtkWidget *find_entry;
static GtkWidget *wrap_item;
static GtkTextBuffer *buffer;
static guint status_context;

static std::string file_path;   /* UTF-8, empty for an unnamed document */
static bool eol_crlf = true;    /* write CRLF, the line ending the file used */
static PangoFontDescription *editor_font;
static GtkCssProvider *font_provider;

/* GtkTextView keeps its undo history private in GTK3, so the editor keeps a
 * small stack of buffer snapshots of its own.  One step per change, capped at
 * 100 steps, which is plenty for a note-sized document. */
static std::vector<std::string> undo_stack;
static std::vector<std::string> redo_stack;
static std::string last_snapshot;
static bool undo_busy = false;

/* ---------- helpers ---------- */

static std::string base_name (const std::string &path)
{
    std::string::size_type slash = path.find_last_of ("/\\");
    return slash == std::string::npos ? path : path.substr (slash + 1);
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

/* Replace the whole buffer without recording an undo step, then start a new
 * history.  Used by New and by opening a file. */
static void reset_buffer (const std::string &text)
{
    undo_busy = true;
    gtk_text_buffer_set_text (buffer, text.c_str (), (gint) text.size ());
    gtk_text_buffer_set_modified (buffer, FALSE);
    undo_busy = false;

    undo_stack.clear ();
    redo_stack.clear ();
    last_snapshot = text;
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

static void update_title ()
{
    std::string name = file_path.empty () ? "Untitled" : base_name (file_path);
    std::string title = name;
    if (gtk_text_buffer_get_modified (buffer))
        title += "*";
    title += " - Text Editor";
    gtk_window_set_title (GTK_WINDOW (window), title.c_str ());
}

static void update_status ()
{
    GtkTextMark *insert = gtk_text_buffer_get_insert (buffer);
    GtkTextIter iter;
    gtk_text_buffer_get_iter_at_mark (buffer, &iter, insert);

    char message[160];
    snprintf (message, sizeof message, "Ln %d, Col %d    %s    %s",
              gtk_text_iter_get_line (&iter) + 1,
              gtk_text_iter_get_line_offset (&iter) + 1,
              eol_crlf ? "CRLF" : "LF",
              gtk_text_buffer_get_modified (buffer) ? "Modified" : "Saved");

    gtk_statusbar_pop (GTK_STATUSBAR (statusbar), status_context);
    gtk_statusbar_push (GTK_STATUSBAR (statusbar), status_context, message);
}

static void show_error (const char *format, ...)
{
    va_list args;
    va_start (args, format);
    gchar *message = g_strdup_vprintf (format, args);
    va_end (args);

    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
        GTK_DIALOG_MODAL, GTK_MESSAGE_ERROR, GTK_BUTTONS_OK, "%s", message);
    gtk_window_set_title (GTK_WINDOW (dialog), "Text Editor");
    gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);
    g_free (message);
}

/* ---------- Microsoft's Open and Save dialogs ---------- */

static std::string win_open_dialog ()
{
    wchar_t file[MAX_PATH] = {0};

    OPENFILENAMEW ofn;
    ZeroMemory (&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = NULL;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;

    static const wchar_t filter[] =
        L"Text Files\0*.txt;*.md;*.log;*.ini;*.cfg;*.csv;*.xml;*.json\0"
        L"Source Files\0*.c;*.h;*.cpp;*.hpp;*.py;*.js;*.css;*.html\0"
        L"All Files\0*.*\0\0";
    ofn.lpstrFilter = filter;
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_EXPLORER | OFN_HIDEREADONLY;

    if (!GetOpenFileNameW (&ofn))
        return std::string ();

    char *utf8 = win_wide_to_utf8 (file);
    std::string result = utf8 ? utf8 : "";
    g_free (utf8);
    return result;
}

static std::string win_save_dialog (const std::string &suggested_name)
{
    wchar_t file[MAX_PATH] = {0};
    if (!suggested_name.empty ())
    {
        wchar_t *wide = win_utf8_to_wide (suggested_name.c_str ());
        if (wide)
        {
            wcsncpy (file, wide, MAX_PATH - 1);
            g_free (wide);
        }
    }

    OPENFILENAMEW ofn;
    ZeroMemory (&ofn, sizeof ofn);
    ofn.lStructSize = sizeof ofn;
    ofn.hwndOwner = NULL;
    ofn.lpstrFile = file;
    ofn.nMaxFile = MAX_PATH;

    static const wchar_t filter[] =
        L"Text Files\0*.txt\0"
        L"All Files\0*.*\0\0";
    ofn.lpstrFilter = filter;
    ofn.lpstrDefExt = L"txt";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST | OFN_EXPLORER;

    if (!GetSaveFileNameW (&ofn))
        return std::string ();

    char *utf8 = win_wide_to_utf8 (file);
    std::string result = utf8 ? utf8 : "";
    g_free (utf8);
    return result;
}

/* ---------- reading and writing ---------- */

static bool load_file (const std::string &path)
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

    std::string text (contents, length);
    g_free (contents);

    /* UTF-8 BOM: drop it, the buffer never carries one. */
    if (text.size () >= 3 &&
        (unsigned char) text[0] == 0xEF &&
        (unsigned char) text[1] == 0xBB &&
        (unsigned char) text[2] == 0xBF)
        text.erase (0, 3);

    if (!g_utf8_validate (text.c_str (), (gssize) text.size (), NULL))
    {
        /* An older file in the system code page: convert it, like Leafpad's
         * automatic encoding detection does for the common case. */
        int wide_length = MultiByteToWideChar (CP_ACP, 0, text.c_str (),
                                               (int) text.size (), NULL, 0);
        if (wide_length > 0)
        {
            wchar_t *wide = (wchar_t *) g_malloc0 ((wide_length + 1) * sizeof (wchar_t));
            MultiByteToWideChar (CP_ACP, 0, text.c_str (), (int) text.size (),
                                 wide, wide_length);
            char *utf8 = win_wide_to_utf8 (wide);
            if (utf8)
            {
                text = utf8;
                g_free (utf8);
            }
            g_free (wide);
        }
    }

    eol_crlf = text.find ("\r\n") != std::string::npos;

    std::string normalized;
    normalized.reserve (text.size ());
    for (std::string::size_type i = 0; i < text.size (); i++)
    {
        if (text[i] == '\r')
        {
            normalized += '\n';
            if (i + 1 < text.size () && text[i + 1] == '\n')
                i++;
        }
        else
        {
            normalized += text[i];
        }
    }

    reset_buffer (normalized);

    GtkTextIter start;
    gtk_text_buffer_get_start_iter (buffer, &start);
    gtk_text_buffer_place_cursor (buffer, &start);
    gtk_text_view_scroll_to_iter (GTK_TEXT_VIEW (textview), &start, 0.0, FALSE, 0.0, 0.0);

    file_path = path;
    update_title ();
    update_status ();
    return true;
}

static bool save_file (bool save_as)
{
    std::string path = file_path;

    if (save_as || path.empty ())
    {
        std::string suggested = path.empty () ? "Untitled.txt" : base_name (path);
        path = win_save_dialog (suggested);
        if (path.empty ())
            return false;
    }

    std::string text = buffer_text ();
    if (eol_crlf)
        text = to_crlf (text);

    GError *error = NULL;
    if (!g_file_set_contents (path.c_str (), text.data (), (gssize) text.size (), &error))
    {
        show_error ("Could not save the file:\n%s", error ? error->message : "unknown error");
        if (error)
            g_error_free (error);
        return false;
    }

    file_path = path;
    gtk_text_buffer_set_modified (buffer, FALSE);
    update_title ();
    update_status ();
    return true;
}

/* Ask before throwing away unsaved text.  Returns FALSE when the user
 * cancels, or when Save was chosen and the save did not happen. */
static bool confirm_discard ()
{
    if (!gtk_text_buffer_get_modified (buffer))
        return true;

    std::string name = file_path.empty () ? "Untitled" : base_name (file_path);
    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
        GTK_DIALOG_MODAL, GTK_MESSAGE_WARNING, GTK_BUTTONS_NONE,
        "Save the changes to \"%s\"?", name.c_str ());
    gtk_window_set_title (GTK_WINDOW (dialog), "Text Editor");
    gtk_dialog_add_buttons (GTK_DIALOG (dialog),
        "_Cancel", GTK_RESPONSE_CANCEL,
        "_Discard", GTK_RESPONSE_NO,
        "_Save", GTK_RESPONSE_YES, NULL);
    gtk_dialog_set_default_response (GTK_DIALOG (dialog), GTK_RESPONSE_YES);

    gint response = gtk_dialog_run (GTK_DIALOG (dialog));
    gtk_widget_destroy (dialog);

    if (response == GTK_RESPONSE_YES)
        return save_file (false);
    if (response == GTK_RESPONSE_NO)
        return true;
    return false;
}

/* ---------- File menu ---------- */

static void on_new (GtkWidget *, gpointer)
{
    if (!confirm_discard ())
        return;

    reset_buffer ("");
    file_path.clear ();
    eol_crlf = true;
    update_title ();
    update_status ();
}

static void on_open (GtkWidget *, gpointer)
{
    if (!confirm_discard ())
        return;

    std::string path = win_open_dialog ();
    if (!path.empty ())
        load_file (path);
}

static void on_save (GtkWidget *, gpointer)
{
    save_file (false);
}

static void on_save_as (GtkWidget *, gpointer)
{
    save_file (true);
}

static void on_quit (GtkWidget *, gpointer)
{
    if (!confirm_discard ())
        return;
    gtk_widget_destroy (window);
}

/* ---------- Edit menu ---------- */

static void on_buffer_changed (GtkTextBuffer *, gpointer)
{
    /* Comparing with the snapshot also covers GTK delivering "changed" after
     * an undo has already put the old text back. */
    std::string now = buffer_text ();
    if (undo_busy || now == last_snapshot)
        return;

    undo_stack.push_back (last_snapshot);
    if (undo_stack.size () > 100)
        undo_stack.erase (undo_stack.begin ());
    redo_stack.clear ();
    last_snapshot = now;
}

static void restore_snapshot (const std::string &text)
{
    undo_busy = true;
    gtk_text_buffer_set_text (buffer, text.c_str (), (gint) text.size ());
    undo_busy = false;
    last_snapshot = text;
    update_title ();
    update_status ();
}

static void on_undo (GtkWidget *, gpointer)
{
    if (undo_stack.empty ())
        return;

    redo_stack.push_back (buffer_text ());
    std::string text = undo_stack.back ();
    undo_stack.pop_back ();
    restore_snapshot (text);
}

static void on_redo (GtkWidget *, gpointer)
{
    if (redo_stack.empty ())
        return;

    undo_stack.push_back (buffer_text ());
    std::string text = redo_stack.back ();
    redo_stack.pop_back ();
    restore_snapshot (text);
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
        /* Wrap to the top, the way Leafpad and Mousepad do. */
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

static void on_find (GtkWidget *, gpointer)
{
    show_find_bar (true);
}

static void on_find_activate (GtkWidget *, gpointer)
{
    find_next ();
}

static void on_find_stop (GtkWidget *, gpointer)
{
    show_find_bar (false);
}

/* ---------- View menu ---------- */

static void on_word_wrap (GtkCheckMenuItem *item, gpointer)
{
    gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (textview),
        gtk_check_menu_item_get_active (item) ? GTK_WRAP_WORD_CHAR : GTK_WRAP_NONE);
}

/* The editor font is applied with a CSS rule on the text view's
 * "editor-text" class; GtkWidget's own font overrides are deprecated. */
static void apply_editor_font ()
{
    const char *family = editor_font ? pango_font_description_get_family (editor_font) : NULL;
    int size = editor_font ? pango_font_description_get_size (editor_font) : 10 * PANGO_SCALE;
    double points = size > 0 ? size / (double) PANGO_SCALE : 10.0;

    gchar *css = g_strdup_printf (
        ".editor-text { font-family: \"%s\"; font-size: %.1fpt; }\n",
        family ? family : "monospace", points);

    if (!font_provider)
    {
        font_provider = gtk_css_provider_new ();
        gtk_style_context_add_provider_for_screen (gdk_screen_get_default (),
            GTK_STYLE_PROVIDER (font_provider),
            GTK_STYLE_PROVIDER_PRIORITY_APPLICATION + 1);
    }

    gtk_css_provider_load_from_data (font_provider, css, -1, NULL);
    g_free (css);
}

static void on_font (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_font_chooser_dialog_new ("Select Font", GTK_WINDOW (window));
    if (editor_font)
        gtk_font_chooser_set_font_desc (GTK_FONT_CHOOSER (dialog), editor_font);

    if (gtk_dialog_run (GTK_DIALOG (dialog)) == GTK_RESPONSE_OK)
    {
        PangoFontDescription *font =
            gtk_font_chooser_get_font_desc (GTK_FONT_CHOOSER (dialog));
        if (font)
        {
            if (editor_font)
                pango_font_description_free (editor_font);
            editor_font = font;
            apply_editor_font ();
        }
    }

    gtk_widget_destroy (dialog);
}

/* ---------- Help ---------- */

static void on_about (GtkWidget *, gpointer)
{
    GtkWidget *dialog = gtk_about_dialog_new ();
    gtk_about_dialog_set_program_name (GTK_ABOUT_DIALOG (dialog), "Text Editor");
    gtk_about_dialog_set_version (GTK_ABOUT_DIALOG (dialog), "1.0");
    gtk_about_dialog_set_comments (GTK_ABOUT_DIALOG (dialog),
        "A small text editor in the spirit of Leafpad and Mousepad: one "
        "document, Undo/Redo, Find, word wrap and a font choice. Opening and "
        "saving use Microsoft's own Open and Save dialogs.");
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
    update_status ();
}

static GtkWidget *add_menu (GtkWidget *menu_bar, const char *label)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic (label);
    GtkWidget *menu = gtk_menu_new ();
    gtk_menu_item_set_submenu (GTK_MENU_ITEM (item), menu);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu_bar), item);
    return menu;
}

static GtkWidget *add_menu_item (GtkWidget *menu, const char *label, GCallback callback)
{
    GtkWidget *item = gtk_menu_item_new_with_mnemonic (label);
    gtk_menu_shell_append (GTK_MENU_SHELL (menu), item);
    if (callback)
        g_signal_connect (item, "activate", callback, NULL);
    return item;
}

static gboolean on_delete_event (GtkWidget *, GdkEvent *, gpointer)
{
    return confirm_discard () ? FALSE : TRUE;
}

int main (int argc, char *argv[])
{
    gtk_init (&argc, &argv);
    gtk_load_default_css ();

    window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title (GTK_WINDOW (window), "Untitled - Text Editor");
    gtk_window_set_default_size (GTK_WINDOW (window), 760, 540);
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
    gtk_menu_shell_append (GTK_MENU_SHELL (view_menu), gtk_separator_menu_item_new ());
    add_menu_item (view_menu, "_Font...", G_CALLBACK (on_font));

    GtkWidget *help_menu = add_menu (menu_bar, "_Help");
    item = add_menu_item (help_menu, "_About", G_CALLBACK (on_about));
    gtk_widget_add_accelerator (item, "activate", accel, GDK_KEY_F1,
                                (GdkModifierType) 0, GTK_ACCEL_VISIBLE);

    /* ---- text view ---- */
    textview = gtk_text_view_new ();
    buffer = gtk_text_view_get_buffer (GTK_TEXT_VIEW (textview));
    gtk_text_view_set_wrap_mode (GTK_TEXT_VIEW (textview), GTK_WRAP_WORD_CHAR);
    gtk_text_view_set_left_margin (GTK_TEXT_VIEW (textview), 6);
    gtk_text_view_set_right_margin (GTK_TEXT_VIEW (textview), 6);
    gtk_text_view_set_pixels_above_lines (GTK_TEXT_VIEW (textview), 1);

    gtk_style_context_add_class (gtk_widget_get_style_context (textview),
                                 "editor-text");
    editor_font = pango_font_description_from_string ("Consolas 10");
    apply_editor_font ();

    GtkWidget *scrolled = gtk_scrolled_window_new (NULL, NULL);
    gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (scrolled),
                                    GTK_POLICY_AUTOMATIC, GTK_POLICY_AUTOMATIC);
    gtk_container_add (GTK_CONTAINER (scrolled), textview);
    gtk_box_pack_start (GTK_BOX (main_box), scrolled, TRUE, TRUE, 0);

    /* ---- search bar (Mousepad's find bar, one entry) ---- */
    find_bar = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 4);
    gtk_container_set_border_width (GTK_CONTAINER (find_bar), 4);
    GtkWidget *find_label = gtk_label_new ("Find:");
    gtk_box_pack_start (GTK_BOX (find_bar), find_label, FALSE, FALSE, 0);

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

    g_signal_connect (buffer, "changed", G_CALLBACK (on_buffer_changed), NULL);
    g_signal_connect (buffer, "modified-changed",
                      G_CALLBACK (on_modified_changed), NULL);
    g_signal_connect (buffer, "mark-set", G_CALLBACK (on_cursor_moved), NULL);

    gtk_container_add (GTK_CONTAINER (window), main_box);
    gtk_widget_show_all (window);
    gtk_widget_hide (find_bar);
    gtk_widget_grab_focus (textview);

    update_title ();
    update_status ();

    if (argc > 1)
    {
        gchar *utf8 = g_filename_to_utf8 (argv[1], -1, NULL, NULL, NULL);
        load_file (utf8 ? utf8 : argv[1]);
        g_free (utf8);
    }

    gtk_main ();
    return 0;
}
