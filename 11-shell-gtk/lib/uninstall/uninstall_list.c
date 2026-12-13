#include "uninstall_list.h"

#include <windows.h>
#include <string.h>

static wchar_t *dup_wide (const wchar_t *text)
{
    if (!text)
        return NULL;

    size_t length = wcslen (text);
    wchar_t *copy = g_new (wchar_t, length + 1);
    memcpy (copy, text, (length + 1) * sizeof (wchar_t));
    return copy;
}

static void append_entry (PtkUninstallEntry **entries, guint *count,
                          const wchar_t *name, const wchar_t *command,
                          const wchar_t *icon_path)
{
    *entries = g_renew (PtkUninstallEntry, *entries, *count + 1);

    PtkUninstallEntry *entry = &(*entries)[*count];
    entry->name = dup_wide (name);
    entry->command = dup_wide (command);
    entry->icon_path = dup_wide (icon_path);

    (*count)++;
}

PtkUninstallEntry *ptk_uninstall_entries_read (guint *count)
{
    static const wchar_t *const uninstall_key =
        L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall";
    HKEY roots[] = { HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER };

    PtkUninstallEntry *entries = NULL;
    guint entry_count = 0;

    if (count)
        *count = 0;

    for (size_t r = 0; r < G_N_ELEMENTS (roots); r++)
    {
        HKEY main_key;

        if (RegOpenKeyExW (roots[r], uninstall_key, 0, KEY_READ, &main_key) != ERROR_SUCCESS)
            continue;

        DWORD index = 0;
        wchar_t subkey[256];
        DWORD   subkey_len = G_N_ELEMENTS (subkey);

        while (RegEnumKeyExW (main_key, index++, subkey, &subkey_len,
                              NULL, NULL, NULL, NULL) == ERROR_SUCCESS)
        {
            HKEY app_key;

            if (RegOpenKeyExW (main_key, subkey, 0, KEY_READ, &app_key) != ERROR_SUCCESS)
            {
                subkey_len = G_N_ELEMENTS (subkey);
                continue;
            }

            wchar_t name[256];
            wchar_t command[1024];
            wchar_t icon[512];
            DWORD   name_size = sizeof (name);
            DWORD   command_size = sizeof (command);
            DWORD   icon_size = sizeof (icon);

            if (RegQueryValueExW (app_key, L"DisplayName", NULL, NULL,
                                  (LPBYTE) name, &name_size) == ERROR_SUCCESS &&
                RegQueryValueExW (app_key, L"UninstallString", NULL, NULL,
                                  (LPBYTE) command, &command_size) == ERROR_SUCCESS)
            {
                const wchar_t *icon_path = NULL;

                /* Truncated or non-string values still work: name and command
                 * are what the list needs, the icon is only decoration. */
                if (RegQueryValueExW (app_key, L"DisplayIcon", NULL, NULL,
                                      (LPBYTE) icon, &icon_size) == ERROR_SUCCESS)
                    icon_path = icon;

                append_entry (&entries, &entry_count, name, command, icon_path);
            }

            RegCloseKey (app_key);
            subkey_len = G_N_ELEMENTS (subkey);
        }

        RegCloseKey (main_key);
    }

    if (count)
        *count = entry_count;

    return entries;
}

void ptk_uninstall_entries_free (PtkUninstallEntry *entries, guint count)
{
    if (!entries)
        return;

    for (guint i = 0; i < count; i++)
    {
        g_free (entries[i].name);
        g_free (entries[i].command);
        g_free (entries[i].icon_path);
    }

    g_free (entries);
}
