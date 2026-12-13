#!/usr/bin/env python3
"""Lift the copy-pasted helpers out of each program and leave a thin wrapper.

For every (file, function) pair below the top-level *definition* is located by
brace matching and replaced by a one-line forwarder into lib/.  The wrapper
keeps the program's own name and signature, so no call site changes and no
behaviour moves: only the implementation does.
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent

INCLUDES = [
    '#include "winutil.h"',
    '#include "icons.h"',
    '#include "gtkui.h"',
]

# file -> [(function name, replacement source)]
PLAN = {
    "0-6-beta/cabinet.cpp": [
        ("open_file",
         "void open_file(const char* path) { win_open_path(path); }"),
        ("get_executable_dir",
         "gchar* get_executable_dir() { return win_executable_dir(); }"),
        ("format_size",
         "static gchar* format_size(uint64_t size) { return win_format_size((guint64)size); }"),
        ("load_custom_css",
         "void load_custom_css() { gtk_load_default_css(); }"),
        ("extract_shell_icon",
         "GdkPixbuf* extract_shell_icon(const char* filepath)"
         " { return shell_icon_for_path(filepath, 48); }"),
        ("cached_shell_icon",
         "static GdkPixbuf *cached_shell_icon(const char *utf8_path, gboolean is_dir)"
         " { return shell_icon_cached(utf8_path, is_dir, 48); }"),
        ("copy_file_to_clipboard",
         "void copy_file_to_clipboard(const char *filepath)"
         " { win_clipboard_copy_file(filepath); }"),
    ],
    "0-6-beta/desktop.cpp": [
        ("get_executable_dir",
         "gchar* get_executable_dir() { return win_executable_dir(); }"),
        ("load_custom_css",
         "void load_custom_css() { gtk_load_default_css(); }"),
        ("utf8_to_wide",
         "static std::wstring utf8_to_wide(const std::string& value) {\n"
         "    wchar_t* wide = win_utf8_to_wide(value.c_str());\n"
         "    std::wstring result(wide ? wide : L\"\");\n"
         "    g_free(wide);\n"
         "    return result;\n"
         "}"),
        ("get_desktop_path",
         "std::string get_desktop_path() {\n"
         "    gchar* path = win_desktop_dir();\n"
         "    std::string result(path ? path : \"\");\n"
         "    g_free(path);\n"
         "    return result;\n"
         "}"),
        ("open_file",
         "void open_file(const std::string& path) { win_open_path(path.c_str()); }"),
        ("extract_shell_icon",
         "GdkPixbuf* extract_shell_icon(const std::string& filepath)"
         " { return shell_icon_for_path(filepath.c_str(), ICON_SIZE); }"),
        ("copy_file_to_clipboard",
         "void copy_file_to_clipboard(const char* filepath)"
         " { win_clipboard_copy_file(filepath); }"),
    ],
    "0-6-beta/shellbar.cpp": [
        ("utf8_to_wide",
         "static std::wstring utf8_to_wide(const std::string& value) {\n"
         "    wchar_t* wide = win_utf8_to_wide(value.c_str());\n"
         "    std::wstring result(wide ? wide : L\"\");\n"
         "    g_free(wide);\n"
         "    return result;\n"
         "}"),
        ("get_window_icon",
         "GdkPixbuf* get_window_icon(HWND hwnd)"
         " { return win_window_icon(hwnd, ICON_SIZE); }"),
        ("extract_shell_icon",
         "GdkPixbuf* extract_shell_icon(const std::string& filepath)"
         " { return shell_icon_for_path(filepath.c_str(), ICON_SIZE); }"),
        ("get_user_desktop_path",
         "std::string get_user_desktop_path() {\n"
         "    gchar* path = win_desktop_dir();\n"
         "    std::string result(path ? path : \"\");\n"
         "    g_free(path);\n"
         "    return result;\n"
         "}"),
        ("get_executable_directory",
         "gchar* get_executable_directory() { return win_executable_dir(); }"),
    ],
    "0-6-beta/control.cpp": [
        ("hicon_to_pixbuf",
         "GdkPixbuf* hicon_to_pixbuf(HICON hIcon) {\n"
         "    GdkPixbuf* pixbuf = shell_hicon_to_pixbuf(hIcon, 0, 0);\n"
         "    if (hIcon) DestroyIcon(hIcon);\n"
         "    return pixbuf;\n"
         "}"),
        ("load_shell_icon_by_index",
         "GdkPixbuf* load_shell_icon_by_index(int index)"
         " { return shell_icon_by_index(index, ICON_SIZE); }"),
    ],
    "0-6-beta/splash.cpp": [
        ("get_executable_dir",
         "gchar* get_executable_dir() { return win_executable_dir(); }"),
        ("load_custom_css",
         "void load_custom_css() { gtk_load_default_css(); }"),
    ],
    "0-6-beta/splash-fixed.cpp": [
        ("get_executable_dir",
         "gchar* get_executable_dir() { return win_executable_dir(); }"),
        ("load_custom_css",
         "void load_custom_css() { gtk_load_default_css(); }"),
    ],
    "0-6-beta/imageviewer.c": [
        ("utf8_to_wide",
         "static wchar_t *utf8_to_wide(const char *in)\n"
         "{\n"
         "    return win_utf8_to_wide(in);\n"
         "}"),
        ("wide_to_utf8",
         "static char *wide_to_utf8(const wchar_t *in)\n"
         "{\n"
         "    return win_wide_to_utf8(in);\n"
         "}"),
    ],
}

OPEN = (";", "}", "{")


def find_definitions(text, name):
    """Yield (start, end) spans of every top-level definition of `name`."""
    spans = []
    for m in re.finditer(r"\b" + re.escape(name) + r"\s*\(", text):
        start = m.start()
        # Walk back to the boundary of the previous top-level statement so the
        # return type (which may be on the line above) is part of the span.
        i = start - 1
        while i >= 0:
            if text[i] in OPEN:
                break
            i -= 1
        stmt_start = i + 1
        if stmt_start > start:
            continue
        # Skip forward over whitespace/newlines and blank lines.
        while stmt_start < len(text) and text[stmt_start] in " \t\r\n":
            stmt_start += 1

        # Find the closing paren of the parameter list.
        depth = 0
        j = m.end() - 1
        while j < len(text):
            if text[j] == "(":
                depth += 1
            elif text[j] == ")":
                depth -= 1
                if depth == 0:
                    break
            j += 1
        if j >= len(text):
            continue

        k = j + 1
        while k < len(text) and text[k] in " \t\r\n":
            k += 1
        if k >= len(text) or text[k] == ";":
            continue  # a declaration, not a definition
        if text[k] != "{":
            continue  # initialiser list / macro, leave it alone

        # Brace-match the body.
        depth = 0
        e = k
        while e < len(text):
            if text[e] == "{":
                depth += 1
            elif text[e] == "}":
                depth -= 1
                if depth == 0:
                    break
            e += 1
        if e >= len(text):
            continue

        spans.append((stmt_start, e + 1))
    return spans


def main():
    failures = []
    for rel, entries in PLAN.items():
        path = ROOT / rel
        raw = path.read_bytes().decode("utf-8")
        crlf = "\r\n" in raw
        text = raw.replace("\r\n", "\n")

        for name, replacement in entries:
            spans = find_definitions(text, name)
            if len(spans) != 1:
                failures.append(f"{rel}: {name}: {len(spans)} definitions")
                continue
            start, end = spans[0]
            text = text[:start] + replacement + text[end:]

        if not text.startswith('#include "winutil.h"'):
            text = "\n".join(INCLUDES) + "\n\n" + text

        out = text.replace("\n", "\r\n") if crlf else text
        path.write_bytes(out.encode("utf-8"))
        print(f"rewrote {rel}")

    if failures:
        print("\nFAILED:")
        for f in failures:
            print("  " + f)
        return 1
    return 0


if __name__ == "__main__":
    sys.exit(main())
