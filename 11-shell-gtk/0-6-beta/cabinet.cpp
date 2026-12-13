#include "winutil.h"
#include "icons.h"
#include "gtkui.h"

// g++ -std=c++17 -O2 -mwindows  cabinet.cpp file-task-win.cpp -o cabinet.exe -L.    `pkg-config --cflags --libs gtk+-3.0 gdk-pixbuf-2.0`   -lcab-res -lshlwapi -lole32 -luuid -lcomctl32 -lshell32 -luxtheme
    
#include <glib/gi18n.h>
#include <gtk/gtk.h>
#include <string.h>
#include <glib.h>
#include <sys/stat.h> // For mkdir
#include <sys/types.h>
#include <stdio.h>  // For rename function
#include <windows.h>
#include <shlobj.h>
#include <shellapi.h>
#include <filesystem>
#include <string>
#include <gdk/gdkwin32.h>
#include <commctrl.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <wctype.h>
#include <propvarutil.h>
#include <propkey.h>
#include <vector>
#include <map>
#include <cwchar>
#include <iostream>
#include <gdk-pixbuf/gdk-pixbuf.h>
#include <cairo.h>
#include <uxtheme.h>
#include <shlwapi.h>  // For PathRemoveFileSpecA
#ifdef _MSC_VER
#pragma comment(lib, "Shlwapi.lib")
#endif

#include "pngdll.h" 

#include "file-task-win.h" 

static GtkWidget *icon_view = NULL;
static GtkWidget *list_view = NULL;
static GtkWidget *window = NULL;
static GtkWidget *address_entry = NULL;
static GtkWidget *search_entry = NULL;
static gchar *filter_text = NULL;   /* current folder filter, NULL = show all */
static gchar *filter_folded = NULL; /* filter_text casefolded once, not per row */
static guint filter_timeout = 0;    /* debounce for the filter entry */

/* Finder's "show hidden files" switch (Cmd+Shift+. there, Ctrl+H here): off by
 * default, so a fresh Cabinet looks exactly as it did before. */
static gboolean show_hidden = FALSE;
static GtkWidget *hidden_mi = NULL;     /* the View menu check item */

/* Finder's status bar: how many items, what is selected and how much room is
 * left on the volume. Both labels are created with the window. */
static GtkWidget *status_count = NULL;
static GtkWidget *status_space = NULL;
static void status_refresh (void);
static GtkWidget *current_view = NULL;

/* Back / forward trail, the same idea as lxtaz-files: every location the
 * user visits is one entry, and the special levels (My Computer, Recycle
 * Bin) are stored as tokens because they are not file paths. */
#define HISTORY_LIMIT 64
static GList *nav_history = NULL;      /* gchar* locations, oldest first */
static GList *nav_current = NULL;      /* entry inside nav_history */
static gboolean nav_restoring = FALSE; /* TRUE while replaying an entry */
static GtkToolItem *back_button = NULL;
static GtkToolItem *forward_button = NULL;

/* Window size and view mode are remembered between runs. */
static gint session_width = 650;
static gint session_height = 400;
static void session_save (void);

/* A left press that may turn into a drag. Only a press on an item starts one,
 * so the empty area keeps its rubber-band selection. */
static gboolean dnd_press_pending = FALSE;
static gboolean dnd_press_on_item = FALSE;
static gdouble dnd_press_x = 0;
static gdouble dnd_press_y = 0;

static GtkWidget *sw = NULL;   /* the scrolled window that holds the view */
static gboolean pending_view_mode = FALSE;
static gboolean use_list_view = FALSE;  
GtkWidget *do_iconview(GtkWidget *do_widget);
static void reload_store(GtkListStore *store);
static void navigate_to(const char *path);
static void show_drives_view(void);
static void show_bin_view(void);
static void fill_bin_store(GtkListStore *store);
static gboolean restore_bin_item(const char *utf8_parsing_name);
static void restore_selected_bin_items(void);

/* TRUE while the model lists the logical drives ("My Computer") instead of the
 * contents of a directory. The widgets, the columns and the sorting are the
 * same in both modes; only the function that fills the model differs, which is
 * why entering or leaving the drives level never has to re-create the window. */
static gboolean drives_view = FALSE;

/* TRUE while the model lists the Recycle Bin (CSIDL_BITBUCKET) instead of a
 * directory. Bin rows are shell parsing names, so they are handled by the
 * shell and never by the file tasks. */
static gboolean bin_view = FALSE;

static void on_toggle_view(GtkMenuItem *menuitem, gpointer user_data);

extern "C" {
#include <gtk/gtk.h>
}

#define FOLDER_NAME "gnome-fs-directory.png"
#define FILE_NAME "gnome-fs-regular.png"


 



// Toolbar functionality from toolbar.c adapted for GTK
typedef struct {
    const char *text;
    const char *res_name;   // resource ID string for pngdll
    void (*proc)(void);
    gboolean separate;
} ToolButton;

void delete_file(const char* filepath, GtkWidget *view, GtkListStore *store);

void open_file(const char* path) { win_open_path(path); }


// Forward declarations for toolbar functions
static void onMenuItemUpClick(void);
static void onMenuItemCopyClick(void);
static void onMenuItemCutClick(void);
static void onMenuItemPasteClick(void);
static void onMenuItemDeleteClick(void);
static void onMenuItemNewFolderClick(void);
static void onMenuItemNewFileClick(void);

static const char* get_first_selected_filepath(void);
static void on_remove_item_activate(GtkMenuItem *menuitem, gpointer user_data);

// Toolbar buttons configuration (adapted from toolbar.c structure)
static ToolButton toolbar_buttons[] = {
    {"Up",        RES_UP,        &onMenuItemUpClick, TRUE},
    {"Copy",      RES_COPY,      &onMenuItemCopyClick, FALSE},
    {"Cut",       RES_CUT,       &onMenuItemCutClick, FALSE},
    {"Paste",     RES_PASTE,     &onMenuItemPasteClick, FALSE},
    {"Delete",    RES_DELETE,    &onMenuItemDeleteClick, TRUE},
    {"New Folder",RES_NEWFOLDER,    &onMenuItemNewFolderClick, FALSE},
    {"New File",  RES_NEWFILE,      &onMenuItemNewFileClick, FALSE}
};

static const char* get_first_selected_filepath(void);
static void get_selected_filepaths(bool cut);
static void get_selected_filepaths_for_delete(void);

gchar* get_executable_dir() { return win_executable_dir(); }

enum
{
  COL_PATH,
  COL_DISPLAY_NAME,
  COL_PIXBUF,
  COL_SIZE_BYTES,
  COL_SIZE_STR,
  COL_IS_DIRECTORY,
  COL_MODIFIED,       /* G_TYPE_UINT64 FILETIME, the sortable value */
  COL_MODIFIED_STR,   /* "2025-11-30 14:03", what the column shows */
  COL_TYPE_STR,       /* "Folder", "PNG Image", "TXT File", ... */
  NUM_COLS
};

static gchar* format_size(uint64_t size) { return win_format_size((guint64)size); }

/* ---------------------------------------------------------------------------
 * Finder-style listing details: kind, date modified and image thumbnails.
 * ------------------------------------------------------------------------ */

/* "Folder", "PNG Image", "TXT File" - Finder's Kind column. */
static gchar *
type_name_for (const char *path, gboolean is_dir)
{
    if (is_dir)
        return g_strdup ("Folder");

    const char *dot = path ? strrchr (path, '.') : NULL;
    if (!dot || !dot[1])
        return g_strdup ("File");

    static const struct { const char *ext, *label; } known[] = {
        {"txt", "Text Document"},  {"md", "Markdown Document"},
        {"log", "Log File"},       {"pdf", "PDF Document"},
        {"png", "PNG Image"},      {"jpg", "JPEG Image"},
        {"jpeg", "JPEG Image"},    {"gif", "GIF Image"},
        {"bmp", "Bitmap Image"},   {"webp", "WebP Image"},
        {"ico", "Icon"},           {"exe", "Application"},
        {"dll", "Application Extension"},
        {"zip", "ZIP Archive"},    {"7z", "7-Zip Archive"},
        {"rar", "RAR Archive"},    {"mp3", "MP3 Audio"},
        {"wav", "WAV Audio"},      {"mp4", "MP4 Video"},
        {"mkv", "Matroska Video"}, {"c", "C Source"},
        {"h", "Header File"},      {"cpp", "C++ Source"},
        {"hpp", "C++ Header"},     {"css", "Stylesheet"},
        {"js", "JavaScript File"}, {"json", "JSON File"},
        {"html", "HTML Document"}, {"py", "Python Script"},
        {"sh", "Shell Script"}
    };

    /* Compared case-insensitively against the raw extension: the old code
     * lowercased every name into a fresh string first, i.e. one allocation per
     * row on every reload. */
    gchar *label = NULL;
    for (size_t i = 0; i < G_N_ELEMENTS (known); i++)
        if (g_ascii_strcasecmp (dot + 1, known[i].ext) == 0)
        {
            label = g_strdup (known[i].label);
            break;
        }

    if (!label)
    {
        gchar *upper = g_ascii_strup (dot + 1, -1);
        label = g_strdup_printf ("%s File", upper);
        g_free (upper);
    }

    return label;
}

static guint64
file_time_value (const FILETIME *ft)
{
    ULARGE_INTEGER value;
    value.LowPart  = ft->dwLowDateTime;
    value.HighPart = ft->dwHighDateTime;
    return value.QuadPart;
}

static gchar *
file_time_text (const FILETIME *ft)
{
    FILETIME   local;
    SYSTEMTIME st;

    if (!FileTimeToLocalFileTime (ft, &local) ||
        !FileTimeToSystemTime (&local, &st))
        return g_strdup ("");

    return g_strdup_printf ("%04d-%02d-%02d %02d:%02d",
                            st.wYear, st.wMonth, st.wDay,
                            st.wHour, st.wMinute);
}

static gboolean
path_has_extension (const char *path, const char *const *exts, size_t count)
{
    const char *dot = path ? strrchr (path, '.') : NULL;
    if (!dot || !dot[1])
        return FALSE;

    for (size_t i = 0; i < count; i++)
        if (g_ascii_strcasecmp (dot + 1, exts[i]) == 0)
            return TRUE;

    return FALSE;
}

static gboolean
is_image_path (const char *path)
{
    static const char *const exts[] = {
        "png", "jpg", "jpeg", "gif", "bmp", "webp", "tif", "tiff", "ico"
    };

    return path_has_extension (path, exts, G_N_ELEMENTS (exts));
}

/* Real previews for pictures, like Finder's icon view. A picture that cannot
 * be decoded (or is absurdly large) falls back to the shell's icon.
 *
 * The decoded preview is memoised on path + modification time + size: a
 * reload (filter keystrokes, F5, a file operation) used to decode every picture
 * in the folder again, which is what made photo folders crawl. Editing the file
 * changes its timestamp and therefore its key, so stale previews are not kept. */
static std::map<std::string, GdkPixbuf *> thumbnail_cache;

static GdkPixbuf *
thumbnail_for (const char *path, guint64 size_bytes, guint64 modified)
{
    if (size_bytes > 32u * 1024u * 1024u)
        return NULL;

    gchar *key = g_strdup_printf ("%s|%" G_GUINT64_FORMAT "|%" G_GUINT64_FORMAT,
                                 path, modified, size_bytes);

    auto it = thumbnail_cache.find (key);
    if (it != thumbnail_cache.end ())
    {
        g_free (key);
        return (GdkPixbuf *) g_object_ref (it->second);
    }

    GdkPixbuf *pixbuf = gdk_pixbuf_new_from_file_at_scale (path, 48, 48, TRUE, NULL);

    if (pixbuf)
    {
        /* Bounded: a folder of thousands of photos must not pin one preview
         * each for the lifetime of the window. */
        if (thumbnail_cache.size () >= 512)
        {
            for (auto &entry : thumbnail_cache)
                g_object_unref (entry.second);
            thumbnail_cache.clear ();
        }

        thumbnail_cache[key] = (GdkPixbuf *) g_object_ref (pixbuf);
    }

    g_free (key);
    return pixbuf;
}


void load_custom_css() { gtk_load_default_css(); }

GdkPixbuf* extract_shell_icon(const char* filepath) { return shell_icon_for_path(filepath, 48); }

/* Icons in a folder repeat: every .txt row renders the same bitmap, yet
 * fill_store() asked the shell for a fresh 48x48 pixbuf per entry, so a
 * directory of a thousand files held a thousand identical bitmaps - and paid a
 * COM round trip for each of them on every reload.  The per-extension cache
 * lives in lib/icons now (shell_icon_cached). */
static GdkPixbuf *cached_shell_icon(const char *utf8_path, gboolean is_dir)
{ return shell_icon_cached(utf8_path, is_dir, 48); }

static GdkPixbuf *file_pixbuf, *folder_pixbuf;
gchar *parent;
GtkToolItem *up_button;
GtkListStore *current_store; // Global store to reference in new functions

/* Loads the images for the demo and returns whether the operation succeeded */
static void
load_pixbufs (void)
{
  if (file_pixbuf)
    return; /* already loaded earlier */

  file_pixbuf = gdk_pixbuf_new_from_file("gnome-fs-regular.png", NULL);
  /* resources must load successfully */
  g_assert (file_pixbuf);

  folder_pixbuf = gdk_pixbuf_new_from_file("gnome-fs-directory.png", NULL);
  g_assert (folder_pixbuf);
}



/* ============================================================================
 * Folder filter
 *
 * The box beside the address bar hides every row whose name does not contain
 * the typed text, like Explorer's search field but limited to the folder on
 * screen. Filtering at fill time keeps selection, activation and the context
 * menu working on exactly the rows the user can see.
 * ============================================================================ */
static void on_filter_changed (GtkEditable *editable, gpointer user_data);

static gboolean
name_matches_filter (const gchar *name)
{
    if (!filter_folded)
        return TRUE;
    if (!name)
        return FALSE;

    gchar *folded_name = g_utf8_casefold (name, -1);
    gboolean matches = strstr (folded_name, filter_folded) != NULL;

    g_free (folded_name);
    return matches;
}

/* Keep the current filter text and its folded form in one place. */
static void
filter_remember (const gchar *text)
{
    g_free (filter_text);
    filter_text = text ? g_strdup (text) : NULL;

    g_free (filter_folded);
    filter_folded = (text && *text) ? g_utf8_casefold (text, -1) : NULL;
}

/* Forget the filter without triggering a reload; the caller reloads. */
static void
filter_clear (void)
{
    if (!filter_text && !search_entry)
        return;

    if (filter_timeout)
    {
        g_source_remove (filter_timeout);
        filter_timeout = 0;
    }

    filter_remember (NULL);

    if (search_entry)
    {
        g_signal_handlers_block_by_func (search_entry,
                                         (gpointer) on_filter_changed, NULL);
        gtk_entry_set_text (GTK_ENTRY (search_entry), "");
        g_signal_handlers_unblock_by_func (search_entry,
                                           (gpointer) on_filter_changed, NULL);
    }
}

/* Runs one reload after the typing pauses. Rebuilding the folder on every
 * keystroke meant a full directory scan, a shell icon lookup per row and a
 * decode per picture for every letter typed. */
static gboolean
filter_apply (gpointer data)
{
    (void) data;
    filter_timeout = 0;

    if (current_store)
        reload_store (current_store);

    return G_SOURCE_REMOVE;
}

static void
on_filter_changed (GtkEditable *editable, gpointer user_data)
{
    (void) user_data;

    gchar *text = g_strdup (gtk_entry_get_text (GTK_ENTRY (editable)));
    g_strstrip (text);

    if (g_strcmp0 (text, filter_text) == 0)
    {
        g_free (text);
        return;
    }

    filter_remember (text);
    g_free (text);

    if (filter_timeout)
        g_source_remove (filter_timeout);
    filter_timeout = g_timeout_add (120, filter_apply, NULL);
}

static void
on_filter_stop (GtkSearchEntry *entry, gpointer user_data)
{
    (void) entry;
    (void) user_data;

    filter_clear ();
    if (current_store)
        reload_store (current_store);
}

static void
fill_store (GtkListStore *store)
{
    WIN32_FIND_DATAW fd;
    HANDLE hFind = INVALID_HANDLE_VALUE;
    GtkTreeIter iter;

    /* clear store first */
    gtk_list_store_clear(store);

    /* Convert parent (UTF-8) to wide and build search pattern ("<parent>\\*") */
    gunichar2 *wparent = g_utf8_to_utf16(parent, -1, NULL, NULL, NULL);
    if (!wparent)
        return;

    std::vector<WCHAR> pattern;
    size_t parent_len = wcslen((WCHAR*)wparent);
    bool parent_has_sep = (parent_len > 0 && (((WCHAR*)wparent)[parent_len-1] == L'\\' || ((WCHAR*)wparent)[parent_len-1] == L'/'));
    size_t total_len = parent_len + (parent_has_sep ? 1 : 2) + 1; /* room for \\* and null */
    pattern.resize(total_len);
    wcscpy(pattern.data(), (WCHAR*)wparent);
    if (!parent_has_sep)
        wcscat(pattern.data(), L"\\");
    wcscat(pattern.data(), L"*");

    hFind = FindFirstFileW(pattern.data(), &fd);
    if (hFind == INVALID_HANDLE_VALUE) {
        g_free(wparent);
        return;
    }

    /* Reused across the directory: resizing one buffer keeps its capacity
       instead of allocating a fresh path buffer for every entry. */
    std::vector<WCHAR> fullpath;

    do {
       /* '.' and '..' are not entries.  Other dot names count as hidden, so
          the View > Show Hidden Files option can reveal them. */
       gboolean dot_name = fd.cFileName[0] == L'.' &&
           fd.cFileName[1] != 0 &&
           !(fd.cFileName[1] == L'.' && fd.cFileName[2] == 0);
       if (fd.cFileName[0] == L'.' && !dot_name)
            continue;

        /* Build full wide path: parent + '\' + filename */
        size_t fname_len = wcslen(fd.cFileName);
        size_t full_len = parent_len + 1 + fname_len + 1;
        fullpath.resize(full_len);
        wcscpy(fullpath.data(), (WCHAR*)wparent);
        if (!parent_has_sep)
            wcscat(fullpath.data(), L"\\");
        wcscat(fullpath.data(), fd.cFileName);

        /* Convert wide fullpath to UTF-8 for the model */
        gchar *utf8_path = g_utf16_to_utf8((gunichar2 *)fullpath.data(), -1, NULL, NULL, NULL);
        gchar *display_name = g_utf16_to_utf8((gunichar2 *)fd.cFileName, -1, NULL, NULL, NULL);

       gboolean is_dir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;

       /* Hidden entries stay out of the listing unless the View menu's
          "Show Hidden Files" is ticked, the same default Finder has. */
       if (!show_hidden && (dot_name ||
                            (fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN))) {
           g_free(utf8_path);
           g_free(display_name);
           continue;
       }

       /* The filter is a view over the folder, not a filesystem query: a row
          that does not match is simply not added. */
       if (!name_matches_filter(display_name)) {
           g_free(utf8_path);
           g_free(display_name);
           continue;
       }

       gtk_list_store_append(store, &iter);

 /* Get file size for files */
        guint64 size_bytes = 0;
        gchar *size_str = NULL;

        if (!is_dir) {
            /* Use the file size from WIN32_FIND_DATA */
            LARGE_INTEGER file_size;
            file_size.LowPart = fd.nFileSizeLow;
            file_size.HighPart = fd.nFileSizeHigh;
            size_bytes = file_size.QuadPart;
            size_str = format_size(size_bytes);
        } else {
            size_str = g_strdup("");
        }

        /* Icons: pictures get a real preview in icon view (Finder's icon
           view), everything else the shell's icon. Details view keeps the
           small shell icon: a 48x48 picture would be squeezed into one row. */
        guint64 modified = file_time_value(&fd.ftLastWriteTime);

        GdkPixbuf *pixbuf = NULL;
        if (!use_list_view && !is_dir && is_image_path(utf8_path))
            pixbuf = thumbnail_for(utf8_path, size_bytes, modified);
        if (!pixbuf)
            pixbuf = cached_shell_icon(utf8_path, is_dir);

        gchar *type_str = type_name_for(utf8_path, is_dir);
        gchar *modified_str = file_time_text(&fd.ftLastWriteTime);

        gtk_list_store_set(store, &iter,
                           COL_PIXBUF, pixbuf,
                           COL_DISPLAY_NAME, display_name,
                           COL_PATH, utf8_path,
                           COL_IS_DIRECTORY, is_dir,
                           COL_SIZE_BYTES, size_bytes,
                           COL_SIZE_STR, size_str,
                           COL_MODIFIED, modified,
                           COL_MODIFIED_STR, modified_str,
                           COL_TYPE_STR, type_str,
                           -1);

        g_free(type_str);
        g_free(modified_str);

        if (pixbuf) g_object_unref(pixbuf);

    g_free(size_str);


        g_free(utf8_path);
        g_free(display_name);

    } while (FindNextFileW(hFind, &fd));

    FindClose(hFind);
    g_free(wparent);

    /* Written only when it differs: every reload (each filter pause, each
     * refresh) used to rewrite the entry and reset its cursor. */
    if (address_entry &&
        g_strcmp0 (gtk_entry_get_text (GTK_ENTRY (address_entry)), parent) != 0)
        gtk_entry_set_text (GTK_ENTRY (address_entry), parent);
}

/* ============================================================================
 * Drives view ("My Computer")
 *
 * Chicago's My Computer is a folder whose children are the volumes. Cabinet
 * reuses its own listing model for that level: one row per logical drive, the
 * root path ("C:\\") in COL_PATH, the volume flagged as a directory so a
 * normal double click descends into it. Nothing else knows whether it is
 * looking at files or drives, so activation, sorting, the context menu and the
 * details columns all keep working without a second view widget.
 * ============================================================================ */

/* Shell wording for each volume class, matching GetDriveTypeW(). */
static const char *
drive_type_name (UINT type)
{
    switch (type)
    {
        case DRIVE_REMOVABLE: return "Removable Disk";
        case DRIVE_FIXED:     return "Local Disk";
        case DRIVE_REMOTE:    return "Network Drive";
        case DRIVE_CDROM:     return "CD Drive";
        case DRIVE_RAMDISK:   return "RAM Disk";
        default:              return "Drive";
    }
}

/* TRUE for "C:" and "C:\\" - the level where Up leaves for the drive list. */
static gboolean
is_drive_root (const char *path)
{
    if (!path)
        return FALSE;

    size_t len = strlen (path);
    if (len < 2 || path[1] != ':')
        return FALSE;
    if (len == 2)
        return TRUE;
    if (len == 3 && (path[2] == '\\' || path[2] == '/'))
        return TRUE;
    return FALSE;
}

static void
fill_drives_store (GtkListStore *store)
{
    GtkTreeIter iter;

    gtk_list_store_clear (store);

    /* Two-pass enumeration, as the API wants it: size first, then the strings. */
    DWORD list_len = GetLogicalDriveStringsW (0, NULL);
    if (list_len == 0)
        return;

    std::vector<WCHAR> roots (list_len + 1, 0);
    if (GetLogicalDriveStringsW (list_len, roots.data ()) == 0)
        return;

    for (WCHAR *root = roots.data (); *root; root += wcslen (root) + 1)
    {
        UINT type = GetDriveTypeW (root);
        if (type == DRIVE_NO_ROOT_DIR)
            continue;

        gchar *utf8_root = g_utf16_to_utf8 ((gunichar2 *)root, -1, NULL, NULL, NULL);
        if (!utf8_root)
            continue;

        /* "C:\\" stays the path; the caption only needs "C:". */
        gchar *letter = g_strndup (utf8_root, 2);
        const char *type_name = drive_type_name (type);
        if (type == DRIVE_REMOVABLE && g_ascii_toupper (letter[0]) == 'A')
            type_name = "3\xc2\xbd Floppy";

        WCHAR label[MAX_PATH + 1] = { 0 };
        if (!GetVolumeInformationW (root, label, MAX_PATH, NULL, NULL, NULL, NULL, 0))
            label[0] = L'\0';

        gchar *utf8_label = label[0]
            ? g_utf16_to_utf8 ((gunichar2 *)label, -1, NULL, NULL, NULL)
            : NULL;

        gchar *display_name = (utf8_label && *utf8_label)
            ? g_strdup_printf ("%s (%s)", utf8_label, letter)
            : g_strdup_printf ("%s (%s)", type_name, letter);

        /* Occupancy goes into the size columns, which the details view already
         * renders and sorts, so a volume row reads like Explorer's status bar. */
        guint64 total_bytes = 0;
        gchar *size_str = g_strdup ("");
        ULARGE_INTEGER free_to_caller = { 0 }, total = { 0 }, free_total = { 0 };
        if (GetDiskFreeSpaceExW (root, &free_to_caller, &total, &free_total))
        {
            gchar *total_str = format_size (total.QuadPart);
            gchar *free_str = format_size (free_to_caller.QuadPart);
            total_bytes = total.QuadPart;
            g_free (size_str);
            size_str = g_strdup_printf ("%s free of %s", free_str, total_str);
            g_free (free_str);
            g_free (total_str);
        }

        /* The volume's own shell icon: extract_shell_icon() parses the root
         * path through IShellItemImageFactory, which is what gives CD, network
         * and removable drives their distinct artwork instead of a folder. */
        GdkPixbuf *pixbuf = extract_shell_icon (utf8_root);

        gtk_list_store_append (store, &iter);
        gtk_list_store_set (store, &iter,
                            COL_PATH, utf8_root,
                            COL_DISPLAY_NAME, display_name,
                            COL_PIXBUF, pixbuf,
                            COL_SIZE_BYTES, total_bytes,
                            COL_SIZE_STR, size_str,
                            COL_IS_DIRECTORY, TRUE,
                            COL_TYPE_STR, "Drive",
                            -1);

        if (pixbuf)
            g_object_unref (pixbuf);
        g_free (size_str);
        g_free (display_name);
        g_free (utf8_label);
        g_free (letter);
        g_free (utf8_root);
    }
}

/* The one place that knows how to refill the model for the current level. */
static void
reload_store (GtkListStore *store)
{
    if (!store)
        return;

    if (bin_view)
        fill_bin_store (store);
    else if (drives_view)
        fill_drives_store (store);
    else
        fill_store (store);

    status_refresh ();
}

/* ============================================================================
 * Back / forward history
 *
 * A jump from the UI records where it went; going back or forward replays an
 * entry without recording it again, so the trail never grows just by walking
 * up and down it. A new jump from the middle of the trail drops the entries
 * that were ahead, exactly like a browser.
 * ============================================================================ */

static void
history_update_buttons (void)
{
    if (back_button)
        gtk_widget_set_sensitive (GTK_WIDGET (back_button),
                                  nav_current && nav_current->prev);
    if (forward_button)
        gtk_widget_set_sensitive (GTK_WIDGET (forward_button),
                                  nav_current && nav_current->next);
}

static void
history_record (const char *location)
{
    if (nav_restoring || !location)
        return;

    /* Re-selecting the level already shown must not add a duplicate. */
    if (nav_current && g_strcmp0 ((const char *) nav_current->data, location) == 0)
    {
        history_update_buttons ();
        return;
    }

    if (nav_current)
    {
        GList *l = nav_current->next;
        while (l)
        {
            GList *next = l->next;
            g_free (l->data);
            nav_history = g_list_delete_link (nav_history, l);
            l = next;
        }
    }

    nav_history = g_list_append (nav_history, g_strdup (location));
    nav_current = g_list_last (nav_history);

    while (g_list_length (nav_history) > HISTORY_LIMIT)
    {
        GList *oldest = nav_history;
        if (oldest == nav_current)
            break;
        g_free (oldest->data);
        nav_history = g_list_delete_link (nav_history, oldest);
    }

    history_update_buttons ();
}

/* Show a directory without touching the trail. */
static void
load_directory (const char *path)
{
    if (!path)
        return;

    drives_view = FALSE;
    bin_view = FALSE;

    g_free (parent);
    parent = g_strdup (path);

    /* A filter belongs to the folder it was typed in; carrying it into the
       next level would hide files for no visible reason. */
    filter_clear ();

    reload_store (current_store);

    if (address_entry)
        gtk_entry_set_text (GTK_ENTRY (address_entry), parent);
    if (up_button)
        gtk_widget_set_sensitive (GTK_WIDGET (up_button), TRUE);
}

/* Descend into a folder or a volume. Everything that changes the current
 * location goes through here, so the drives flag, the Up button and the
 * address bar can never disagree after a jump. */
static void
navigate_to (const char *path)
{
    if (!path)
        return;

    load_directory (path);
    history_record (path);
}

/* Go up one level: the drive list. */
static void
show_drives_view (void)
{
    drives_view = TRUE;
    bin_view = FALSE;

    filter_clear ();

    reload_store (current_store);

    /* fill_store() leaves the address bar pointing at the folder we came from;
     * in the drives level the bar names the level itself. */
    if (address_entry)
        gtk_entry_set_text (GTK_ENTRY (address_entry), "My Computer");
    if (up_button)
        gtk_widget_set_sensitive (GTK_WIDGET (up_button), FALSE);

    history_record ("::drives");
}

/* View > My Computer (Drives) */
static void
on_show_drives (GtkMenuItem *menuitem, gpointer user_data)
{
    (void)menuitem;
    (void)user_data;
    show_drives_view ();
}

/* Toolbar > Drives */
static void
drives_clicked (GtkToolItem *item, gpointer user_data)
{
    (void)item;
    (void)user_data;
    show_drives_view ();
}

/* ============================================================================
 * Recycle Bin level
 *
 * The bin is not a directory. Its items live in the shell namespace under
 * CSIDL_BITBUCKET, they are stored under "$Rxxxxxx" names, and only the shell
 * knows which original path each one came from. Cabinet therefore enumerates
 * the namespace instead of the file system and keeps each row's absolute
 * parsing name; re-parsing that name later is how a restore is handed to the
 * shell's own "undelete" verb, which also returns the item to its original
 * folder and resolves name collisions there.
 * ============================================================================ */

/* The shell objects used below are apartment threaded. GTK may already have
 * initialised OLE for its drag and drop support, in which case the changed
 * mode result is harmless as long as we never call CoUninitialize. */
static void
ensure_shell_com (void)
{
    static gboolean tried = FALSE;

    if (tried)
        return;

    tried = TRUE;
    CoInitializeEx (NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
}

/* The GTK toplevel as a Win32 window, so shell dialogs get an owner. */
static HWND
cabinet_hwnd (void)
{
    if (!window || !gtk_widget_get_window (window))
        return NULL;

    return (HWND)GDK_WINDOW_HWND (gtk_widget_get_window (window));
}

/* Copy one of the shell's own display names out of a STRRET. */
static gboolean
shell_display_name (IShellFolder *folder, PCUITEMID_CHILD child, DWORD flags,
                    WCHAR *out, UINT out_chars)
{
    STRRET strret;

    if (!folder || !child || !out || out_chars == 0)
        return FALSE;

    out[0] = L'\0';
    if (FAILED (folder->GetDisplayNameOf (child, (SHGDNF)flags, &strret)))
        return FALSE;

    return SUCCEEDED (StrRetToBufW (&strret, child, out, out_chars));
}

/* Command id of the bin's restore verb inside a context menu. The canonical
 * verb is language independent, so it is tried first; the visible label is
 * only a fallback for shells that do not expose it. */
static int
find_restore_command (IContextMenu *menu, HMENU hmenu)
{
   CHAR verb[64] = {0};
    WCHAR label[128];
    int count;

    if (!menu || !hmenu)
        return 0;

    count = GetMenuItemCount (hmenu);

    for (int i = 0; i < count; i++) {
        verb[0] = L'\0';
        if (SUCCEEDED (menu->GetCommandString (i, GCS_VERBA, NULL,verb,  (UINT)sizeof verb)) &&
           _stricmp(verb, "undelete") == 0)
            return i + 1;
    }

    for (int i = 0; i < count; i++) {
        int n = 0;

        label[0] = L'\0';
        if (GetMenuStringW (hmenu, i, label, G_N_ELEMENTS (label), MF_BYPOSITION) <= 0)
            continue;

        for (; label[n] && n < (int)G_N_ELEMENTS (label) - 1; n++)
            label[n] = (WCHAR)towlower (label[n]);
        label[n] = L'\0';

        if (wcsstr (label, L"restore") || wcsstr (label, L"wiederherstellen") ||
            wcsstr (label, L"restaurer"))
            return i + 1;
    }

    return 0;
}

/* Ask the shell to restore one bin item. TRUE means the shell accepted the
 * command; the item then reappears at its original location. */
static gboolean
restore_bin_item (const char *utf8_parsing_name)
{
    gunichar2 *wpath;
    LPITEMIDLIST pidl = NULL;
    IShellFolder *parent = NULL;
    IContextMenu *menu = NULL;
    PCUITEMID_CHILD child = NULL;
    HMENU hmenu = NULL;
    gboolean restored = FALSE;

    if (!utf8_parsing_name || !*utf8_parsing_name)
        return FALSE;

    ensure_shell_com ();

    wpath = g_utf8_to_utf16 (utf8_parsing_name, -1, NULL, NULL, NULL);
    if (!wpath)
        return FALSE;

    HRESULT hr = SHParseDisplayName ((LPCWSTR)wpath, NULL, &pidl, 0, NULL);
    g_free (wpath);
    if (FAILED (hr) || !pidl)
        return FALSE;

    if (SUCCEEDED (SHBindToParent (pidl, IID_IShellFolder, (void **)&parent, &child)) && parent)
    {
        if (SUCCEEDED (parent->GetUIObjectOf (cabinet_hwnd (), 1, &child,
                                             IID_IContextMenu, NULL, (void **)&menu)) && menu)
        {
            hmenu = CreatePopupMenu ();
            if (hmenu && SUCCEEDED (menu->QueryContextMenu (hmenu, 0, 1, 0x7FFF, CMF_NORMAL)))
            {
                int id = find_restore_command (menu, hmenu);
                if (id > 0)
                {
                    CMINVOKECOMMANDINFOEX info = { 0 };
                    info.cbSize = sizeof (info);
                    info.hwnd = cabinet_hwnd ();
                    info.lpVerb = MAKEINTRESOURCEA (id - 1);
                    info.nShow = SW_SHOWNORMAL;
                    restored = SUCCEEDED (menu->InvokeCommand ((LPCMINVOKECOMMANDINFO)&info));
                }
            }
        }
    }

    if (hmenu) DestroyMenu (hmenu);
    if (menu) menu->Release ();
    if (parent) parent->Release ();
    ILFree (pidl);

    return restored;
}

static void
fill_bin_store (GtkListStore *store)
{
    GtkTreeIter iter;

    gtk_list_store_clear (store);
    ensure_shell_com ();

    LPITEMIDLIST bin_root = NULL;
    if (FAILED (SHGetFolderLocation (NULL, CSIDL_BITBUCKET, NULL, 0, &bin_root)) || !bin_root)
        return;

    IShellFolder *bin = NULL;
    if (FAILED (SHBindToObject (NULL, bin_root, NULL, IID_IShellFolder, (void **)&bin)) || !bin)
    {
        CoTaskMemFree (bin_root);
        return;
    }

    IEnumIDList *items = NULL;
    /* The cast is required: EnumObjects() takes the SHCONTF enum, and the ORed
     * flags are an int in C++. */
    if (FAILED (bin->EnumObjects (NULL, (SHCONTF)(SHCONTF_FOLDERS | SHCONTF_NONFOLDERS), &items)) || !items)
    {
        bin->Release ();
        CoTaskMemFree (bin_root);
        return;
    }

    LPITEMIDLIST child = NULL;
    while (items->Next (1, &child, NULL) == S_OK && child)
    {
        LPITEMIDLIST abs_pidl = ILCombine (bin_root, child);
        WCHAR name[MAX_PATH] = { 0 };
        gchar *utf8_path = NULL;

        if (abs_pidl)
        {
            PWSTR parsing = NULL;
            if (SUCCEEDED (SHGetNameFromIDList (abs_pidl, SIGDN_DESKTOPABSOLUTEPARSING, &parsing)) &&
                parsing)
            {
                utf8_path = g_utf16_to_utf8 ((gunichar2 *)parsing, -1, NULL, NULL, NULL);
                CoTaskMemFree (parsing);
            }
        }

        /* SHGDN_INFOLDER is the caption the shell itself shows: the original
         * file name, not the "$Rxxxxxx" name used inside the bin folder. */
        shell_display_name (bin, child, SHGDN_INFOLDER, name, MAX_PATH);

        gchar *display_name = name[0]
            ? g_utf16_to_utf8 ((gunichar2 *)name, -1, NULL, NULL, NULL)
            : NULL;

        if (utf8_path && display_name && *display_name &&
            name_matches_filter (display_name))
        {
            GdkPixbuf *pixbuf = extract_shell_icon (utf8_path);

            gtk_list_store_append (store, &iter);
            gtk_list_store_set (store, &iter,
                                COL_PATH, utf8_path,
                                COL_DISPLAY_NAME, display_name,
                                COL_PIXBUF, pixbuf,
                                COL_SIZE_BYTES, (guint64)0,
                                COL_SIZE_STR, "",
                                COL_IS_DIRECTORY, FALSE,
                                COL_TYPE_STR, "Deleted Item",
                                -1);

            if (pixbuf)
                g_object_unref (pixbuf);
        }

        g_free (display_name);
        g_free (utf8_path);
        if (abs_pidl)
            ILFree (abs_pidl);
        CoTaskMemFree (child);
        child = NULL;
    }

    items->Release ();
    bin->Release ();
    CoTaskMemFree (bin_root);
}

/* Go to the Recycle Bin level. */
static void
show_bin_view (void)
{
    bin_view = TRUE;
    drives_view = FALSE;

    filter_clear ();

    reload_store (current_store);

    if (address_entry)
        gtk_entry_set_text (GTK_ENTRY (address_entry), "Recycle Bin");
    if (up_button)
        gtk_widget_set_sensitive (GTK_WIDGET (up_button), FALSE);

    history_record ("::bin");
}

/* View > Recycle Bin */
static void
on_show_bin (GtkMenuItem *menuitem, gpointer user_data)
{
    (void)menuitem;
    (void)user_data;
    show_bin_view ();
}

/* Toolbar > Recycle Bin */
static void
bin_clicked (GtkToolItem *item, gpointer user_data)
{
    (void)item;
    (void)user_data;
    show_bin_view ();
}

/* Replay one location from the trail. */
static void
show_location (const char *location)
{
    if (g_strcmp0 (location, "::drives") == 0)
        show_drives_view ();
    else if (g_strcmp0 (location, "::bin") == 0)
        show_bin_view ();
    else
        load_directory (location);
}

/* Move delta entries through the trail: -1 is back, +1 is forward. */
static void
history_go (gint delta)
{
    GList *target;

    if (!nav_current)
        return;

    target = delta < 0 ? nav_current->prev : nav_current->next;
    if (!target)
        return;

    nav_current = target;
    nav_restoring = TRUE;
    show_location ((const char *) target->data);
    nav_restoring = FALSE;

    history_update_buttons ();
}

static void
back_clicked (GtkToolItem *item, gpointer user_data)
{
    (void)item;
    (void)user_data;
    history_go (-1);
}

static void
forward_clicked (GtkToolItem *item, gpointer user_data)
{
    (void)item;
    (void)user_data;
    history_go (1);
}

/* ============================================================================
 * Empty the whole Recycle Bin
 *
 * SHEmptyRecycleBinW() is the same call the shell's own disk cleanup utility
 * makes: it purges the bin of every volume in one go. The question is asked
 * here, so the shell is told not to stack its own confirmation and progress
 * window on top of it.
 * ============================================================================ */
static void
empty_bin_response (GtkDialog *dialog, gint response, gpointer user_data)
{
    (void)user_data;

    gtk_widget_destroy (GTK_WIDGET (dialog));

    if (response != GTK_RESPONSE_YES)
        return;

    ensure_shell_com ();

    HRESULT hr = SHEmptyRecycleBinW (cabinet_hwnd (), NULL,
                                     SHERB_NOCONFIRMATION | SHERB_NOPROGRESSUI |
                                     SHERB_NOSOUND);
    if (FAILED (hr))
    {
        GtkWidget *error = gtk_message_dialog_new (GTK_WINDOW (window),
                                                  GTK_DIALOG_DESTROY_WITH_PARENT,
                                                  GTK_MESSAGE_ERROR,
                                                  GTK_BUTTONS_CLOSE,
                                                  "The Recycle Bin could not be emptied.");
        gtk_window_set_title (GTK_WINDOW (error), "Recycle Bin");
        g_signal_connect_swapped (error, "response",
                                  G_CALLBACK (gtk_widget_destroy), error);
        gtk_widget_show (error);
    }

    reload_store (current_store);
}

static void
empty_bin_prompt (void)
{
    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
                                               GTK_DIALOG_DESTROY_WITH_PARENT,
                                               GTK_MESSAGE_QUESTION,
                                               GTK_BUTTONS_YES_NO,
                                               "Delete all items in the Recycle Bin?");
    gtk_window_set_title (GTK_WINDOW (dialog), "Empty Recycle Bin");
    g_signal_connect (dialog, "response", G_CALLBACK (empty_bin_response), NULL);
    gtk_widget_show (dialog);
}

static void
empty_bin_with_menu (GtkMenuItem *menuitem, gpointer user_data)
{
    (void)menuitem;
    (void)user_data;
    empty_bin_prompt ();
}

/* ============================================================================
 * Operation failures
 *
 * A file operation used to fail silently: the task recorded lastError and the
 * progress window just said "Complete". The worker now counts every failure,
 * and the completion callback explains the first one with the system's own
 * message so the user knows which item and which cause. */
static gchar *
system_error_text (guint32 code)
{
    wchar_t *buffer = NULL;
    gchar *text = NULL;

    DWORD len = FormatMessageW (FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                FORMAT_MESSAGE_FROM_SYSTEM |
                                FORMAT_MESSAGE_IGNORE_INSERTS,
                                NULL, (DWORD) code,
                                MAKELANGID (LANG_NEUTRAL, SUBLANG_DEFAULT),
                                (LPWSTR) &buffer, 0, NULL);

    if (len && buffer)
        text = g_utf16_to_utf8 ((gunichar2 *) buffer, -1, NULL, NULL, NULL);
    if (buffer)
        LocalFree (buffer);

    if (!text || !*text)
        return g_strdup_printf ("Error %u.", code);

    g_strstrip (text);
    return text;
}

static void
show_operation_error (PtkFileTask *task, const char *action)
{
    guint32 failures = ptk_file_task_error_count (task);
    if (failures == 0)
        return;

    gchar *reason = system_error_text (ptk_file_task_last_error_code (task));
    const wchar_t *wfile = ptk_file_task_last_error_file (task);
    gchar *file = (wfile && *wfile)
        ? g_utf16_to_utf8 ((gunichar2 *) wfile, -1, NULL, NULL, NULL)
        : NULL;
    gchar *message;

    if (file && failures > 1)
        message = g_strdup_printf ("%u items could not be %s.\n\n"
                                   "First failure: %s\n\n%s",
                                   failures, action, file, reason);
    else if (file)
        message = g_strdup_printf ("\xe2\x80\x9c%s\xe2\x80\x9d could not be %s.\n\n%s",
                                   file, action, reason);
    else
        message = g_strdup_printf ("The operation could not be %s.\n\n%s",
                                   action, reason);

    GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
                                                GTK_DIALOG_DESTROY_WITH_PARENT,
                                                GTK_MESSAGE_ERROR,
                                                GTK_BUTTONS_CLOSE,
                                                "%s", message);
    gtk_window_set_title (GTK_WINDOW (dialog), "Cabinet");
    g_signal_connect_swapped (dialog, "response",
                              G_CALLBACK (gtk_widget_destroy), dialog);
    gtk_widget_show (dialog);

    g_free (message);
    g_free (file);
    g_free (reason);
}

/* ============================================================================
 * Task completion callback – refreshes the view
 * ============================================================================ */
static void on_task_complete(struct PtkFileTask* task, gboolean success, gpointer user_data)
{
    const char *action = user_data ? (const char *) user_data : "completed";
    (void)success;

    /* success is FALSE for a user cancellation too; the failure count is what
     * tells a deliberate stop apart from an operation that went wrong. */
    show_operation_error (task, action);

    /* Stay on whatever level is showing - a copy can finish while the view is
     * on the drive list, and refilling with the old folder would be wrong. */
    reload_store(current_store);
    /* Task dialog lifecycle is managed by file-task-win.cpp; 
       we only refresh the file list here. */
}

/* ============================================================================
 * Helper: collect all selected file paths
 * ============================================================================ */
/* Rows selected in the view, whatever level is showing. The Recycle Bin needs
 * its own items and they are shell parsing names rather than file paths, so
 * this part is deliberately not level aware. */
static GList* get_selected_paths_unfiltered(void)
{
    GList *filepaths = NULL;
    GList *selected_paths = NULL;

    if (!current_view || !current_store)
        return NULL;

    if (GTK_IS_ICON_VIEW(current_view)) {
        selected_paths = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(current_view));
    } else if (GTK_IS_TREE_VIEW(current_view)) {
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(current_view));
        selected_paths = gtk_tree_selection_get_selected_rows(sel, NULL);
    }

    for (GList *l = selected_paths; l; l = l->next) {
        GtkTreePath *path = (GtkTreePath *)l->data;
        GtkTreeIter iter;
        if (gtk_tree_model_get_iter(GTK_TREE_MODEL(current_store), &iter, path)) {
            gchar *filepath = NULL;
            gtk_tree_model_get(GTK_TREE_MODEL(current_store), &iter, COL_PATH, &filepath, -1);
            if (filepath)
                filepaths = g_list_append(filepaths, filepath);
        }
    }

    if (selected_paths)
        g_list_free_full(selected_paths, (GDestroyNotify)gtk_tree_path_free);

    return filepaths;
}

/* Selected rows as a count and a total size, for the status bar. Folders are
 * counted but not added to the size, as Explorer and Finder both do. */
static void
selection_stats (guint *count, guint64 *bytes)
{
    GList *rows = NULL;

    *count = 0;
    *bytes = 0;

    if (!current_view || !current_store)
        return;

    if (GTK_IS_ICON_VIEW (current_view))
        rows = gtk_icon_view_get_selected_items (GTK_ICON_VIEW (current_view));
    else if (GTK_IS_TREE_VIEW (current_view))
        rows = gtk_tree_selection_get_selected_rows (
                   gtk_tree_view_get_selection (GTK_TREE_VIEW (current_view)), NULL);

    for (GList *l = rows; l; l = l->next)
    {
        GtkTreeIter iter;
        guint64 size = 0;
        gboolean is_dir = TRUE;

        if (!gtk_tree_model_get_iter (GTK_TREE_MODEL (current_store), &iter,
                                      (GtkTreePath *) l->data))
            continue;

        gtk_tree_model_get (GTK_TREE_MODEL (current_store), &iter,
                            COL_SIZE_BYTES, &size, COL_IS_DIRECTORY, &is_dir, -1);

        (*count)++;
        if (!is_dir)
            *bytes += size;
    }

    if (rows)
        g_list_free_full (rows, (GDestroyNotify) gtk_tree_path_free);
}

/* "12 items, 3 selected (4.2 MB)" on the left, free space on the right. */
static void
status_refresh (void)
{
    if (!status_count)
        return;

    gint total = current_store
        ? gtk_tree_model_iter_n_children (GTK_TREE_MODEL (current_store), NULL)
        : 0;

    guint selected = 0;
    guint64 selected_bytes = 0;
    selection_stats (&selected, &selected_bytes);

    gchar *text;
    if (selected == 0)
        text = g_strdup_printf ("%d item%s", total, total == 1 ? "" : "s");
    else
    {
        gchar *size = format_size (selected_bytes);
        text = g_strdup_printf ("%d item%s, %u selected (%s)",
                                total, total == 1 ? "" : "s",
                                selected, size);
        g_free (size);
    }

    gtk_label_set_text (GTK_LABEL (status_count), text);
    g_free (text);

    if (status_space)
    {
        gchar *free_text = NULL;

        if (!drives_view && !bin_view && parent)
        {
            ULARGE_INTEGER free_bytes;
            gunichar2 *wide = g_utf8_to_utf16 (parent, -1, NULL, NULL, NULL);

            if (wide && GetDiskFreeSpaceExW ((LPCWSTR) wide, &free_bytes, NULL, NULL))
            {
                gchar *size = format_size (free_bytes.QuadPart);
                free_text = g_strdup_printf ("%s free", size);
                g_free (size);
            }

            g_free (wide);
        }

        gtk_label_set_text (GTK_LABEL (status_space), free_text ? free_text : "");
        g_free (free_text);
    }
}

/* The file verbs (delete, trash, rename, cut, copy, paste, new) must never run
 * on a pseudo level's rows: in the drives view a row is a volume root and in
 * the bin it is a shell parsing name, and neither is a path the file tasks can
 * touch. Reporting no selection here turns all of them into no-ops. */
static GList* get_all_selected_filepaths(void)
{
    if (drives_view || bin_view)
        return NULL;

    return get_selected_paths_unfiltered ();
}

/* Restore every selected bin item through the shell. */
static void
restore_selected_bin_items (void)
{
    GList *paths = get_selected_paths_unfiltered ();
    guint failed = 0;

    if (!paths)
        return;

    for (GList *l = paths; l; l = l->next)
        if (!restore_bin_item ((const char *)l->data))
            failed++;

    g_list_free_full (paths, g_free);

    reload_store (current_store);

    if (failed > 0)
    {
        gchar *msg = g_strdup_printf ("%u item%s could not be restored.",
                                     failed, failed == 1 ? "" : "s");
        GtkWidget *dialog = gtk_message_dialog_new (GTK_WINDOW (window),
                                                   GTK_DIALOG_DESTROY_WITH_PARENT,
                                                   GTK_MESSAGE_ERROR,
                                                   GTK_BUTTONS_CLOSE,
                                                   "%s", msg);
        gtk_window_set_title (GTK_WINDOW (dialog), "Recycle Bin");
        g_signal_connect_swapped (dialog, "response", G_CALLBACK (gtk_widget_destroy), dialog);
        gtk_widget_show (dialog);
        g_free (msg);
    }
}

/* ============================================================================
 * File-task wrappers for DELETE, TRASH, RENAME
 * ============================================================================ */
static void delete_selected_files_task(void)
{
    GList *paths = get_all_selected_filepaths();
    if (!paths) return;

    struct PtkFileTask* task = ptk_file_task_new(PTK_TASK_DELETE);
    if (!task) {
        g_list_free_full(paths, g_free);
        return;
    }

    for (GList *l = paths; l; l = l->next) {
        gunichar2 *wpath = g_utf8_to_utf16((const gchar*)l->data, -1, NULL, NULL, NULL);
        if (wpath) {
            ptk_file_task_add_source(task, (const wchar_t*)wpath);
            g_free(wpath);
        }
    }
    g_list_free_full(paths, g_free);

    ptk_file_task_set_parent_window(task, GTK_WINDOW(window));
    ptk_file_task_set_complete_notify(task, on_task_complete,
                                      (gpointer) "deleted");
    ptk_file_task_run(task);
}

static void trash_selected_files_task(void)
{
    GList *paths = get_all_selected_filepaths();
    if (!paths) return;

    struct PtkFileTask* task = ptk_file_task_new(PTK_TASK_TRASH);
    if (!task) {
        g_list_free_full(paths, g_free);
        return;
    }

    for (GList *l = paths; l; l = l->next) {
        gunichar2 *wpath = g_utf8_to_utf16((const gchar*)l->data, -1, NULL, NULL, NULL);
        if (wpath) {
            ptk_file_task_add_source(task, (const wchar_t*)wpath);
            g_free(wpath);
        }
    }
    g_list_free_full(paths, g_free);

    ptk_file_task_set_parent_window(task, GTK_WINDOW(window));
    ptk_file_task_set_complete_notify(task, on_task_complete,
                                      (gpointer) "moved to the Recycle Bin");
    ptk_file_task_run(task);
}

static void rename_file_task(const char* old_path, const char* new_name)
{
    if (!old_path || !new_name || !*new_name) return;

    gchar *dir = g_path_get_dirname(old_path);
    gchar *new_path = g_build_filename(dir, new_name, NULL);
    g_free(dir);

    if (g_strcmp0(old_path, new_path) == 0) {
        g_free(new_path);
        return;
    }

    gunichar2 *wsrc = g_utf8_to_utf16(old_path, -1, NULL, NULL, NULL);
    gunichar2 *wdst = g_utf8_to_utf16(new_path, -1, NULL, NULL, NULL);

    if (wsrc && wdst) {
        struct PtkFileTask* task = ptk_file_task_new(PTK_TASK_RENAME);
        if (task) {
            ptk_file_task_add_source(task, (const wchar_t*)wsrc);
            ptk_file_task_set_destination(task, (const wchar_t*)wdst);
            ptk_file_task_set_parent_window(task, GTK_WINDOW(window));
            ptk_file_task_set_complete_notify(task, on_task_complete,
                                              (gpointer) "renamed");
            ptk_file_task_run(task);
        }
    }

    g_free(wsrc);
    g_free(wdst);
    g_free(new_path);
}

static void rename_with_menu(GtkMenuItem *menuitem, gpointer user_data)
{
    (void)menuitem;
    (void)user_data;

    GList *paths = get_all_selected_filepaths();
    if (!paths) return;

    const char* filepath = (const char*)paths->data;
    gchar *basename = g_path_get_basename(filepath);

    GtkWidget *dialog = gtk_dialog_new_with_buttons("Rename",
                                                    GTK_WINDOW(window),
                                                    (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                                    "_Cancel", GTK_RESPONSE_CANCEL,
                                                    "_Rename", GTK_RESPONSE_ACCEPT,
                                                    NULL);

    GtkWidget *content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    GtkWidget *grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 24);
    gtk_container_add(GTK_CONTAINER(content_area), grid);

    GtkWidget *label = gtk_label_new_with_mnemonic("_New Name:");
    gtk_grid_attach(GTK_GRID(grid), label, 0, 0, 1, 1);

    GtkWidget *entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), basename);
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_grid_attach(GTK_GRID(grid), entry, 1, 0, 1, 1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), entry);

    gtk_widget_show_all(dialog);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

    gint response = gtk_dialog_run(GTK_DIALOG(dialog));

    if (response == GTK_RESPONSE_ACCEPT) {
        const gchar *new_name = gtk_entry_get_text(GTK_ENTRY(entry));
        if (new_name && *new_name)
            rename_file_task(filepath, new_name);
    }

    gtk_widget_destroy(dialog);
    g_list_free_full(paths, g_free);
    g_free(basename);
}

static void trash_with_menu(GtkMenuItem *menuitem, gpointer user_data)
{
    (void)menuitem;
    (void)user_data;
    trash_selected_files_task();
}


/* New function to create a new folder */
static void new_folder_clicked(GtkMenuItem *menuitem, gpointer user_data) {
    /* A new folder needs a real directory as its parent. In the drives level
     * there is none, and the action must not silently fall through to the
     * folder the user last came from. */
    if (drives_view || bin_view)
        return;

    GtkWidget *dialog;
    GtkWidget *content_area;
    GtkWidget *grid;
    GtkWidget *label;
    GtkWidget *entry;
    gint response;
    gchar *folder_name;
    gchar *folder_path;

    dialog = gtk_dialog_new_with_buttons("New Folder",
                                         GTK_WINDOW(window),
                                         (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                         "_Cancel", GTK_RESPONSE_CANCEL,
                                         "_Create", GTK_RESPONSE_ACCEPT,
                                         NULL);

    content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 24);
    gtk_container_add(GTK_CONTAINER(content_area), grid);

    label = gtk_label_new_with_mnemonic("_Folder Name:");
    gtk_grid_attach(GTK_GRID(grid), label, 0, 0, 1, 1);

    entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), "New Folder");
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_grid_attach(GTK_GRID(grid), entry, 1, 0, 1, 1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), entry);

    gtk_widget_show_all(dialog);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

    response = gtk_dialog_run(GTK_DIALOG(dialog));

    if (response == GTK_RESPONSE_ACCEPT) {
        folder_name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));

        if (folder_name && *folder_name) {
            folder_path = g_build_filename(parent, folder_name, NULL);

            // Use native Windows CreateDirectoryW for Unicode-safe behavior
            gunichar2 *wfolder = g_utf8_to_utf16(folder_path, -1, NULL, NULL, NULL);
            if (wfolder) {
                /* An existing name is not a success: the user would see no
                   new folder and no message.  Show the error instead. */
                if (CreateDirectoryW((LPCWSTR)wfolder, NULL)) {
                    fill_store(current_store);
                } else {
                    GtkWidget *error_dialog;
                    error_dialog = gtk_message_dialog_new(GTK_WINDOW(window),
                                                          GTK_DIALOG_DESTROY_WITH_PARENT,
                                                          GTK_MESSAGE_ERROR,
                                                          GTK_BUTTONS_CLOSE,
                                                          "Failed to create folder '%s'", 
                                                          folder_name);
                    gtk_dialog_run(GTK_DIALOG(error_dialog));
                    gtk_widget_destroy(error_dialog);
                }
                g_free(wfolder);
            } else {
                // Fallback if wfolder is NULL
                if (g_mkdir_with_parents(folder_path, 0755) == 0) {
                    fill_store(current_store);
                } else {
                    GtkWidget *error_dialog;
                    error_dialog = gtk_message_dialog_new(GTK_WINDOW(window),
                                                          GTK_DIALOG_DESTROY_WITH_PARENT,
                                                          GTK_MESSAGE_ERROR,
                                                          GTK_BUTTONS_CLOSE,
                                                          "Failed to create folder '%s'", 
                                                          folder_name);
                    gtk_dialog_run(GTK_DIALOG(error_dialog));
                    gtk_widget_destroy(error_dialog);
                }
            }
            g_free(folder_path);
        }
        g_free(folder_name);
    }

    gtk_widget_destroy(dialog);
}

/* New function to create a new file */
void new_file_clicked(GtkMenuItem *menuitem, gpointer user_data) {
    /* See new_folder_clicked(): a pseudo level is not a destination. */
    if (drives_view || bin_view)
        return;

    GtkWidget *dialog;
    GtkWidget *content_area;
    GtkWidget *grid;
    GtkWidget *label;
    GtkWidget *entry;
    gint response;
    gchar *file_name;
    gchar *file_path;
    GError *error = NULL;

    dialog = gtk_dialog_new_with_buttons("New File",
                                         GTK_WINDOW(window),
                                         (GtkDialogFlags)(GTK_DIALOG_MODAL | GTK_DIALOG_DESTROY_WITH_PARENT),
                                         "_Cancel", GTK_RESPONSE_CANCEL,
                                         "_Create", GTK_RESPONSE_ACCEPT,
                                         NULL);

    content_area = gtk_dialog_get_content_area(GTK_DIALOG(dialog));
    grid = gtk_grid_new();
    gtk_grid_set_row_spacing(GTK_GRID(grid), 6);
    gtk_grid_set_column_spacing(GTK_GRID(grid), 12);
    gtk_container_set_border_width(GTK_CONTAINER(grid), 24);
    gtk_container_add(GTK_CONTAINER(content_area), grid);

    label = gtk_label_new_with_mnemonic("_File Name:");
    gtk_grid_attach(GTK_GRID(grid), label, 0, 0, 1, 1);

    entry = gtk_entry_new();
    gtk_entry_set_text(GTK_ENTRY(entry), "New File.txt");
    gtk_entry_set_activates_default(GTK_ENTRY(entry), TRUE);
    gtk_widget_set_hexpand(entry, TRUE);
    gtk_grid_attach(GTK_GRID(grid), entry, 1, 0, 1, 1);
    gtk_label_set_mnemonic_widget(GTK_LABEL(label), entry);

    gtk_widget_show_all(dialog);
    gtk_dialog_set_default_response(GTK_DIALOG(dialog), GTK_RESPONSE_ACCEPT);

    response = gtk_dialog_run(GTK_DIALOG(dialog));

    if (response == GTK_RESPONSE_ACCEPT) {
        file_name = g_strdup(gtk_entry_get_text(GTK_ENTRY(entry)));

        if (file_name && *file_name) {
            file_path = g_build_filename(parent, file_name, NULL);

            // Create file using native CreateFileW to avoid encoding issues
            gunichar2 *wfile = g_utf8_to_utf16(file_path, -1, NULL, NULL, NULL);
            if (wfile) {
                HANDLE h = CreateFileW((LPCWSTR)wfile,
                                        GENERIC_WRITE,
                                        0,
                                        NULL,
                                        CREATE_NEW,
                                        FILE_ATTRIBUTE_NORMAL,
                                        NULL);
                if (h != INVALID_HANDLE_VALUE) {
                    CloseHandle(h);
                    fill_store(current_store);
                } else {
                    GtkWidget *error_dialog;
                    error_dialog = gtk_message_dialog_new(GTK_WINDOW(window),
                                                          GTK_DIALOG_DESTROY_WITH_PARENT,
                                                          GTK_MESSAGE_ERROR,
                                                          GTK_BUTTONS_CLOSE,
                                                          "Failed to create file '%s'", file_name);
                    gtk_dialog_run(GTK_DIALOG(error_dialog));
                    gtk_widget_destroy(error_dialog);
                }
                g_free(wfile);
            } else {
                // Fallback if wfile is NULL
                if (g_file_set_contents(file_path, "", 0, &error)) {
                    fill_store(current_store);
                } else {
                    GtkWidget *error_dialog;
                    error_dialog = gtk_message_dialog_new(GTK_WINDOW(window),
                                                          GTK_DIALOG_DESTROY_WITH_PARENT,
                                                          GTK_MESSAGE_ERROR,
                                                          GTK_BUTTONS_CLOSE,
                                                          "Failed to create file '%s': %s", 
                                                          file_name, 
                                                          error ? error->message : "Unknown error");
                    gtk_dialog_run(GTK_DIALOG(error_dialog));
                    gtk_widget_destroy(error_dialog);
                    
                    if (error) {
                        g_error_free(error);
                    }
                }
            }
            g_free(file_path);
        }
        g_free(file_name);
    }

    gtk_widget_destroy(dialog);
}

static gint
sort_func (GtkTreeModel *model,
           GtkTreeIter  *a,
           GtkTreeIter  *b,
           gpointer      user_data)
{
  gboolean is_dir_a, is_dir_b;
  gchar *name_a, *name_b;
  int ret;

  /* We need this function because we want to sort
   * folders before files.
   */

  gtk_tree_model_get (model, a,
                      COL_IS_DIRECTORY, &is_dir_a,
                      COL_DISPLAY_NAME, &name_a,
                      -1);

  gtk_tree_model_get (model, b,
                      COL_IS_DIRECTORY, &is_dir_b,
                      COL_DISPLAY_NAME, &name_b,
                      -1);

  if (!is_dir_a && is_dir_b)
    ret = 1;
  else if (is_dir_a && !is_dir_b)
    ret = -1;
  else
    {
      ret = g_utf8_collate (name_a, name_b);
    }

  g_free (name_a);
  g_free (name_b);

  return ret;
}

/* One comparison for every sortable column: folders always first, then the
 * column's own value, then the name as a tie-break so equal sizes or dates do
 * not shuffle around between reloads. */
static gint
sort_by_column (GtkTreeModel *model,
                GtkTreeIter  *a,
                GtkTreeIter  *b,
                gpointer      user_data)
{
  const gint column = GPOINTER_TO_INT (user_data);
  gboolean is_dir_a = FALSE, is_dir_b = FALSE;

  gtk_tree_model_get (model, a, COL_IS_DIRECTORY, &is_dir_a, -1);
  gtk_tree_model_get (model, b, COL_IS_DIRECTORY, &is_dir_b, -1);

  if (is_dir_a != is_dir_b)
    return is_dir_a ? -1 : 1;

  gint result = 0;

  if (column == COL_SIZE_BYTES)
    {
      guint64 size_a = 0, size_b = 0;
      gtk_tree_model_get (model, a, COL_SIZE_BYTES, &size_a, -1);
      gtk_tree_model_get (model, b, COL_SIZE_BYTES, &size_b, -1);
      result = (size_a < size_b) ? -1 : (size_a > size_b) ? 1 : 0;
    }
  else if (column == COL_MODIFIED)
    {
      guint64 time_a = 0, time_b = 0;
      gtk_tree_model_get (model, a, COL_MODIFIED, &time_a, -1);
      gtk_tree_model_get (model, b, COL_MODIFIED, &time_b, -1);
      result = (time_a < time_b) ? -1 : (time_a > time_b) ? 1 : 0;
    }
  else if (column == COL_TYPE_STR)
    {
      gchar *type_a = NULL, *type_b = NULL;
      gtk_tree_model_get (model, a, COL_TYPE_STR, &type_a, -1);
      gtk_tree_model_get (model, b, COL_TYPE_STR, &type_b, -1);
      result = g_utf8_collate (type_a ? type_a : "", type_b ? type_b : "");
      g_free (type_a);
      g_free (type_b);
    }

  if (result == 0)
    {
      gchar *name_a = NULL, *name_b = NULL;
      gtk_tree_model_get (model, a, COL_DISPLAY_NAME, &name_a, -1);
      gtk_tree_model_get (model, b, COL_DISPLAY_NAME, &name_b, -1);
      result = g_utf8_collate (name_a ? name_a : "", name_b ? name_b : "");
      g_free (name_a);
      g_free (name_b);
    }

  return result;
}

static GtkListStore *
create_store (void)
{
  GtkListStore *store;

  store = gtk_list_store_new (NUM_COLS,
                                G_TYPE_STRING,     /* COL_PATH */
                              G_TYPE_STRING,     /* COL_DISPLAY_NAME */
                              GDK_TYPE_PIXBUF,   /* COL_PIXBUF */
                              G_TYPE_UINT64,     /* COL_SIZE_BYTES */
                              G_TYPE_STRING,     /* COL_SIZE_STR */
                              G_TYPE_BOOLEAN,    /* COL_IS_DIRECTORY */
                              G_TYPE_UINT64,     /* COL_MODIFIED */
                              G_TYPE_STRING,     /* COL_MODIFIED_STR */
                              G_TYPE_STRING);    /* COL_TYPE_STR */


  /* Folders first, then the chosen column - the same order Finder keeps when
     its sort menu changes. Every sortable column gets its own comparison so a
     header click sorts by that column without scattering folders. */
  gtk_tree_sortable_set_default_sort_func (GTK_TREE_SORTABLE (store),
                                           sort_func,
                                           NULL, NULL);

  gtk_tree_sortable_set_sort_func (GTK_TREE_SORTABLE (store), COL_DISPLAY_NAME,
                                   sort_by_column,
                                   GINT_TO_POINTER (COL_DISPLAY_NAME), NULL);
  gtk_tree_sortable_set_sort_func (GTK_TREE_SORTABLE (store), COL_SIZE_BYTES,
                                   sort_by_column,
                                   GINT_TO_POINTER (COL_SIZE_BYTES), NULL);
  gtk_tree_sortable_set_sort_func (GTK_TREE_SORTABLE (store), COL_MODIFIED,
                                   sort_by_column,
                                   GINT_TO_POINTER (COL_MODIFIED), NULL);
  gtk_tree_sortable_set_sort_func (GTK_TREE_SORTABLE (store), COL_TYPE_STR,
                                   sort_by_column,
                                   GINT_TO_POINTER (COL_TYPE_STR), NULL);

  gtk_tree_sortable_set_sort_column_id (GTK_TREE_SORTABLE (store),
                                        COL_DISPLAY_NAME,
                                        GTK_SORT_ASCENDING);

  return store;
}

static void
item_activated (GtkIconView *icon_view,
                GtkTreePath *tree_path,
                gpointer     user_data)
{
  GtkListStore *store;
  gchar *path = NULL;
  GtkTreeIter iter;
  gboolean is_dir;

  store = GTK_LIST_STORE (user_data);

  /* The row can disappear between the click and this handler, for example
     when a task finishes; then there is no iter to read. */
  if (!gtk_tree_model_get_iter (GTK_TREE_MODEL (store), &iter, tree_path))
    return;
  gtk_tree_model_get (GTK_TREE_MODEL (store), &iter,
                      COL_PATH, &path,
                      COL_IS_DIRECTORY, &is_dir,
                      -1);

  if (!is_dir)
    {
      open_file(path);
      g_free (path);
      return;
    }

  /* A bin row is a shell parsing name; activating it restores the item rather
     than trying to open "$Rxxxxxx" as a file. */
  if (bin_view)
    {
      gboolean restored = restore_bin_item (path);
      g_free (path);
      if (restored)
        reload_store (store);
      return;
    }

  /* Descend. navigate_to() copies the path, so the string that came out of the
     model is still ours to release. */
  navigate_to (path);
  g_free (path);

  /* Sensitize the up button */
  gtk_widget_set_sensitive (GTK_WIDGET (up_button), TRUE);
}

static void
item_activated_listview (GtkTreeView *tree_view,
                         GtkTreePath *tree_path,
                         GtkTreeViewColumn *column,
                         gpointer     user_data)
{
        GtkListStore *store = GTK_LIST_STORE(user_data);
    gchar *path = NULL;
    GtkTreeIter iter;
    gboolean is_dir;

    if (!gtk_tree_model_get_iter(GTK_TREE_MODEL(store), &iter, tree_path))
        return;
    gtk_tree_model_get(GTK_TREE_MODEL(store), &iter,
                        COL_PATH, &path,
                        COL_IS_DIRECTORY, &is_dir,
                        -1);

    if (!is_dir) {
        open_file(path);
        g_free(path);
        return;
    }

    /* Same restore-on-activate as the icon view. */
    if (bin_view) {
        gboolean restored = restore_bin_item(path);
        g_free(path);
        if (restored)
            reload_store(store);
        return;
    }

    /* Descend (see item_activated for why the string is released here). */
    navigate_to(path);
    g_free(path);

    /* From a volume root Up still has the drives view to return to. */
    gtk_widget_set_sensitive(GTK_WIDGET(up_button), TRUE);
}

/* Unified Copy/Cut helper with CF_HDROP + CFSTR_PREFERREDDROPEFFECT.
 * The implementation lives in lib/winutil (win_clipboard_copy_files). */
void copy_or_cut_to_clipboard(GList *filepaths, bool cut) {
    win_clipboard_copy_files(filepaths, cut);
}

// Helper function for copy/cut operations
static void get_selected_filepaths(bool cut) {
    GList *paths = get_all_selected_filepaths();
    if (paths) {
        copy_or_cut_to_clipboard(paths, cut);
        g_list_free_full(paths, g_free);
    }
}

static const char* get_first_selected_filepath(void) {
    /* Same rule as get_all_selected_filepaths(): nothing in a pseudo level is
       a file the delete/rename path may act on. */
    if (drives_view || bin_view) return NULL;

    if (!current_view || !current_store) return NULL;

    GList *selected_paths = NULL;
    GtkTreePath *path = NULL;
    GtkTreeIter iter;
    gchar *filepath = NULL;

    if (GTK_IS_ICON_VIEW(current_view)) {
        selected_paths = gtk_icon_view_get_selected_items(GTK_ICON_VIEW(current_view));
    } else if (GTK_IS_TREE_VIEW(current_view)) {
        GtkTreeSelection *sel = gtk_tree_view_get_selection(GTK_TREE_VIEW(current_view));
        selected_paths = gtk_tree_selection_get_selected_rows(sel, NULL);
    }

    if (selected_paths && g_list_length(selected_paths) > 0) {
        path = (GtkTreePath *)g_list_nth_data(selected_paths, 0);
        if (gtk_tree_model_get_iter(GTK_TREE_MODEL(current_store), &iter, path)) {
            gtk_tree_model_get(GTK_TREE_MODEL(current_store), &iter, COL_PATH, &filepath, -1);
        }
    }

    if (selected_paths) 
        g_list_free_full(selected_paths, (GDestroyNotify)gtk_tree_path_free);

    return filepath;
}



// Helper function for delete operation
static void get_selected_filepaths_for_delete() {
    const char* filepath = get_first_selected_filepath();
    if (filepath) {
        on_remove_item_activate(NULL, (gpointer)filepath);
        g_free((char*)filepath);  // Free the string
    }
}


// Toolbar callback functions (adapted from toolbar.c)
static void
onMenuItemUpClick(void)
{
    /* Already at a top level (My Computer, Recycle Bin). */
    if (drives_view || bin_view)
        return;

    /* Up from a volume root is the drive list, not the root again - the level
       Explorer calls My Computer. */
    if (is_drive_root(parent)) {
        show_drives_view();
        return;
    }

    gchar *dir_name = g_path_get_dirname(parent);
    navigate_to(dir_name);
    g_free(dir_name);
}

static void get_selected_filepaths(bool cut);
static void get_selected_filepaths_for_delete();

static void
onMenuItemCopyClick(void)
{
    get_selected_filepaths(false); // false = copy
}

static void
onMenuItemCutClick(void)
{
    get_selected_filepaths(true); // true = cut
}

static void
onMenuItemPasteClick(void)
{
    /* Paste uses the current folder as its destination and the drives level
       is not a folder, so there is nothing to paste into. */
    if (drives_view || bin_view)
        return;

    /* Paste using file-task API (COPY or MOVE) */
    if (!OpenClipboard(NULL)) {
        g_warning("Failed to open clipboard.");
        return;
    }

    HANDLE hDrop = GetClipboardData(CF_HDROP);
    if (!hDrop) {
        CloseClipboard();
        g_warning("No valid file in clipboard.");
        return;
    }

    HDROP hDropData = (HDROP)GlobalLock(hDrop);
    UINT count = DragQueryFileW(hDropData, 0xFFFFFFFF, NULL, 0);

    // Determine Copy vs Move
    DWORD effect = DROPEFFECT_COPY;
    UINT fmt = RegisterClipboardFormat(CFSTR_PREFERREDDROPEFFECT);
    HANDLE hEffect = GetClipboardData(fmt);
    if (hEffect) {
        DWORD* pEffect = (DWORD*)GlobalLock(hEffect);
        if (pEffect) {
            effect = *pEffect;
            GlobalUnlock(hEffect);
        }
    }

    enum PtkFileTaskType task_type = (effect == DROPEFFECT_MOVE) ? PTK_TASK_MOVE : PTK_TASK_COPY;
    struct PtkFileTask* task = ptk_file_task_new(task_type);
    if (!task) {
        GlobalUnlock(hDrop);
        CloseClipboard();
        return;
    }

    for (UINT i = 0; i < count; i++) {
        WCHAR buf[MAX_PATH];
        if (DragQueryFileW(hDropData, i, buf, MAX_PATH))
            ptk_file_task_add_source(task, (const wchar_t*)buf);
    }

    GlobalUnlock(hDrop);
    CloseClipboard();

    // Destination = current directory
    gunichar2 *wdest = g_utf8_to_utf16(parent, -1, NULL, NULL, NULL);
    if (wdest) {
        ptk_file_task_set_destination(task, (const wchar_t*)wdest);
        g_free(wdest);
    }

    ptk_file_task_set_parent_window(task, GTK_WINDOW(window));
    ptk_file_task_set_complete_notify(task, on_task_complete,
                                      (gpointer) (task_type == PTK_TASK_MOVE
                                                  ? "moved" : "copied"));
    ptk_file_task_run(task);
}

static void
onMenuItemDeleteClick(void)
{
    get_selected_filepaths_for_delete();
}

static void
onMenuItemNewFolderClick(void)
{
    new_folder_clicked(NULL, NULL);
}

static void
onMenuItemNewFileClick(void)
{
    new_file_clicked(NULL, NULL);
}

static void home_clicked (GtkToolItem *item, gpointer user_data)
{
    (void)item;
    (void)user_data;
    gchar user_home[MAX_PATH];

    if (SUCCEEDED(SHGetFolderPathA(NULL, CSIDL_PROFILE, NULL, 0, user_home))) {
        navigate_to(user_home);
    }
}

/* Function to handle drive selection from the combobox */
static void
drive_changed (GtkComboBox *combo_box,
               gpointer     user_data)
{
    (void)user_data;
    gchar *selected_drive = gtk_combo_box_text_get_active_text(GTK_COMBO_BOX_TEXT(combo_box));

    if (selected_drive) {
        /* Picking a drive from the toolbar leaves the drives level, if the
           view happened to be showing it. */
        navigate_to(selected_drive);
        g_free(selected_drive);
    }
}

static void
address_entry_activated(GtkEntry *entry, gpointer user_data)
{
    (void)user_data;
    const gchar *path = gtk_entry_get_text(entry);

    /* Typing the level's own name is how the address bar gets back to the
       drive list, mirroring Explorer's "My Computer" entry. */
    if (g_ascii_strcasecmp(path, "My Computer") == 0 ||
        g_ascii_strcasecmp(path, "Drives") == 0) {
        show_drives_view();
        return;
    }

    /* ... and "Recycle Bin" is how it gets to the bin. */
    if (g_ascii_strcasecmp(path, "Recycle Bin") == 0 ||
        g_ascii_strcasecmp(path, "Trash") == 0 ||
        g_ascii_strcasecmp(path, "Bin") == 0) {
        show_bin_view();
        return;
    }

    if (g_file_test(path, G_FILE_TEST_IS_DIR))
    {
        navigate_to(path);
    }
    else
    {
        g_warning("Invalid path: %s", path);
    }
}

static void show_about_dialog(GtkWidget *widget, gpointer data)
{
  GtkWidget *about_dialog;
  
  const gchar *authors[] = {
    "Cabinet Developer",
    NULL
  };
  
  about_dialog = gtk_about_dialog_new();
  gtk_about_dialog_set_program_name(GTK_ABOUT_DIALOG(about_dialog), "Cabinet File Browser");
  gtk_about_dialog_set_version(GTK_ABOUT_DIALOG(about_dialog), "1.0");
  gtk_about_dialog_set_copyright(GTK_ABOUT_DIALOG(about_dialog), "© 2025 Cabinet Developers");
  gtk_about_dialog_set_comments(GTK_ABOUT_DIALOG(about_dialog), 
                               "A simple file browser using GTK IconView");
  gtk_about_dialog_set_authors(GTK_ABOUT_DIALOG(about_dialog), authors);
  gtk_about_dialog_set_website(GTK_ABOUT_DIALOG(about_dialog), "https://example.com/cabinet");
  
 // Load folder icon from DLL as logo
  GdkPixbuf *logo = pngdll_load_pixbuf(RES_FOLDER, 48, 48);
 if (logo) {
      gtk_about_dialog_set_logo(GTK_ABOUT_DIALOG(about_dialog), logo);
      g_object_unref(logo);
  }

  gtk_window_set_transient_for(GTK_WINDOW(about_dialog), GTK_WINDOW(window));
  
  gtk_dialog_run(GTK_DIALOG(about_dialog));
  gtk_widget_destroy(about_dialog);
}

static void
selection_changed_cb (GtkIconView *icon_view, gpointer user_data)
{
    (void) icon_view;
    (void) user_data;

    /* Both views share this handler; the status bar follows the selection. */
    status_refresh ();
}

static void close_window(void)
{
  session_save ();

  status_count = NULL;
  status_space = NULL;
  hidden_mi = NULL;

  gtk_widget_destroy (window);
  window = NULL;

  if (file_pixbuf) g_object_unref (file_pixbuf);
  file_pixbuf = NULL;

  if (folder_pixbuf) g_object_unref (folder_pixbuf);
  folder_pixbuf = NULL;
}

void Properties_shortcut(const char* filepath) {
    if (!filepath) return;

    WCHAR *wide_path = win_utf8_to_wide(filepath);
    if (!wide_path) return;

    SHELLEXECUTEINFOW sei = {0};
    sei.cbSize = sizeof(SHELLEXECUTEINFOW);
    sei.lpVerb = L"properties";
    sei.lpFile = wide_path;
    sei.nShow = SW_SHOW;
    sei.fMask = SEE_MASK_INVOKEIDLIST;

    ShellExecuteExW(&sei);
    g_free(wide_path);
}

void open_with_exe(const char* filepath) {
    if (!filepath) return;

    gchar *exe_dir = win_executable_dir();
    gchar *openwith_path = g_build_filename(exe_dir, "openwith.exe", NULL);
    WCHAR *wide_filepath = win_utf8_to_wide(filepath);
    WCHAR *exe_path = win_utf8_to_wide(openwith_path);
    g_free(exe_dir);
    g_free(openwith_path);

    if (!wide_filepath || !exe_path) {
        g_free(wide_filepath);
        g_free(exe_path);
        return;
    }

    // With no GTK picker next to us there is nothing to fall back to but the
    // shell: the "openas" verb is exactly how Explorer shows its own picker,
    // which beats a dead-end error box.
    if (GetFileAttributesW(exe_path) == INVALID_FILE_ATTRIBUTES) {
        SHELLEXECUTEINFOW sei = {0};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_INVOKEIDLIST | SEE_MASK_NOASYNC;
        sei.lpVerb = L"openas";
        sei.lpFile = wide_filepath;
        sei.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei)) {
            MessageBoxW(NULL, L"Failed to open the Open With dialog", L"Error", MB_OK | MB_ICONERROR);
        }
        g_free(wide_filepath);
        g_free(exe_path);
        return;
    }

    std::wstring cmdline = L"\"";
    cmdline += exe_path;
    cmdline += L"\" \"";
    cmdline += wide_filepath;
    cmdline += L"\"";

    STARTUPINFOW si = { sizeof(si) };
    PROCESS_INFORMATION pi = {0};

    if (CreateProcessW(NULL,
                       (LPWSTR)cmdline.c_str(),
                       NULL, NULL, FALSE,
                       0, NULL, NULL,
                      &si, &pi)) {
       CloseHandle(pi.hProcess);
       CloseHandle(pi.hThread);
    } else {
       MessageBoxW(NULL, L"Failed to launch openwith.exe", L"Error", MB_OK | MB_ICONERROR);
    }

    g_free(wide_filepath);
    g_free(exe_path);
}

void delete_file(const char* filepath, GtkWidget *view, GtkListStore *store) {
    (void)view;
    (void)store;

    if (!filepath) return;

    gunichar2 *wpath = g_utf8_to_utf16(filepath, -1, NULL, NULL, NULL);
    if (!wpath) return;

    struct PtkFileTask* task = ptk_file_task_new(PTK_TASK_DELETE);
    if (!task) {
        g_free(wpath);
        return;
    }

    ptk_file_task_add_source(task, (const wchar_t*)wpath);
    g_free(wpath);

    ptk_file_task_set_parent_window(task, GTK_WINDOW(window));
    ptk_file_task_set_complete_notify(task, on_task_complete,
                                      (gpointer) "deleted");
    ptk_file_task_run(task);
}

void refresh_view(GtkWidget *view, GtkListStore *store) {
    (void)view;
    reload_store(store);
}

void on_remove_dialog_response(GtkDialog *dialog, int response_id, gpointer user_data) {
    (void)user_data;
    if (response_id == GTK_RESPONSE_YES) {
        delete_selected_files_task();
    }
    gtk_widget_destroy(GTK_WIDGET(dialog));
}

void on_remove_item_activate(GtkMenuItem *menuitem, gpointer user_data) {
    // Called from a context menu item (path and view stored on the item) and
    // from the toolbar (path in user_data, no item at all). The toolbar call
    // passed NULL, so g_object_get_data() dereferenced nothing and the store
    // lookup ran GTK_TREE_VIEW() on NULL.
    const char *filepath = menuitem
        ? (const char *)g_object_get_data(G_OBJECT(menuitem), "filepath")
        : (const char *)user_data;
    if (!filepath) return;

    GtkWidget *view = menuitem
        ? GTK_WIDGET(g_object_get_data(G_OBJECT(menuitem), "current-view"))
        : current_view;

    GtkListStore *store = NULL;
    if (view && GTK_IS_TREE_VIEW(view)) {
        store = GTK_LIST_STORE(gtk_tree_view_get_model(GTK_TREE_VIEW(view)));
    }
    if (!store) store = current_store;
    if (!store) return;

    /* No per-dialog state is needed: delete_selected_files_task() works off
       the selection. The old RemoveData copy was only freed on a button
       response, so every dialog dismissed with the window manager leaked it. */
    /* The confirmed action removes every selected row, so the question must
       count them instead of naming only one file. */
    GList *chosen = get_all_selected_filepaths();
    int chosen_count = (int) g_list_length(chosen);
    g_list_free_full(chosen, g_free);

    GtkWidget *dialog;
    if (chosen_count > 1) {
        gchar *question = g_strdup_printf(
            "Are you sure you want to remove these %d items?", chosen_count);
        dialog = gtk_message_dialog_new(NULL,
                                        GTK_DIALOG_DESTROY_WITH_PARENT,
                                        GTK_MESSAGE_QUESTION,
                                        GTK_BUTTONS_YES_NO,
                                        "%s", question);
        g_free(question);
    } else {
        dialog = gtk_message_dialog_new(NULL,
                                        GTK_DIALOG_DESTROY_WITH_PARENT,
                                        GTK_MESSAGE_QUESTION,
                                        GTK_BUTTONS_YES_NO,
                                        "Are you sure you want to remove %s?",
                                        filepath);
    }
    gtk_window_set_title(GTK_WINDOW(dialog), "Confirm Removal");
    g_signal_connect(dialog, "response", G_CALLBACK(on_remove_dialog_response), NULL);
    gtk_widget_show(dialog);
}


void copy_file_to_clipboard(const char *filepath) { win_clipboard_copy_file(filepath); }


static void properties_item_activate(GtkMenuItem *menuitem, gpointer user_data) {
    (void)user_data;
    const gchar *filepath = (const gchar *)g_object_get_data(G_OBJECT(menuitem), "filepath");
    if (filepath) Properties_shortcut(filepath);
}

static void openwith_item_activate(GtkMenuItem *menuitem, gpointer user_data) {
    (void)user_data;
    const gchar *filepath = (const gchar *)g_object_get_data(G_OBJECT(menuitem), "filepath");
    if (filepath) open_with_exe(filepath);
}

static void copy_item_activate(GtkMenuItem *menuitem, gpointer user_data) {
    (void)user_data;
    const gchar *filepath = (const gchar *)g_object_get_data(G_OBJECT(menuitem), "filepath");
    if (filepath) copy_file_to_clipboard(filepath);
}

/* ============================================================================
 * Send to Desktop / Send to Documents
 *
 * Both entries write a real .lnk beside the user's desktop folder or in their
 * Documents folder, the way Explorer's Send To menu does.  The shortcut is
 * therefore also seen by the shell and by every other program, and the desktop
 * watcher picks it up without a refresh call from here.
 * ============================================================================ */
static gchar *
send_to_folder_path (gboolean documents)
{
    if (!documents)
        return win_desktop_dir ();

    wchar_t path[MAX_PATH] = { 0 };

    if (FAILED (SHGetFolderPathW (NULL, CSIDL_PERSONAL, NULL, 0, path)))
        return NULL;

    return g_utf16_to_utf8 ((const gunichar2 *) path, -1, NULL, NULL, NULL);
}

/* Write one shortcut.  "Shortcut to <name>.lnk" is the Windows 95 caption; a
 * name that is already taken gets " (2)", " (3)" and so on. */
static gboolean
write_shortcut (const gchar *target, const gchar *folder)
{
    ensure_shell_com ();

    gchar *base = g_path_get_basename (target);
    gchar *prefix = g_strdup_printf ("Shortcut to %s", base);
    gchar *link_path = NULL;

    for (guint n = 1; n <= 999; n++)
    {
        gchar *file_name = (n == 1)
            ? g_strdup_printf ("%s.lnk", prefix)
            : g_strdup_printf ("%s (%u).lnk", prefix, n);
        gchar *candidate = g_build_filename (folder, file_name, NULL);
        g_free (file_name);

        if (!g_file_test (candidate, G_FILE_TEST_EXISTS))
        {
            link_path = candidate;
            break;
        }

        g_free (candidate);
    }

    g_free (base);
    g_free (prefix);

    if (!link_path)
        return FALSE;

    wchar_t *wide_target = win_utf8_to_wide (target);
    wchar_t *wide_link = win_utf8_to_wide (link_path);
    gboolean created = FALSE;

    if (wide_target && wide_link)
    {
        IShellLinkW *link = NULL;

        if (SUCCEEDED (CoCreateInstance (CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                         IID_IShellLinkW, (void **) &link)) && link)
        {
            IPersistFile *file = NULL;

            link->SetPath (wide_target);

            /* A shortcut starts in the target's folder: the folder itself for
             * a directory, the parent folder for a file. */
            wchar_t working[MAX_PATH] = { 0 };
            wcsncpy (working, wide_target, MAX_PATH - 1);
            if (!g_file_test (target, G_FILE_TEST_IS_DIR))
            {
                wchar_t *slash = wcsrchr (working, L'\\');
                if (slash)
                    *slash = L'\0';
            }
            link->SetWorkingDirectory (working);

            if (SUCCEEDED (link->QueryInterface (IID_IPersistFile, (void **) &file)) && file)
            {
                created = SUCCEEDED (file->Save (wide_link, TRUE));
                file->Release ();
            }

            link->Release ();
        }
    }

    g_free (wide_target);
    g_free (wide_link);
    g_free (link_path);

    return created;
}

static void
send_to_folder (gboolean documents)
{
    gchar *folder = send_to_folder_path (documents);
    GList *paths = get_all_selected_filepaths ();
    guint failed = 0;

    if (folder && paths)
    {
        for (GList *item = paths; item; item = item->next)
        {
            if (!write_shortcut ((const gchar *) item->data, folder))
                failed++;
        }
    }
    else if (!folder)
    {
        failed = paths ? g_list_length (paths) : 1;
    }

    g_list_free_full (paths, g_free);
    g_free (folder);

    if (failed > 0)
    {
        GtkWidget *error = gtk_message_dialog_new (GTK_WINDOW (window),
                                                  GTK_DIALOG_DESTROY_WITH_PARENT,
                                                  GTK_MESSAGE_ERROR, GTK_BUTTONS_OK,
                                                  failed == 1
                                                      ? "The shortcut could not be created."
                                                      : "%u shortcuts could not be created.",
                                                  failed);
        gtk_window_set_title (GTK_WINDOW (error), "Send To");
        g_signal_connect_swapped (error, "response",
                                  G_CALLBACK (gtk_widget_destroy), error);
        gtk_widget_show (error);
    }
}

static void send_to_desktop_activate (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;
    send_to_folder (FALSE);
}

static void send_to_documents_activate (GtkMenuItem *item, gpointer user_data)
{
    (void) item;
    (void) user_data;
    send_to_folder (TRUE);
}

void create_context_menu(GtkWidget *view, GtkTreePath *path, const gchar *filepath) {
    if (!filepath) return;

    GtkWidget *menu = gtk_menu_new();

    // The path lives on the item and is freed with it, and the menu destroys
    // itself once it closes. Previously every right click leaked the menu, its
    // six items and a strdup'ed copy of the path for each of them, for the
    // whole lifetime of the file manager.
    GtkWidget *Properties_item = gtk_menu_item_new_with_label("Properties");
    g_object_set_data_full(G_OBJECT(Properties_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(Properties_item, "activate", G_CALLBACK(properties_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), Properties_item);

    GtkWidget *openwith_item = gtk_menu_item_new_with_label("Open With");
    g_object_set_data_full(G_OBJECT(openwith_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(openwith_item, "activate", G_CALLBACK(openwith_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), openwith_item);

    GtkWidget *rename_item = gtk_menu_item_new_with_label("Rename");
    g_signal_connect(rename_item, "activate", G_CALLBACK(rename_with_menu), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), rename_item);

    GtkWidget *copy_item = gtk_menu_item_new_with_label("Copy");
    g_object_set_data_full(G_OBJECT(copy_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(copy_item, "activate", G_CALLBACK(copy_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), copy_item);

    GtkWidget *send_desktop_item = gtk_menu_item_new_with_label("Send to Desktop");
    g_signal_connect(send_desktop_item, "activate", G_CALLBACK(send_to_desktop_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), send_desktop_item);

    GtkWidget *send_documents_item = gtk_menu_item_new_with_label("Send to Documents");
    g_signal_connect(send_documents_item, "activate", G_CALLBACK(send_to_documents_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), send_documents_item);

    GtkWidget *trash_item = gtk_menu_item_new_with_label("Move to Trash");
    g_signal_connect(trash_item, "activate", G_CALLBACK(trash_with_menu), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), trash_item);

    GtkWidget *remove_item = gtk_menu_item_new_with_label("Delete");
    g_object_set_data(G_OBJECT(remove_item), "current-view", view);
    g_object_set_data_full(G_OBJECT(remove_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(remove_item, "activate", G_CALLBACK(on_remove_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), remove_item);

    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);

    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), NULL);
}

/* The drives level gets its own, deliberately tiny menu: open a volume, or ask
 * the shell for its properties dialog. Delete, Trash, Rename and Copy are
 * absent because their operand would be "C:\\" itself. */
static void drive_open_item_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    (void)user_data;
    const gchar *filepath = (const gchar *)g_object_get_data(G_OBJECT(menuitem), "filepath");
    if (filepath)
        navigate_to(filepath);
}

static void create_drive_context_menu(const gchar *filepath) {
    if (!filepath) return;

    GtkWidget *menu = gtk_menu_new();

    GtkWidget *open_item = gtk_menu_item_new_with_label("Open");
    g_object_set_data_full(G_OBJECT(open_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(open_item, "activate", G_CALLBACK(drive_open_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), open_item);

    /* properties_item_activate() already reads the path off the item. */
    GtkWidget *properties_item = gtk_menu_item_new_with_label("Properties");
    g_object_set_data_full(G_OBJECT(properties_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(properties_item, "activate", G_CALLBACK(properties_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), properties_item);

    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);

    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), NULL);
}

/* Recycle Bin right-click menu: restore the item, or let the shell show its
 * properties. The file verbs are absent - a bin row is a parsing name, not a
 * path any file task could act on. */
static void restore_item_activate(GtkMenuItem *menuitem, gpointer user_data)
{
    (void)menuitem;
    (void)user_data;
    restore_selected_bin_items ();
}

static void create_bin_context_menu(const gchar *filepath) {
    if (!filepath) return;

    GtkWidget *menu = gtk_menu_new();

    GtkWidget *restore_item = gtk_menu_item_new_with_label("Restore");
    g_signal_connect(restore_item, "activate", G_CALLBACK(restore_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), restore_item);

    /* Clearing the whole bin belongs next to restoring a single item. */
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), gtk_separator_menu_item_new());

    GtkWidget *empty_item = gtk_menu_item_new_with_label("Empty Recycle Bin");
    g_signal_connect(empty_item, "activate", G_CALLBACK(empty_bin_with_menu), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), empty_item);

    GtkWidget *properties_item = gtk_menu_item_new_with_label("Properties");
    g_object_set_data_full(G_OBJECT(properties_item), "filepath", g_strdup(filepath), g_free);
    g_signal_connect(properties_item, "activate", G_CALLBACK(properties_item_activate), NULL);
    gtk_menu_shell_append(GTK_MENU_SHELL(menu), properties_item);

    g_signal_connect(menu, "selection-done", G_CALLBACK(gtk_widget_destroy), NULL);

    gtk_widget_show_all(menu);
    gtk_menu_popup_at_pointer(GTK_MENU(menu), NULL);
}

gboolean on_button_press_event(GtkWidget *widget, GdkEventButton *event, gpointer data) {
    /* Remember a left press on an item so dnd_view_motion() can start a file
       drag from it; presses on the background stay with the view, which uses
       them for rubber-band selection. */
    if (event->button == 1)
    {
        GtkTreePath *hit = NULL;

        if (GTK_IS_ICON_VIEW (widget))
            hit = gtk_icon_view_get_path_at_pos (GTK_ICON_VIEW (widget), event->x, event->y);
        else if (GTK_IS_TREE_VIEW (widget))
            gtk_tree_view_get_path_at_pos (GTK_TREE_VIEW (widget), event->x, event->y,
                                           &hit, NULL, NULL, NULL);

        dnd_press_on_item = (hit != NULL);
        dnd_press_pending = TRUE;
        dnd_press_x = event->x;
        dnd_press_y = event->y;

        if (hit)
            gtk_tree_path_free (hit);

        return FALSE;
    }

    if (event->button != 3) return FALSE; // Not right-click

    GtkTreePath *path = NULL;
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    gchar *filepath = NULL;

    if (GTK_IS_ICON_VIEW(widget)) {
        GtkIconView *iv = GTK_ICON_VIEW(widget);
        path = gtk_icon_view_get_path_at_pos(iv, event->x, event->y);
        if (!path) return FALSE;
        if (!gtk_icon_view_path_is_selected(iv, path)) {
            gtk_icon_view_unselect_all(iv);
            gtk_icon_view_select_path(iv, path);
        }
        model = gtk_icon_view_get_model(iv);
    } else if (GTK_IS_TREE_VIEW(widget)) {
        GtkTreeView *tv = GTK_TREE_VIEW(widget);
        if (!gtk_tree_view_get_path_at_pos(tv, event->x, event->y, &path, NULL, NULL, NULL)) return FALSE;
        GtkTreeSelection *sel = gtk_tree_view_get_selection(tv);
        if (!gtk_tree_selection_path_is_selected(sel, path)) {
            gtk_tree_selection_unselect_all(sel);
            gtk_tree_selection_select_path(sel, path);
        }
        model = gtk_tree_view_get_model(tv);
    } else {
        return FALSE;
    }

    if (gtk_tree_model_get_iter(model, &iter, path)) {
        gtk_tree_model_get(model, &iter, COL_PATH, &filepath, -1);
        if (filepath) {
            /* A volume row only offers the two verbs that make sense for a
               root, instead of the file verbs that would target "C:\\". */
            if (drives_view)
                create_drive_context_menu(filepath);
            else if (bin_view)
                create_bin_context_menu(filepath);
            else
                create_context_menu(widget, path, filepath);
            g_free(filepath);
        }
    }

    if (path) gtk_tree_path_free(path);
    return TRUE;
}

/* Menu callback functions - updated to use current_view */
static void properties_with_menu(GtkMenuItem *menuitem, gpointer user_data) {
    (void)menuitem; (void)user_data;
    GList *paths = get_all_selected_filepaths();
    if (paths) {
        Properties_shortcut((const char*)paths->data);
        g_list_free_full(paths, g_free);
    }
}

static void copy_with_menu(GtkMenuItem *menuitem, gpointer user_data) {
    get_selected_filepaths(false); // copy
}

static void openwith_with_menu(GtkMenuItem *menuitem, gpointer user_data) {
    (void)menuitem; (void)user_data;
    GList *paths = get_all_selected_filepaths();
    if (paths) {
        open_with_exe((const char*)paths->data);
        g_list_free_full(paths, g_free);
    }
}

static void on_delete_confirmed(GtkDialog *dialog,
                                gint response,
                                gpointer user_data)
{
    if (response == GTK_RESPONSE_YES)
        delete_selected_files_task();

    gtk_widget_destroy(GTK_WIDGET(dialog));
}

static void remove_with_menu(GtkMenuItem *menuitem, gpointer user_data) {
    (void)menuitem; (void)user_data;
    GList *paths = get_all_selected_filepaths();
    if (!paths) return;

    gchar *msg;
    if (g_list_length(paths) == 1) {
        msg = g_strdup_printf("Are you sure you want to delete '%s'?", (const char*)paths->data);
    } else {
        msg = g_strdup_printf("Are you sure you want to delete %u selected items?", g_list_length(paths));
    }
    g_list_free_full(paths, g_free);

    GtkWidget *dialog = gtk_message_dialog_new(GTK_WINDOW(window),
                                             GTK_DIALOG_DESTROY_WITH_PARENT,
                                             GTK_MESSAGE_QUESTION,
                                             GTK_BUTTONS_YES_NO,
                                             "%s", msg);
    gtk_window_set_title(GTK_WINDOW(dialog), "Confirm Delete");
    g_signal_connect(dialog, "response", G_CALLBACK(on_delete_confirmed), NULL);
    gtk_widget_show(dialog);
    g_free(msg);
}

static void paste_with_menu(GtkMenuItem *menuitem, gpointer user_data) {
    (void)menuitem; (void)user_data;
    onMenuItemPasteClick();
}

static void
popdown_context_menu(void)
{
    /* The list belongs to the widget; freeing it corrupts the widget's own
       menu list. */
    GList *menus = gtk_menu_get_for_attach_widget(current_view);
    for (GList *l = menus; l; l = l->next)
        gtk_menu_popdown(GTK_MENU(l->data));

    /* drain pending events so the menu is really unreffed */
    while (g_main_context_pending(NULL))
        g_main_context_iteration(NULL, FALSE);
}

static gboolean
restart_with_new_view(gpointer data)
{
pending_view_mode = !use_list_view;

   /* The window is rebuilt below, so carry its current geometry over to the
      new one instead of falling back to the size remembered from last run. */
   if (window && GTK_IS_WINDOW (window))
     gtk_window_get_size (GTK_WINDOW (window), &session_width, &session_height);

   /* The status labels and the menu item go away with the window, and
      destroying the views can still emit a selection change, so the pointers
      are cleared before the teardown starts. */
   status_count = NULL;
   status_space = NULL;
   hidden_mi = NULL;

   /* destroy entire old UI */
   if (window) {
     gtk_widget_destroy(window);
     window = NULL;
   }

   /* switch mode */
  use_list_view = pending_view_mode;

  /* recreate application window */
 GtkWidget *new_window = do_iconview(NULL);

   gtk_widget_show_all(new_window);

   return FALSE;
   
    
}

static void
on_toggle_view(GtkMenuItem *menuitem, gpointer user_data)
{
    popdown_context_menu();
 g_idle_add(restart_with_new_view, NULL);
}

/* View > Show Hidden Files, and Ctrl+H. The menu item is the only place that
 * keeps the state, so the shortcut updates it without firing it again. */
static void
on_toggle_hidden (GtkCheckMenuItem *item, gpointer user_data)
{
    (void) user_data;

    show_hidden = gtk_check_menu_item_get_active (item);
    reload_store (current_store);
}

static void
toggle_hidden (void)
{
    show_hidden = !show_hidden;

    if (hidden_mi)
    {
        g_signal_handlers_block_by_func (hidden_mi,
                                         (gpointer) on_toggle_hidden, NULL);
        gtk_check_menu_item_set_active (GTK_CHECK_MENU_ITEM (hidden_mi),
                                        show_hidden);
        g_signal_handlers_unblock_by_func (hidden_mi,
                                           (gpointer) on_toggle_hidden, NULL);
    }

    reload_store (current_store);
}

static GtkWidget* create_menubar(void)
{
  static GtkWidget *file_menu;
  GtkWidget *menubar;
  GtkWidget *help_menu;
  GtkWidget *edit_menu;
  GtkWidget *view_menu;
  GtkWidget *file_mi;
  GtkWidget *quit_mi;
  GtkWidget *help_mi;
  GtkWidget *edit_mi;
  GtkWidget *about_mi;
  GtkWidget *new_mi;
  GtkWidget *new_menu;
  GtkWidget *new_file_mi;
  GtkWidget *new_folder_mi;
  GtkWidget *delete_mi;
  GtkWidget *trash_mi;
  GtkWidget *empty_bin_mi;
  GtkWidget *rename_mi;
  GtkWidget *openwith_mi;
  GtkWidget *properties_mi;
  GtkWidget *copy_mi;
  GtkWidget *paste_mi;
  GtkWidget *toggle_view_mi;
  GtkWidget *drives_mi;
  GtkWidget *bin_mi;
  GtkWidget *view_mi;
  
  menubar = gtk_menu_bar_new();
  
  file_menu = gtk_menu_new();
  edit_menu = gtk_menu_new();
  help_menu = gtk_menu_new();
  new_menu = gtk_menu_new();
  view_menu = gtk_menu_new();
  
  file_mi = gtk_menu_item_new_with_mnemonic("_File");
  edit_mi = gtk_menu_item_new_with_mnemonic("_Edit");
  help_mi = gtk_menu_item_new_with_mnemonic("_Help");
  view_mi = gtk_menu_item_new_with_mnemonic("_View");  // ADD THIS LINE - was missing!
  
  new_mi = gtk_menu_item_new_with_mnemonic("_New");
  quit_mi = gtk_menu_item_new_with_mnemonic("_Quit");
  about_mi = gtk_menu_item_new_with_mnemonic("_About");
  delete_mi = gtk_menu_item_new_with_label("Delete");
  trash_mi = gtk_menu_item_new_with_label("Move to Trash");
  empty_bin_mi = gtk_menu_item_new_with_label("Empty Recycle Bin");
  rename_mi = gtk_menu_item_new_with_label("Rename");
  properties_mi = gtk_menu_item_new_with_label("Properties");
  openwith_mi = gtk_menu_item_new_with_label("Open With");

  copy_mi = gtk_menu_item_new_with_label("Copy");
  paste_mi = gtk_menu_item_new_with_label("Paste");
  
  new_file_mi = gtk_menu_item_new_with_mnemonic("_File");
  new_folder_mi = gtk_menu_item_new_with_mnemonic("_Folder");
  
  toggle_view_mi = gtk_menu_item_new_with_label("Toggle List/Icon View");
  drives_mi = gtk_menu_item_new_with_label("My Computer (Drives)");
  bin_mi = gtk_menu_item_new_with_label("Recycle Bin");

  hidden_mi = gtk_check_menu_item_new_with_mnemonic("Show _Hidden Files");
  gtk_check_menu_item_set_active(GTK_CHECK_MENU_ITEM(hidden_mi), show_hidden);
  gtk_widget_set_tooltip_text(hidden_mi, "Ctrl+H");

  gtk_menu_item_set_submenu(GTK_MENU_ITEM(file_mi), file_menu);
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(edit_mi), edit_menu);
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(help_mi), help_menu);
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(new_mi), new_menu);
  gtk_menu_item_set_submenu(GTK_MENU_ITEM(view_mi), view_menu);  // Now this works!
  
  gtk_menu_shell_append(GTK_MENU_SHELL(menubar), file_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(menubar), edit_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(menubar), view_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(menubar), help_mi);
  
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), new_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), gtk_separator_menu_item_new());
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), delete_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), trash_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), gtk_separator_menu_item_new());
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), empty_bin_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), rename_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), properties_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), openwith_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(file_menu), quit_mi);
  
  gtk_menu_shell_append(GTK_MENU_SHELL(new_menu), new_file_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(new_menu), new_folder_mi);

  gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), copy_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(edit_menu), paste_mi);

  gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), toggle_view_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), hidden_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), gtk_separator_menu_item_new());
  gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), drives_mi);
  gtk_menu_shell_append(GTK_MENU_SHELL(view_menu), bin_mi);
  
  gtk_menu_shell_append(GTK_MENU_SHELL(help_menu), about_mi);
  
  g_signal_connect(G_OBJECT(quit_mi), "activate", G_CALLBACK(gtk_main_quit), NULL);
  g_signal_connect(G_OBJECT(about_mi), "activate", G_CALLBACK(show_about_dialog), NULL);
  g_signal_connect(G_OBJECT(new_file_mi), "activate", G_CALLBACK(new_file_clicked), NULL);
  g_signal_connect(G_OBJECT(new_folder_mi), "activate", G_CALLBACK(new_folder_clicked), NULL);
  g_signal_connect(G_OBJECT(delete_mi), "activate", G_CALLBACK(remove_with_menu), NULL);
  g_signal_connect(G_OBJECT(trash_mi), "activate", G_CALLBACK(trash_with_menu), NULL);
  g_signal_connect(G_OBJECT(empty_bin_mi), "activate", G_CALLBACK(empty_bin_with_menu), NULL);
  g_signal_connect(G_OBJECT(rename_mi), "activate", G_CALLBACK(rename_with_menu), NULL);
  g_signal_connect(G_OBJECT(properties_mi), "activate", G_CALLBACK(properties_with_menu), NULL);
  g_signal_connect(G_OBJECT(openwith_mi), "activate", G_CALLBACK(openwith_with_menu), NULL);
  g_signal_connect(G_OBJECT(copy_mi), "activate", G_CALLBACK(copy_with_menu), NULL);
  g_signal_connect(G_OBJECT(paste_mi), "activate", G_CALLBACK(paste_with_menu), NULL);
  g_signal_connect(G_OBJECT(toggle_view_mi), "activate", G_CALLBACK(on_toggle_view), NULL);
  g_signal_connect(G_OBJECT(hidden_mi), "toggled", G_CALLBACK(on_toggle_hidden), NULL);
  g_signal_connect(G_OBJECT(drives_mi), "activate", G_CALLBACK(on_show_drives), NULL);
  g_signal_connect(G_OBJECT(bin_mi), "activate", G_CALLBACK(on_show_bin), NULL);
 
  return menubar;
}

/* Function to populate the drive combobox with Windows drive letters */
static GtkWidget*
create_drive_combo(GtkListStore *store)
{
    GtkWidget *combo;
    combo = gtk_combo_box_text_new();

    DWORD bufSize = GetLogicalDriveStringsW(0, NULL);
    if (bufSize > 0) {
        WCHAR *buffer = (WCHAR*)g_malloc0((bufSize + 1) * sizeof(WCHAR));
        if (GetLogicalDriveStringsW(bufSize, buffer)) {
            WCHAR *p = buffer;
            while (*p) {
                if (GetDriveTypeW(p) != DRIVE_NO_ROOT_DIR) {
                    gchar *utf8 = g_utf16_to_utf8((gunichar2*)p, -1, NULL, NULL, NULL);
                     if (utf8) {
                        gtk_combo_box_text_append_text(GTK_COMBO_BOX_TEXT(combo), utf8);
                         g_free(utf8);
                     }
                 }
                 p += wcslen(p) + 1; /* move to next drive string */
             }
         }
         g_free(buffer);
     }
 
   g_signal_connect(combo, "changed", G_CALLBACK(drive_changed), store);
    return combo;
}

// Enhanced toolbar creation function with toolbar.c functionality
static GtkWidget*
create_enhanced_toolbar(GtkListStore *store)
{
    GtkWidget *toolbar;
    const int num_buttons = sizeof(toolbar_buttons) / sizeof(toolbar_buttons[0]);
    
    toolbar = gtk_toolbar_new();
    gtk_toolbar_set_style(GTK_TOOLBAR(toolbar), GTK_TOOLBAR_BOTH);
    gtk_style_context_add_class(gtk_widget_get_style_context(toolbar), "primary-toolbar");
    
    /* Add the drive combobox to the toolbar */
    GtkWidget *drive_combo = create_drive_combo(store);
    GtkToolItem *drive_tool_item = gtk_tool_item_new();
    gtk_container_add(GTK_CONTAINER(drive_tool_item), drive_combo);
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), drive_tool_item, 0);

    /* "Drives" opens the level that lists every volume - the counterpart of
       Explorer's My Computer button. */
    {
        GtkWidget *image = gtk_image_new_from_icon_name("computer", GTK_ICON_SIZE_SMALL_TOOLBAR);
        GtkToolItem *drives_button = gtk_tool_button_new(image, "_Drives");
        gtk_tool_button_set_use_underline(GTK_TOOL_BUTTON(drives_button), TRUE);
        gtk_tool_item_set_is_important(drives_button, TRUE);
        g_signal_connect(drives_button, "clicked", G_CALLBACK(drives_clicked), store);
        gtk_toolbar_insert(GTK_TOOLBAR(toolbar), drives_button, 1);
    }

    /* Recycle Bin: the shell's own bin, listed and restorable. */
    {
        GtkWidget *image = gtk_image_new_from_icon_name("user-trash", GTK_ICON_SIZE_SMALL_TOOLBAR);
        GtkToolItem *bin_button = gtk_tool_button_new(image, "_Recycle Bin");
        gtk_tool_button_set_use_underline(GTK_TOOL_BUTTON(bin_button), TRUE);
        gtk_tool_item_set_is_important(bin_button, TRUE);
        g_signal_connect(bin_button, "clicked", G_CALLBACK(bin_clicked), store);
        gtk_toolbar_insert(GTK_TOOLBAR(toolbar), bin_button, 2);
    }

    /* Back / forward, placed in front of the level buttons. They start
       insensitive and light up as the history grows. */
    {
        back_button = gtk_tool_button_new (
            gtk_image_new_from_icon_name ("go-previous", GTK_ICON_SIZE_SMALL_TOOLBAR),
            "_Back");
        gtk_tool_button_set_use_underline (GTK_TOOL_BUTTON (back_button), TRUE);
        gtk_tool_item_set_tooltip_text (back_button, "Back (Alt+Left)");
        g_signal_connect (back_button, "clicked", G_CALLBACK (back_clicked), NULL);
        gtk_toolbar_insert (GTK_TOOLBAR (toolbar), back_button, 1);

        forward_button = gtk_tool_button_new (
            gtk_image_new_from_icon_name ("go-next", GTK_ICON_SIZE_SMALL_TOOLBAR),
            "_Forward");
        gtk_tool_button_set_use_underline (GTK_TOOL_BUTTON (forward_button), TRUE);
        gtk_tool_item_set_tooltip_text (forward_button, "Forward (Alt+Right)");
        g_signal_connect (forward_button, "clicked", G_CALLBACK (forward_clicked), NULL);
        gtk_toolbar_insert (GTK_TOOLBAR (toolbar), forward_button, 2);
    }
    
    // Add a separator after drive combo
    GtkToolItem *separator1 = gtk_separator_tool_item_new();
    gtk_toolbar_insert(GTK_TOOLBAR(toolbar), separator1, -1);
    
    // Create toolbar buttons based on toolbar_buttons array
    for (int i = 0; i < num_buttons; i++) {
       GdkPixbuf *pix = pngdll_load_pixbuf(toolbar_buttons[i].res_name, 24, 24);
        GtkWidget *image = NULL;
        if (pix) {
            image = gtk_image_new_from_pixbuf(pix);
            g_object_unref(pix);
        } else {
            image = gtk_image_new_from_icon_name("image-missing", GTK_ICON_SIZE_SMALL_TOOLBAR);
        }

        GtkToolItem *button = gtk_tool_button_new(image, toolbar_buttons[i].text);
        gtk_tool_button_set_use_underline(GTK_TOOL_BUTTON(button), TRUE);
        gtk_tool_item_set_is_important(button, TRUE);

        g_signal_connect(button, "clicked", G_CALLBACK(toolbar_buttons[i].proc), store);

        if (i == 0) { // Up button
            up_button = button;
            gtk_widget_set_sensitive(GTK_WIDGET(up_button), FALSE);
        }

        gtk_toolbar_insert(GTK_TOOLBAR(toolbar), button, -1);
    
        // Add separator after button if needed
        if (toolbar_buttons[i].separate) {
            GtkToolItem *separator = gtk_separator_tool_item_new();
            gtk_toolbar_insert(GTK_TOOLBAR(toolbar), separator, -1);
        }
    }
    
    // Add Home button
    {
       GdkPixbuf *pix = pngdll_load_pixbuf(RES_HOME, 24, 24);
        GtkWidget *image = pix ? gtk_image_new_from_pixbuf(pix)
                               : gtk_image_new_from_icon_name("go-home", GTK_ICON_SIZE_SMALL_TOOLBAR);
        if (pix) g_object_unref(pix);

        GtkToolItem *home_button = gtk_tool_button_new(image, "_Home");
        gtk_tool_button_set_use_underline(GTK_TOOL_BUTTON(home_button), TRUE);
        gtk_tool_item_set_is_important(home_button, TRUE);
        gtk_toolbar_insert(GTK_TOOLBAR(toolbar), home_button, -1);

        g_signal_connect(home_button, "clicked", G_CALLBACK(home_clicked), store);
    }
     
    return toolbar;
}

/* ============================================================================
 * Drag and drop
 *
 * Files travel as text/uri-list, the format lxtaz-files and every GTK file
 * manager use; GDK maps it to CF_HDROP on the Windows side, so a drag works
 * to and from Explorer as well. Dropping on a folder row uses that folder,
 * dropping anywhere else uses the folder being shown.
 * ============================================================================ */

static const GtkTargetEntry file_dnd_targets[] = {
    { (gchar *) "text/uri-list", 0, 0 }
};

static gchar *drop_destination = NULL;

/* TRUE when path is dir itself or lives below it. Drive roots end in a
 * backslash, so the separator is part of dir there. */
static gboolean
path_is_inside (const char *path, const char *dir)
{
    if (!path || !dir)
        return FALSE;

    gsize len = strlen (dir);
    while (len > 2 && (dir[len - 1] == '\\' || dir[len - 1] == '/'))
        len--;

    if (len == 0 || g_ascii_strncasecmp (path, dir, len) != 0)
        return FALSE;

    return path[len] == '\0' || path[len] == '\\' || path[len] == '/';
}

static gboolean
dnd_same_volume (const char *a, const char *b)
{
    gunichar2 *wa = g_utf8_to_utf16 (a, -1, NULL, NULL, NULL);
    gunichar2 *wb = g_utf8_to_utf16 (b, -1, NULL, NULL, NULL);
    WCHAR va[MAX_PATH], vb[MAX_PATH];
    gboolean same = FALSE;

    if (wa && wb &&
        GetVolumePathNameW ((LPCWSTR) wa, va, MAX_PATH) &&
        GetVolumePathNameW ((LPCWSTR) wb, vb, MAX_PATH))
        same = _wcsicmp (va, vb) == 0;

    g_free (wa);
    g_free (wb);

    return same;
}

/* Folder under the cursor, or the folder being shown. */
static gchar *
dnd_drop_path (GtkWidget *view, gint x, gint y)
{
    GtkTreePath *path = NULL;
    GtkTreeModel *model = NULL;
    GtkTreeIter iter;
    gchar *result = NULL;

    if (GTK_IS_ICON_VIEW (view))
    {
        path = gtk_icon_view_get_path_at_pos (GTK_ICON_VIEW (view), x, y);
        model = gtk_icon_view_get_model (GTK_ICON_VIEW (view));
    }
    else if (GTK_IS_TREE_VIEW (view))
    {
        if (!gtk_tree_view_get_path_at_pos (GTK_TREE_VIEW (view), x, y,
                                           &path, NULL, NULL, NULL))
            path = NULL;
        model = gtk_tree_view_get_model (GTK_TREE_VIEW (view));
    }

    if (path && model && gtk_tree_model_get_iter (model, &iter, path))
    {
        gboolean is_dir = FALSE;
        gchar *item_path = NULL;

        gtk_tree_model_get (model, &iter,
                            COL_PATH, &item_path,
                            COL_IS_DIRECTORY, &is_dir, -1);

        if (is_dir && item_path)
            result = g_strdup (item_path);

        g_free (item_path);
    }

    if (path)
        gtk_tree_path_free (path);

    return result ? result : g_strdup (parent);
}

static gboolean
dnd_motion (GtkWidget *view, GdkDragContext *context,
            gint x, gint y, guint time, gpointer user_data)
{
    (void) user_data;

    GdkDragAction action = gdk_drag_context_get_suggested_action (context);

    /* Volumes and bin rows are not real folders to drop into. */
    if (drives_view || bin_view)
    {
        gdk_drag_status (context, (GdkDragAction) 0, time);
        return FALSE;
    }

    g_free (drop_destination);
    drop_destination = dnd_drop_path (view, x, y);

    if (action == GDK_ACTION_LINK || action == 0)
        action = GDK_ACTION_COPY;

    /* Moving across volumes is a copy followed by a delete; show copy. */
    if (action == GDK_ACTION_MOVE &&
        drop_destination && !dnd_same_volume (parent, drop_destination))
        action = GDK_ACTION_COPY;

    gdk_drag_status (context, action, time);
    return TRUE;
}

static void
dnd_leave (GtkWidget *view, GdkDragContext *context, guint time, gpointer user_data)
{
    (void) view;
    (void) context;
    (void) time;
    (void) user_data;

    g_free (drop_destination);
    drop_destination = NULL;
}

/* Source side: offer the selection (or the dragged row) as file URIs. */
static void
dnd_data_get (GtkWidget *view, GdkDragContext *context, GtkSelectionData *data,
              guint info, guint time, gpointer user_data)
{
    (void) view;
    (void) context;
    (void) info;
    (void) time;
    (void) user_data;

    GList *selected = get_all_selected_filepaths ();
    if (!selected)
        return;

    gchar **uris = g_new0 (gchar *, g_list_length (selected) + 1);
    guint n = 0;

    for (GList *l = selected; l; l = l->next)
    {
        gchar *uri = g_filename_to_uri ((const char *) l->data, NULL, NULL);
        if (uri)
            uris[n++] = uri;
    }

    gtk_selection_data_set_uris (data, uris);

    g_strfreev (uris);
    g_list_free_full (selected, g_free);
}

static gboolean
dnd_drop (GtkWidget *view, GdkDragContext *context,
          gint x, gint y, guint time, gpointer user_data)
{
    (void) user_data;

    g_free (drop_destination);
    drop_destination = dnd_drop_path (view, x, y);

    gtk_drag_get_data (view, context,
                       gdk_atom_intern_static_string ("text/uri-list"), time);
    return TRUE;
}

static void
dnd_data_received (GtkWidget *view, GdkDragContext *context,
                   gint x, gint y, GtkSelectionData *data,
                   guint info, guint time, gpointer user_data)
{
    (void) view;
    (void) x;
    (void) y;
    (void) info;
    (void) user_data;

    const gchar *dest = drop_destination ? drop_destination : parent;
    gchar **uris = gtk_selection_data_get_uris (data);
    gboolean success = FALSE;

    if (!uris || !dest || drives_view || bin_view)
    {
        g_strfreev (uris);
        gtk_drag_finish (context, FALSE, FALSE, time);
        return;
    }

    const GdkDragAction action = gdk_drag_context_get_selected_action (context);
    const enum PtkFileTaskType type =
        (action == GDK_ACTION_MOVE) ? PTK_TASK_MOVE : PTK_TASK_COPY;

    struct PtkFileTask *task = ptk_file_task_new (type);
    if (!task)
    {
        g_strfreev (uris);
        gtk_drag_finish (context, FALSE, FALSE, time);
        return;
    }

    guint added = 0;

    for (int i = 0; uris[i]; i++)
    {
        gchar *path = g_filename_from_uri (uris[i], NULL, NULL);
        if (!path)
            continue;

        /* URIs always carry forward slashes; Win32 paths and the model use
           backslashes, and the comparisons below are textual. */
        for (gchar *p = path; *p; p++)
            if (*p == '/')
                *p = '\\';

        /* Never copy a folder into itself or below itself. */
        if (g_ascii_strcasecmp (path, dest) == 0 || path_is_inside (dest, path))
        {
            g_free (path);
            continue;
        }

        /* Dropping an item back into its own folder is a no-op. */
        gchar *dir = g_path_get_dirname (path);
        if (g_ascii_strcasecmp (dir, dest) == 0)
        {
            g_free (dir);
            g_free (path);
            continue;
        }
        g_free (dir);

        gunichar2 *wide = g_utf8_to_utf16 (path, -1, NULL, NULL, NULL);
        if (wide)
        {
            ptk_file_task_add_source (task, (const wchar_t *) wide);
            g_free (wide);
            added++;
        }

        g_free (path);
    }

    g_strfreev (uris);

    if (added > 0)
    {
        gunichar2 *wide_dest = g_utf8_to_utf16 (dest, -1, NULL, NULL, NULL);

        if (wide_dest)
        {
            ptk_file_task_set_destination (task, (const wchar_t *) wide_dest);
            g_free (wide_dest);
        }

        ptk_file_task_set_parent_window (task, GTK_WINDOW (window));
        ptk_file_task_set_complete_notify (task, on_task_complete,
                                           (gpointer) (type == PTK_TASK_MOVE
                                                       ? "moved" : "copied"));
        ptk_file_task_run (task);
        success = TRUE;
    }
    else
    {
        /* Nothing usable: release the empty task and its progress dialog. */
        ptk_file_task_destroy (task);
    }

    gtk_drag_finish (context, success, FALSE, time);

    g_free (drop_destination);
    drop_destination = NULL;
}

/* Start the drag ourselves once the pointer has moved far enough. */
static gboolean
dnd_view_motion (GtkWidget *view, GdkEventMotion *event, gpointer user_data)
{
    (void) user_data;

    if (!dnd_press_pending)
        return FALSE;

    if (!(event->state & GDK_BUTTON1_MASK))
    {
        dnd_press_pending = FALSE;
        return FALSE;
    }

    if (!dnd_press_on_item)
        return FALSE;   /* rubber band, not a file drag */

    if (ABS ((gint) (event->x - dnd_press_x)) < 6 &&
        ABS ((gint) (event->y - dnd_press_y)) < 6)
        return FALSE;

    dnd_press_pending = FALSE;

    GtkTargetList *targets = gtk_target_list_new (file_dnd_targets,
                                                  G_N_ELEMENTS (file_dnd_targets));

    gtk_drag_begin_with_coordinates (view, targets,
                                     (GdkDragAction)(GDK_ACTION_COPY | GDK_ACTION_MOVE),
                                     1, (GdkEvent *) event, event->x, event->y);

    gtk_target_list_unref (targets);
    return TRUE;
}

static void
setup_file_dnd (GtkWidget *view)
{
    gtk_widget_add_events (view, GDK_BUTTON1_MOTION_MASK);
    g_signal_connect (view, "drag-data-get", G_CALLBACK (dnd_data_get), NULL);
    g_signal_connect (view, "motion-notify-event", G_CALLBACK (dnd_view_motion), NULL);

    gtk_drag_dest_set (view, (GtkDestDefaults) 0,
                       file_dnd_targets, G_N_ELEMENTS (file_dnd_targets),
                       (GdkDragAction)(GDK_ACTION_COPY | GDK_ACTION_MOVE));
    g_signal_connect (view, "drag-motion", G_CALLBACK (dnd_motion), NULL);
    g_signal_connect (view, "drag-leave", G_CALLBACK (dnd_leave), NULL);
    g_signal_connect (view, "drag-drop", G_CALLBACK (dnd_drop), NULL);
    g_signal_connect (view, "drag-data-received", G_CALLBACK (dnd_data_received), NULL);
}

/* ============================================================================
 * Session state
 *
 * What lxtaz-files keeps in files.conf: the view mode and the window size.
 * Stored under %APPDATA%\cabinet\session.conf on Windows.
 * ============================================================================ */

static gchar *
session_config_path (void)
{
    return g_build_filename (g_get_user_config_dir (), "cabinet", "session.conf", NULL);
}

static void
session_load (void)
{
    gchar *path = session_config_path ();
    GKeyFile *kf = g_key_file_new ();
    GError *error = NULL;

    if (g_key_file_load_from_file (kf, path, G_KEY_FILE_NONE, &error))
    {
        gint width = g_key_file_get_integer (kf, "session", "width", NULL);
        gint height = g_key_file_get_integer (kf, "session", "height", NULL);

        if (width >= 320 && height >= 240)
        {
            session_width = width;
            session_height = height;
        }

        if (g_key_file_has_key (kf, "session", "list-view", NULL))
            use_list_view = g_key_file_get_boolean (kf, "session", "list-view", NULL);
    }

    if (error)
        g_error_free (error);

    g_key_file_free (kf);
    g_free (path);
}

static void
session_save (void)
{
    gchar *path, *dir, *data;
    GKeyFile *kf;
    gint width = session_width, height = session_height;

    if (window && GTK_IS_WINDOW (window))
        gtk_window_get_size (GTK_WINDOW (window), &width, &height);

    path = session_config_path ();
    dir = g_path_get_dirname (path);
    g_mkdir_with_parents (dir, 0755);

    kf = g_key_file_new ();
    g_key_file_set_boolean (kf, "session", "list-view", use_list_view);
    g_key_file_set_integer (kf, "session", "width", width);
    g_key_file_set_integer (kf, "session", "height", height);

    data = g_key_file_to_data (kf, NULL, NULL);
    if (data)
    {
        g_file_set_contents (path, data, -1, NULL);
        g_free (data);
    }

    g_key_file_free (kf);
    g_free (dir);
    g_free (path);
}

/* Keyboard shortcuts, following the set lxtaz-files documents. The address
 * bar keeps its own editing keys; only the navigation chords pass through. */
static gboolean
on_window_key_press (GtkWidget *widget, GdkEventKey *event, gpointer user_data)
{
    (void) widget;
    (void) user_data;

    const guint key = event->keyval;
    const gboolean alt = (event->state & GDK_MOD1_MASK) != 0;
    const gboolean ctrl = (event->state & GDK_CONTROL_MASK) != 0;
    const gboolean shift = (event->state & GDK_SHIFT_MASK) != 0;

    GtkWidget *focus = gtk_window_get_focus (GTK_WINDOW (window));
    const gboolean editing = focus && (GTK_IS_ENTRY (focus) || GTK_IS_TEXT_VIEW (focus));

    if (alt && key == GDK_KEY_Left)  { history_go (-1);        return TRUE; }
    if (alt && key == GDK_KEY_Right) { history_go (1);         return TRUE; }
    if (alt && key == GDK_KEY_Up)    { onMenuItemUpClick ();   return TRUE; }

    /* Works from the folder view and from inside the address bar alike. */
    if (ctrl && key == GDK_KEY_f)
    {
        if (search_entry)
            gtk_widget_grab_focus (search_entry);
        return TRUE;
    }

    /* View > Show Hidden Files, the Finder shortcut moved to Windows' H. */
    if (ctrl && key == GDK_KEY_h)
    {
        toggle_hidden ();
        return TRUE;
    }

    if (editing)
        return FALSE;

    if (ctrl && key == GDK_KEY_c) { get_selected_filepaths (false); return TRUE; }
    if (ctrl && key == GDK_KEY_x) { get_selected_filepaths (true);  return TRUE; }
    if (ctrl && key == GDK_KEY_v) { onMenuItemPasteClick ();        return TRUE; }

    if (ctrl && shift && key == GDK_KEY_N)
    {
        new_folder_clicked (NULL, NULL);
        return TRUE;
    }

    if (ctrl && key == GDK_KEY_a)
    {
        if (GTK_IS_ICON_VIEW (current_view))
            gtk_icon_view_select_all (GTK_ICON_VIEW (current_view));
        else if (GTK_IS_TREE_VIEW (current_view))
            gtk_tree_selection_select_all (
                gtk_tree_view_get_selection (GTK_TREE_VIEW (current_view)));
        return TRUE;
    }

    if (!ctrl && key == GDK_KEY_F5)
    {
        reload_store (current_store);
        return TRUE;
    }

    if (!ctrl && key == GDK_KEY_F2)
    {
        rename_with_menu (NULL, NULL);
        return TRUE;
    }

    if (!ctrl && (key == GDK_KEY_Delete || key == GDK_KEY_KP_Delete))
    {
        if (shift)
            remove_with_menu (NULL, NULL);   /* permanent, confirmed */
        else
            trash_selected_files_task ();    /* Recycle Bin */
        return TRUE;
    }

    return FALSE;
}

/* The close box ends the main loop without destroying the window, so the
 * session is written here rather than only from close_window(). */
static gboolean
on_window_delete (GtkWidget *widget, GdkEvent *event, gpointer user_data)
{
    (void) widget;
    (void) event;
    (void) user_data;

    session_save ();
    gtk_main_quit ();
    return FALSE;
}

GtkWidget *
do_iconview (GtkWidget *do_widget)
{
  if (!window)
    {
      GtkWidget *vbox;
      GtkWidget *tool_bar;
      GtkWidget *menubar;
      GtkWidget *addr_toolbar;
      GtkListStore *store;

      window = gtk_window_new (GTK_WINDOW_TOPLEVEL);
      gtk_window_set_default_size (GTK_WINDOW (window), session_width, session_height);

      /* main() and the view toggle pass NULL here; do_widget may be NULL, and
         gtk_widget_get_screen() then logs a critical and returns NULL. */
      GdkScreen *screen = do_widget ? gtk_widget_get_screen (do_widget)
                                    : gdk_screen_get_default ();
      if (screen)
        gtk_window_set_screen (GTK_WINDOW (window), screen);
      gtk_window_set_title (GTK_WINDOW (window), "Cabinet File Browser");

      gtk_window_set_decorated(GTK_WINDOW(window), TRUE);

      // Set application icon from DLL (folder icon)
      GdkPixbuf *app_pix = pngdll_load_pixbuf(RES_FOLDER, 64, 64);
      if (app_pix) {
          gtk_window_set_icon(GTK_WINDOW(window), app_pix);
          g_object_unref(app_pix);
      }

      GdkWindow *gdk_window = gtk_widget_get_window(window);
      if (gdk_window) {
          HWND hwnd = (HWND)GDK_WINDOW_HWND(gdk_window);
          if (hwnd) {
              // Set Explorer-like window theme
              SetWindowTheme(hwnd, L"Explorer", NULL);

              // Enable Windows default border and buttons
              LONG style = GetWindowLong(hwnd, GWL_STYLE);
              style |= WS_OVERLAPPEDWINDOW;  // Adds title bar, border, and system buttons
              SetWindowLong(hwnd, GWL_STYLE, style);
              
              // Refresh window with new style
              SetWindowPos(hwnd, NULL, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE);
          }
      }

      // Ensure GTK respects system colors
      gtk_widget_set_name(window, "gtk-native");

      g_signal_connect (window, "destroy",
                        G_CALLBACK (close_window), NULL);
      g_signal_connect (window, "key-press-event",
                        G_CALLBACK (on_window_key_press), NULL);

      load_pixbufs ();

      vbox = gtk_box_new (GTK_ORIENTATION_VERTICAL, 0);
      gtk_container_add (GTK_CONTAINER (window), vbox);

      /* Create store */
      store = create_store ();
      current_store = store; // Set global store reference
      
      /* Create both views */
      icon_view = gtk_icon_view_new_with_model (GTK_TREE_MODEL (store));
      gtk_icon_view_set_selection_mode (GTK_ICON_VIEW (icon_view), GTK_SELECTION_MULTIPLE);
      gtk_icon_view_set_text_column (GTK_ICON_VIEW (icon_view), COL_DISPLAY_NAME);
      gtk_icon_view_set_pixbuf_column (GTK_ICON_VIEW (icon_view), COL_PIXBUF);
      g_signal_connect (icon_view, "item-activated", G_CALLBACK (item_activated), store);
      g_signal_connect (icon_view, "button-press-event", G_CALLBACK (on_button_press_event), NULL);
      g_signal_connect (icon_view, "selection-changed", G_CALLBACK (selection_changed_cb), NULL);
      setup_file_dnd (icon_view);

      list_view = gtk_tree_view_new_with_model (GTK_TREE_MODEL (store));
      GtkCellRenderer *pix_renderer = gtk_cell_renderer_pixbuf_new();
      GtkCellRenderer *text_renderer = gtk_cell_renderer_text_new();
     GtkCellRenderer *size_renderer = gtk_cell_renderer_text_new();
     
   //    GtkCellRenderer* size_renderer = gtk_cell_renderer_text_new();
GtkTreeViewColumn* size_column =
    gtk_tree_view_column_new_with_attributes("Size",
                                             size_renderer,
                                             "text",
                                             COL_SIZE_STR,
                                             NULL);

gtk_tree_view_column_set_alignment(size_column, 1.0);
gtk_tree_view_column_set_sort_column_id(size_column, COL_SIZE_BYTES);
gtk_tree_view_column_set_min_width(size_column, 70);

      GtkTreeViewColumn *icon_column = gtk_tree_view_column_new_with_attributes("Icon", pix_renderer, "pixbuf", COL_PIXBUF, NULL);
      GtkTreeViewColumn *name_column = gtk_tree_view_column_new_with_attributes("Name", text_renderer, "text", COL_DISPLAY_NAME, NULL);
      gtk_tree_view_column_set_sort_column_id(name_column, COL_DISPLAY_NAME);
      gtk_tree_view_column_set_sort_indicator(name_column, TRUE);
      gtk_tree_view_column_set_sort_order(name_column, GTK_SORT_ASCENDING);
      gtk_tree_view_column_set_resizable(name_column, TRUE);
      gtk_tree_view_column_set_min_width(name_column, 140);

      /* Kind and Date Modified, the two columns Finder's list view leads
         with after the name. Their sort ids point at the model columns the
         store has comparison functions for. */
      GtkCellRenderer *type_renderer = gtk_cell_renderer_text_new();
      GtkTreeViewColumn *type_column =
          gtk_tree_view_column_new_with_attributes("Type", type_renderer,
                                                   "text", COL_TYPE_STR, NULL);
      gtk_tree_view_column_set_sort_column_id(type_column, COL_TYPE_STR);
      gtk_tree_view_column_set_resizable(type_column, TRUE);
      gtk_tree_view_column_set_min_width(type_column, 100);

      GtkCellRenderer *modified_renderer = gtk_cell_renderer_text_new();
      GtkTreeViewColumn *modified_column =
          gtk_tree_view_column_new_with_attributes("Modified", modified_renderer,
                                                   "text", COL_MODIFIED_STR, NULL);
      gtk_tree_view_column_set_sort_column_id(modified_column, COL_MODIFIED);
      gtk_tree_view_column_set_resizable(modified_column, TRUE);
      gtk_tree_view_column_set_min_width(modified_column, 120);

      gtk_tree_view_append_column (GTK_TREE_VIEW (list_view), icon_column);
      gtk_tree_view_append_column (GTK_TREE_VIEW (list_view), name_column);
      gtk_tree_view_append_column(GTK_TREE_VIEW(list_view), size_column);
      gtk_tree_view_append_column (GTK_TREE_VIEW (list_view), type_column);
      gtk_tree_view_append_column (GTK_TREE_VIEW (list_view), modified_column);

      gtk_tree_view_set_headers_clickable (GTK_TREE_VIEW (list_view), TRUE);
      GtkTreeSelection *selection = gtk_tree_view_get_selection (GTK_TREE_VIEW (list_view));
      gtk_tree_selection_set_mode (selection, GTK_SELECTION_MULTIPLE);
      g_signal_connect (list_view, "row-activated", G_CALLBACK (item_activated_listview), store);
      g_signal_connect (list_view, "button-press-event", G_CALLBACK (on_button_press_event), NULL);
      g_signal_connect (selection, "changed", G_CALLBACK (selection_changed_cb), NULL);
      setup_file_dnd (list_view);

      /* Initial view */
 
      current_view = use_list_view ? list_view : icon_view;

      menubar = create_menubar();
      gtk_box_pack_start(GTK_BOX(vbox), menubar, FALSE, FALSE, 0);

      /* Create enhanced toolbar with toolbar.c functionality */
      tool_bar = create_enhanced_toolbar(store);
      gtk_box_pack_start (GTK_BOX (vbox), tool_bar, FALSE, FALSE, 0);

      //Create secondary toolbar with address entry 
      addr_toolbar = gtk_toolbar_new();
      gtk_toolbar_set_style(GTK_TOOLBAR(addr_toolbar), GTK_TOOLBAR_BOTH);
      gtk_style_context_add_class(gtk_widget_get_style_context(addr_toolbar), "inline-toolbar");

      address_entry = gtk_entry_new();
      gtk_entry_set_has_frame(GTK_ENTRY(address_entry), TRUE);
      gtk_entry_set_alignment(GTK_ENTRY(address_entry), 0.0);

      GtkToolItem *address_tool_item = gtk_tool_item_new();
      gtk_container_add(GTK_CONTAINER(address_tool_item), address_entry);
      g_signal_connect(address_entry, "activate", G_CALLBACK(address_entry_activated), store);
      gtk_tool_item_set_expand(address_tool_item, TRUE);
      gtk_toolbar_insert(GTK_TOOLBAR(addr_toolbar), address_tool_item, -1);

      /* Search / filter box: narrows the listing to names that contain the
         typed text. Ctrl+F focuses it and Esc clears it. */
      {
          GtkToolItem *search_tool_item = gtk_tool_item_new();
          search_entry = gtk_search_entry_new();
          gtk_entry_set_placeholder_text(GTK_ENTRY(search_entry),
                                         "Search this folder");
          gtk_widget_set_size_request(search_entry, 190, -1);
          gtk_container_add(GTK_CONTAINER(search_tool_item), search_entry);
          g_signal_connect(search_entry, "changed",
                           G_CALLBACK(on_filter_changed), NULL);
          g_signal_connect(search_entry, "stop-search",
                           G_CALLBACK(on_filter_stop), NULL);
          gtk_toolbar_insert(GTK_TOOLBAR(addr_toolbar), search_tool_item, -1);
      }

      gtk_box_pack_start(GTK_BOX(vbox), addr_toolbar, FALSE, FALSE, 0);

      sw = gtk_scrolled_window_new (NULL, NULL);
      gtk_scrolled_window_set_shadow_type (GTK_SCROLLED_WINDOW (sw),
                                           GTK_SHADOW_ETCHED_IN);
      gtk_scrolled_window_set_policy (GTK_SCROLLED_WINDOW (sw),
                                      GTK_POLICY_AUTOMATIC,
                                      GTK_POLICY_AUTOMATIC);

      gtk_box_pack_start (GTK_BOX (vbox), sw, TRUE, TRUE, 0);

      /* Finder's status bar: item and selection counts on the left, free space
         on the right. status_refresh() fills it from the model and selection. */
      {
          GtkWidget *status = gtk_box_new (GTK_ORIENTATION_HORIZONTAL, 6);
          gtk_style_context_add_class (gtk_widget_get_style_context (status),
                                       "inline-toolbar");
          gtk_container_set_border_width (GTK_CONTAINER (status), 2);

          status_count = gtk_label_new ("");
          gtk_label_set_xalign (GTK_LABEL (status_count), 0.0f);
          gtk_box_pack_start (GTK_BOX (status), status_count, TRUE, TRUE, 4);

          status_space = gtk_label_new ("");
          gtk_label_set_xalign (GTK_LABEL (status_space), 1.0f);
          gtk_box_pack_end (GTK_BOX (status), status_space, FALSE, FALSE, 4);

          gtk_box_pack_start (GTK_BOX (vbox), status, FALSE, FALSE, 0);
      }

      /* Fill store and add initial view. If the drives level was showing when
         the list/icon view was toggled, the re-created window comes back to
         the same level instead of silently showing a directory. */
      reload_store (store);
      if (drives_view || bin_view) {
          gtk_entry_set_text (GTK_ENTRY (address_entry),
                              bin_view ? "Recycle Bin" : "My Computer");
          gtk_widget_set_sensitive (GTK_WIDGET (up_button), FALSE);
      }

      /* First window: seed the trail with the starting level. A re-created
         window (view toggle) already has one and keeps it. */
      if (!nav_history)
          history_record (bin_view ? "::bin" : drives_view ? "::drives" : parent);
      history_update_buttons ();
      gtk_container_add (GTK_CONTAINER (sw), current_view);
      gtk_widget_grab_focus (current_view);
    }

  if (!gtk_widget_get_visible (window))
    gtk_widget_show_all (window);
  else
    gtk_window_present (GTK_WINDOW (window));

  return window;
}

int main(int argc, char *argv[]) {
   g_setenv("GTK_OVERLAY_SCROLLING", "0", TRUE);
    GtkWidget *window;
    
    gtk_init(&argc, &argv);
    load_custom_css();
    session_load();

    /* "--drives" and "--bin" open the two shell levels directly; the desktop
       shortcuts and anything else can start Cabinet at My Computer or at the
       Recycle Bin without going through a folder that does not exist. */
    gboolean start_drives = FALSE;
    gboolean start_bin = FALSE;

    parent = NULL;
    for (int i = 1; i < argc; i++) {
        if (g_strcmp0(argv[i], "--drives") == 0 || g_strcmp0(argv[i], "::drives") == 0)
            start_drives = TRUE;
        else if (g_strcmp0(argv[i], "--bin") == 0 || g_strcmp0(argv[i], "::bin") == 0)
            start_bin = TRUE;
        else if (!parent && g_file_test(argv[i], G_FILE_TEST_IS_DIR))
            parent = g_strdup(argv[i]);
    }

    if (!parent)
        parent = g_strdup("C:\\");  // fallback

    bin_view = start_bin;
    drives_view = start_bin ? FALSE : start_drives;
    
    window = do_iconview(NULL);
g_signal_connect(window, "delete-event", G_CALLBACK(on_window_delete), NULL);
   // g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);
    
    gtk_main();

    return 0;
}
