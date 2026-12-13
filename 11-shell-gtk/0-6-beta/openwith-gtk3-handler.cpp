//g++  openwith-gtk3-handler.cpp -o openwith.exe -L.  `pkg-config --cflags --libs gtk+-3.0 gdk-pixbuf-2.0`  -lshlwapi -lole32 -luuid -lcomctl32 -lshell32 -std=c++17 -mwindows -luxtheme -lversion

#include <gtk/gtk.h>
#include <windows.h>
#include <shlwapi.h>
#include <commdlg.h>
#include <string>
#include <vector>
#include <iostream>
#include <set>
#include <algorithm>
#include <versionhelpers.h>
#include <shlwapi.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <shlguid.h>
#include <fstream>
#include <iterator>
#include <cctype>
#include <cstring>

#include "icons.h"
#include "winutil.h"
#include "gtkui.h"

// ---------------- Data Structures ----------------

struct AppCommand {
    std::string verb;
    std::string command;
    std::string displayName;
    std::string exePath;
};

// ---------------- Helper Functions ----------------

// Extract file extension (without dot)
std::string getFileExtension(const std::string &filePath) {
    char ext[_MAX_EXT];
    _splitpath_s(filePath.c_str(), NULL, 0, NULL, 0, NULL, 0, ext, _MAX_EXT);
    if (ext[0] == '.') return std::string(ext + 1); // remove dot
    return std::string(ext);
}

// Convert wide string to UTF-8
std::string wideToUtf8(const std::wstring &wstr) {
    if (wstr.empty()) return {};
    char *utf8 = win_wide_to_utf8(wstr.c_str());
    if (!utf8) return {};
    std::string result(utf8);
    g_free(utf8);
    return result;
}

// Convert UTF-8 / ANSI to wide
std::wstring ansiToWide(const std::string &s) {
    if (s.empty()) return {};
    wchar_t *wide = win_utf8_to_wide(s.c_str());
    if (!wide) return {};
    std::wstring result(wide);
    g_free(wide);
    return result;
}

// Expand environment variables in an ANSI string (returns expanded string)
std::string expandEnvA(const std::string &s) {
    char buf[8192];
    DWORD r = ExpandEnvironmentStringsA(s.c_str(), buf, (DWORD)sizeof(buf));
    if (r == 0 || r >= sizeof(buf)) return s;
    return std::string(buf);
}

// Extract first executable token from a command line
// e.g. "\"C:\\Program Files\\GIMP\\bin\\gimp.exe\" \"%1\"" -> "C:\\Program Files\\GIMP\\bin\\gimp.exe"
std::string extractExePathFromCommand(const std::string &cmd) {
    std::string expanded = expandEnvA(cmd);
    size_t i = 0;
    // skip leading spaces
    while (i < expanded.size() && isspace((unsigned char)expanded[i])) ++i;
    if (i >= expanded.size()) return {};

    if (expanded[i] == '"') {
        size_t j = expanded.find('"', i + 1);
        if (j == std::string::npos) return {};
        return expanded.substr(i + 1, j - (i + 1));
    } else {
        // first token until space
        size_t j = expanded.find(' ', i);
        std::string token = (j == std::string::npos) ? expanded.substr(i) : expanded.substr(i, j - i);
        // If token has comma or other, trim
        return token;
    }
}

// Try to resolve an executable filename (maybe just "notepad.exe") via SearchPath
// returns full path on success or the original token if not found
std::string locateExecutable(const std::string &token) {
    if (token.empty()) return {};
    char buf[MAX_PATH];
    // If token already contains path separators, return it (but normalize)
    if (token.find('\\') != std::string::npos || token.find('/') != std::string::npos) {
        return token;
    }
    DWORD r = SearchPathA(NULL, token.c_str(), NULL, MAX_PATH, buf, NULL);
    if (r != 0 && r < MAX_PATH) return std::string(buf);
    return token; // fallback
}

// Get FileDescription from exe's version info (ANSI path)
std::string getFileDescriptionFromExe(const std::string &exePath) {
    if (exePath.empty()) return {};

    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeA(exePath.c_str(), &handle);
    if (size == 0) return {};

    std::vector<char> data(size);
    if (!GetFileVersionInfoA(exePath.c_str(), handle, size, data.data())) return {};

    // Get translation table
    struct LANGANDCODEPAGE { WORD wLanguage; WORD wCodePage; } *trans = nullptr;
    UINT cbTranslate = 0;
    if (VerQueryValueA(data.data(), "\\VarFileInfo\\Translation", (LPVOID*)&trans, &cbTranslate) && cbTranslate >= sizeof(LANGANDCODEPAGE)) {
        // use first translation found
        char subBlock[128];
        snprintf(subBlock, sizeof(subBlock), "\\StringFileInfo\\%04x%04x\\FileDescription", trans[0].wLanguage, trans[0].wCodePage);
        LPVOID pv = nullptr;
        UINT cb = 0;
        if (VerQueryValueA(data.data(), subBlock, &pv, &cb) && pv && cb > 0) {
            return std::string((char*)pv);
        }
    } else {
        // fallback: try common US English CP
        LPVOID pv = nullptr;
        UINT cb = 0;
        if (VerQueryValueA(data.data(), "\\StringFileInfo\\040904E4\\FileDescription", &pv, &cb) && pv && cb > 0) {
            return std::string((char*)pv);
        }
    }

    return {};
}

// Try read FriendlyAppName from HKCR\Applications\<exe>\FriendlyAppName (wide)
std::string getFriendlyFromApplicationsKey(const std::string &exeFilename) {
    if (exeFilename.empty()) return {};
    // exeFilename expected like "gimp-2.10.exe" or full path; extract base name
    std::wstring wExe = ansiToWide(exeFilename);
    std::wstring base;
    size_t pos = wExe.find_last_of(L"\\/");
    if (pos != std::wstring::npos) base = wExe.substr(pos + 1); else base = wExe;

    std::wstring key = L"Applications\\";
    key += base;

    // Try "FriendlyAppName" value first (could be indirect pointer like "@...,-123")
    wchar_t buf[2048];
    DWORD bufSize = sizeof(buf);
    LONG rv = RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), L"FriendlyAppName", RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, buf, &bufSize);
    if (rv == ERROR_SUCCESS && buf[0] != L'\0') {
        std::wstring candidate(buf);
        // If candidate looks like indirect string (starts with '@' or contains ',') try SHLoadIndirectString
        if (!candidate.empty() && candidate[0] == L'@') {
            wchar_t out[1024];
            HRESULT hr = SHLoadIndirectString(candidate.c_str(), out, (UINT)sizeof(out)/sizeof(wchar_t), NULL);
            if (SUCCEEDED(hr) && out[0] != L'\0') return wideToUtf8(std::wstring(out));
        }
        // otherwise use directly
        return wideToUtf8(candidate);
    }

    // If no FriendlyAppName, try default value of the key
    bufSize = sizeof(buf);
    rv = RegGetValueW(HKEY_CLASSES_ROOT, key.c_str(), NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, buf, &bufSize);
    if (rv == ERROR_SUCCESS && buf[0] != L'\0') {
        std::wstring candidate(buf);
        if (!candidate.empty() && candidate[0] == L'@') {
            wchar_t out[1024];
            HRESULT hr = SHLoadIndirectString(candidate.c_str(), out, (UINT)sizeof(out)/sizeof(wchar_t), NULL);
            if (SUCCEEDED(hr) && out[0] != L'\0') return wideToUtf8(std::wstring(out));
        }
        return wideToUtf8(candidate);
    }

    return {};
}

// Compute a friendly display name for a command line
std::string computeDisplayNameForCommand(const std::string &command) {
    // 1) extract exe token
    std::string exeToken = extractExePathFromCommand(command);
    if (exeToken.empty()) {
        // fallback: show a shortened command
        std::string shortCmd = command;
        if (shortCmd.size() > 60) shortCmd = shortCmd.substr(0, 57) + "...";
        return shortCmd;
    }

    // 2) try to locate actual executable path if it's not already a path
    std::string exePath = locateExecutable(exeToken);

    // 3) try HKCR\Applications\<exe>\FriendlyAppName
    // pass exe filename, not full path
    size_t pos = exePath.find_last_of("\\/");
    std::string exeFilename = (pos == std::string::npos) ? exePath : exePath.substr(pos + 1);
    std::string friendly = getFriendlyFromApplicationsKey(exeFilename);
    if (!friendly.empty()) return friendly;

    // 4) try file version FileDescription
    std::string desc = getFileDescriptionFromExe(exePath);
    if (!desc.empty()) return desc;

    // 5) fallback: filename without extension (user-friendly)
    std::string name = exeFilename;
    size_t dot = name.rfind('.');
    if (dot != std::string::npos) name = name.substr(0, dot);
    // convert e.g. "notepad" -> "Notepad"
    if (!name.empty()) {
        name[0] = (char)toupper((unsigned char)name[0]);
    }
    return name;
}

// ---------------- Registry enumeration (unchanged) ----------------

// Enumerate verbs under a given shell key (relative to HKCR) and append to apps. Deduplicates by command.
void enumerateShellKey(const std::wstring &shellKey, std::vector<AppCommand> &apps, std::set<std::string> &seen) {
    HKEY hKey;
    if (RegOpenKeyExW(HKEY_CLASSES_ROOT, shellKey.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS) return;

    DWORD index = 0;
    wchar_t verbName[512];
    DWORD verbSize;
    while (true) {
        verbSize = sizeof(verbName) / sizeof(wchar_t);
        FILETIME ft;
        LONG enumRes = RegEnumKeyExW(hKey, index, verbName, &verbSize, NULL, NULL, NULL, &ft);
        if (enumRes != ERROR_SUCCESS) break;

        std::wstring commandKey = shellKey + L"\\" + verbName + L"\\command";
        wchar_t cmd[4096];
        DWORD cmdSize = sizeof(cmd);
        LONG cmdRes = RegGetValueW(HKEY_CLASSES_ROOT, commandKey.c_str(), NULL, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, NULL, cmd, &cmdSize);
        if (cmdRes == ERROR_SUCCESS) {
            std::string cmdUtf = wideToUtf8(cmd);
            if (!cmdUtf.empty() && seen.insert(cmdUtf).second) {
                // compute friendly display name
                std::string display = computeDisplayNameForCommand(cmdUtf);
                std::string exePath = extractExePathFromCommand(cmdUtf);
                apps.push_back({ wideToUtf8(verbName), cmdUtf, display, exePath });
            }
        }
        index++;
    }

    RegCloseKey(hKey);
}

// Query Windows registry for user defined handlers of extension
std::vector<AppCommand> getApplicationsFromRegistry(const std::string &ext) {
    std::vector<AppCommand> apps;
    if (ext.empty()) return apps;

    std::wstring wext(ext.begin(), ext.end());
    std::wstring baseFileExts = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\FileExts\\." + wext;
    std::wstring baseUrlAssoc = L"Software\\Microsoft\\Windows\\Shell\\Associations\\UrlAssociations\\" + wext;

    // Deduplication sets
    std::set<std::string> seenCommands;
    std::set<std::string> seenExePaths;

    auto shouldExclude = [](const AppCommand &a) -> bool {
        if (a.exePath.empty()) return false;

        // normalize lowercase exe path
        std::string exeLower = a.exePath;
        std::transform(exeLower.begin(), exeLower.end(), exeLower.begin(), ::tolower);

        // --- System32 exclusion with exceptions ---
        if (exeLower.find("\\windows\\system32\\") != std::string::npos) {
            if (exeLower.find("notepad.exe") == std::string::npos &&
                exeLower.find("wordpad.exe") == std::string::npos &&
                exeLower.find("write.exe")   == std::string::npos &&
                exeLower.find("mspaint.exe") == std::string::npos) {
                return true; // exclude all except allowed user apps
            }
        }

        // --- Specific system helpers ---
        if (exeLower.find("rundll32.exe") != std::string::npos) return true;
        if (exeLower.find("provtool.exe") != std::string::npos) return true;

        // --- Display name filters ---
        std::string dispLower = a.displayName;
        std::transform(dispLower.begin(), dispLower.end(), dispLower.begin(), ::tolower);

        if (dispLower.find("windows host process") != std::string::npos) return true;
        if (dispLower.find("provisioning runtime processing tool") != std::string::npos) return true;

        return false;
    };

    auto collectApps = [&](std::vector<AppCommand> &tmp, std::vector<AppCommand> &out) {
        for (auto &a : tmp) {
            if (shouldExclude(a)) continue;
            if (!a.exePath.empty() && seenExePaths.insert(a.exePath).second) {
                out.push_back(a);
            }
        }
    };

    auto processList = [&](HKEY root, const std::wstring &path) {
        // --- OpenWithList ---
        HKEY hList;
        if (RegOpenKeyExW(root, (path + L"\\OpenWithList").c_str(), 0, KEY_READ, &hList) == ERROR_SUCCESS) {
            DWORD index = 0;
            wchar_t subKeyName[512];
            DWORD subKeyNameSize;
            while (true) {
                subKeyNameSize = sizeof(subKeyName) / sizeof(wchar_t);
                FILETIME ft;
                LONG enumRes = RegEnumKeyExW(hList, index, subKeyName, &subKeyNameSize, NULL, NULL, NULL, &ft);
                if (enumRes != ERROR_SUCCESS) break;
                if (subKeyName[0] != L'\0') {
                    std::wstring appShell = L"Applications\\" + std::wstring(subKeyName) + L"\\shell";
                    std::vector<AppCommand> tmp;
                    enumerateShellKey(appShell, tmp, seenCommands);
                    collectApps(tmp, apps);
                }
                index++;
            }
            RegCloseKey(hList);
        }

        // --- OpenWithProgids ---
        HKEY hProgid;
        if (RegOpenKeyExW(root, (path + L"\\OpenWithProgids").c_str(), 0, KEY_READ, &hProgid) == ERROR_SUCCESS) {
            DWORD index = 0;
            wchar_t valueName[512];
            DWORD valueNameSize;
            while (true) {
                valueNameSize = sizeof(valueName) / sizeof(wchar_t);
                DWORD valueType = 0;
                LONG enumRes = RegEnumValueW(hProgid, index, valueName, &valueNameSize, NULL, &valueType, NULL, NULL);
                if (enumRes != ERROR_SUCCESS) break;
                if (valueName[0] != L'\0') {
                    std::wstring shellKey = std::wstring(valueName) + L"\\shell";
                    std::vector<AppCommand> tmp;
                    enumerateShellKey(shellKey, tmp, seenCommands);
                    collectApps(tmp, apps);
                }
                index++;
            }
            RegCloseKey(hProgid);
        }
    };

    auto processApplications = [&](HKEY root) {
        HKEY hApps;
        if (RegOpenKeyExW(root, L"Applications", 0, KEY_READ, &hApps) == ERROR_SUCCESS) {
            DWORD index = 0;
            wchar_t appName[512];
            DWORD appNameSize;
            while (true) {
                appNameSize = sizeof(appName) / sizeof(wchar_t);
                FILETIME ft;
                LONG enumRes = RegEnumKeyExW(hApps, index, appName, &appNameSize, NULL, NULL, NULL, &ft);
                if (enumRes != ERROR_SUCCESS) break;
                if (appName[0] != L'\0') {
                    std::wstring shellKey = std::wstring(L"Applications\\") + appName + L"\\shell";
                    std::vector<AppCommand> tmp;
                    enumerateShellKey(shellKey, tmp, seenCommands);
                    collectApps(tmp, apps);
                }
                index++;
            }
            RegCloseKey(hApps);
        }
    };

    // Process HKCU and HKCR for FileExts and UrlAssociations
    processList(HKEY_CURRENT_USER, baseFileExts);
    processList(HKEY_CURRENT_USER, baseUrlAssoc);
    processList(HKEY_CLASSES_ROOT, baseFileExts);
    processList(HKEY_CLASSES_ROOT, baseUrlAssoc);

    // Also process Applications
    processApplications(HKEY_CURRENT_USER);
    processApplications(HKEY_CLASSES_ROOT);

    return apps;
}




// ---------------- Shortcut resolution ----------------

// A .lnk written by Explorer is not a text file. The target lives in binary
// structures (a LinkTargetIDList, a LinkInfo block, and optionally an
// environment-variable or relative form of the path), so hand-parsing it is a
// losing game. The shell link object is asked first, the shell namespace second,
// and the raw bytes are only scanned as a last resort.
struct ResolvedShortcut {
    std::string target;       // filesystem path, URL or shell parse name
    std::string arguments;
    std::string workingDir;
    bool isShellItem = false; // target is a URL / parse name, not a file path
};

// CoInitializeEx for the link objects, released again on the way out.
struct ComScope {
    HRESULT hr;
    ComScope() { hr = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE); }
    ~ComScope() { if (SUCCEEDED(hr)) CoUninitialize(); }
};

static bool equalsNoCasePrefix(const std::string &s, const char *prefix) {
    for (size_t i = 0; prefix[i]; ++i) {
        if (i >= s.size()) return false;
        if (tolower((unsigned char)s[i]) != tolower((unsigned char)prefix[i])) return false;
    }
    return true;
}

static bool endsWithNoCase(const std::string &s, const char *suffix) {
    const size_t n = strlen(suffix);
    if (s.size() < n) return false;
    return equalsNoCasePrefix(s.substr(s.size() - n), suffix);
}

static std::wstring expandEnvW(const std::wstring &value) {
    if (value.empty()) return value;
    DWORD needed = ExpandEnvironmentStringsW(value.c_str(), NULL, 0);
    if (needed == 0) return value;
    std::wstring out(needed, L'\0');
    if (ExpandEnvironmentStringsW(value.c_str(), &out[0], needed) == 0) return value;
    while (!out.empty() && out.back() == L'\0') out.pop_back();
    return out;
}

static bool pathExistsW(const std::wstring &path) {
    if (path.empty()) return false;
    return GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

// Explorer can store a target relative to the folder holding the link.
static std::wstring absoluteAgainstDirW(const std::wstring &path, const std::wstring &dir) {
    if (path.empty() || dir.empty()) return path;
    const bool driveAbsolute = path.size() >= 2 && path[1] == L':';
    const bool unc = path.size() >= 2 && path[0] == L'\\' && path[1] == L'\\';
    if (driveAbsolute || unc) return path;
    wchar_t combined[MAX_PATH * 4] = {0};
    if (!PathCombineW(combined, dir.c_str(), path.c_str())) return path;
    wchar_t canonical[MAX_PATH * 4] = {0};
    if (!PathCanonicalizeW(canonical, combined)) return std::wstring(combined);
    return std::wstring(canonical);
}

static bool resolveShellLinkW(const std::wstring &lnkPath, ResolvedShortcut &out) {
    IShellLinkW *link = NULL;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER,
                                IID_IShellLinkW, (void **)&link)) || !link) {
        return false;
    }

    bool resolved = false;
    IPersistFile *persist = NULL;
    if (SUCCEEDED(link->QueryInterface(IID_IPersistFile, (void **)&persist)) && persist) {
        if (SUCCEEDED(persist->Load(lnkPath.c_str(), STGM_READ))) {
            // Ask the shell to fix up a target that moved or that is only stored
            // as an IDList. No UI, no network search, no tracking.
            link->Resolve(NULL, SLR_NO_UI | SLR_NOSEARCH | SLR_NOTRACK | SLR_NOUPDATE);

            wchar_t lnkDirBuf[MAX_PATH * 4] = {0};
            std::wstring lnkDir;
            if (GetFullPathNameW(lnkPath.c_str(), ARRAYSIZE(lnkDirBuf), lnkDirBuf, NULL)) {
                lnkDir = lnkDirBuf;
                const size_t slash = lnkDir.find_last_of(L"\\/");
                if (slash != std::wstring::npos) lnkDir.erase(slash);
            }

            std::vector<std::wstring> candidates;
            auto addCandidate = [&candidates, &lnkDir](const wchar_t *value) {
                if (!value || !value[0]) return;
                const std::wstring expanded = expandEnvW(value);
                if (expanded.empty()) return;
                // Try the absolute form first, keep the stored form as a fallback.
                candidates.push_back(absoluteAgainstDirW(expanded, lnkDir));
                if (expanded != candidates.back()) candidates.push_back(expanded);
            };

            wchar_t pathBuf[MAX_PATH * 4] = {0};
            if (SUCCEEDED(link->GetPath(pathBuf, ARRAYSIZE(pathBuf), NULL, 0))) addCandidate(pathBuf);
            wchar_t rawBuf[MAX_PATH * 4] = {0};
            if (SUCCEEDED(link->GetPath(rawBuf, ARRAYSIZE(rawBuf), NULL, SLGP_RAWPATH))) addCandidate(rawBuf);

            for (const std::wstring &candidate : candidates) {
                if (!pathExistsW(candidate)) continue;
                out.target = wideToUtf8(candidate);
                resolved = true;
                break;
            }
            if (!resolved) {
                for (const std::wstring &candidate : candidates) {
                    if (candidate.empty()) continue;
                    out.target = wideToUtf8(candidate);
                    resolved = true;
                    break;
                }
            }

            // Links to virtual folders, libraries or the internet have no path in
            // LinkInfo at all: the target only exists as an item ID list.
            if (!resolved || out.target.empty()) {
                PIDLIST_ABSOLUTE pidl = NULL;
                if (SUCCEEDED(link->GetIDList(&pidl)) && pidl) {
                    const SIGDN modes[] = { SIGDN_FILESYSPATH, SIGDN_URL, SIGDN_DESKTOPABSOLUTEPARSING };
                    for (SIGDN mode : modes) {
                        wchar_t *name = NULL;
                        if (SUCCEEDED(SHGetNameFromIDList(pidl, mode, &name)) && name && name[0]) {
                            out.target = wideToUtf8(name);
                            // URLs and "::{CLSID}" parse names are not file paths:
                            // only the shell can open those.
                            out.isShellItem = (mode != SIGDN_FILESYSPATH);
                            resolved = true;
                        }
                        if (name) CoTaskMemFree(name);
                        if (resolved) break;
                    }
                    CoTaskMemFree(pidl);
                }
            }

            wchar_t argsBuf[2048] = {0};
            if (SUCCEEDED(link->GetArguments(argsBuf, ARRAYSIZE(argsBuf))) && argsBuf[0]) {
                out.arguments = wideToUtf8(argsBuf);
            }
            wchar_t workDirBuf[MAX_PATH * 4] = {0};
            if (SUCCEEDED(link->GetWorkingDirectory(workDirBuf, ARRAYSIZE(workDirBuf))) && workDirBuf[0]) {
                out.workingDir = wideToUtf8(expandEnvW(workDirBuf));
            }
        }
        persist->Release();
    }
    link->Release();
    return resolved && !out.target.empty();
}

static bool readFileBytes(const std::string &path, std::vector<char> &out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    out.assign(std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>());
    return !out.empty();
}

// Last resort: scan the raw link bytes. Explorer also writes the target as plain
// ANSI and UTF-16LE text in the LinkInfo block, and that copy survives cases
// where the link object refuses to load (truncated or foreign-written files).
static std::string scanRawLinkForPath(const std::vector<char> &data) {
    std::vector<std::string> candidates;
    const size_t n = data.size();

    for (size_t i = 0; i + 3 < n; ++i) {
        const bool drive = isalpha((unsigned char)data[i]) && data[i + 1] == ':' && data[i + 2] == '\\';
        const bool unc = data[i] == '\\' && data[i + 1] == '\\' && data[i + 2] != 0;
        if (!drive && !unc) continue;
        std::string candidate;
        for (size_t j = i; j < n && candidate.size() < 512 && data[j] >= 0x20 && data[j] != 0x7f; ++j) {
            candidate.push_back(data[j]);
        }
        while (!candidate.empty() && candidate.back() == ' ') candidate.pop_back();
        if (candidate.size() > 3) candidates.push_back(candidate);
    }

    for (size_t i = 0; i + 7 < n; ++i) {
        const bool drive = isalpha((unsigned char)data[i]) && data[i + 1] == 0 && data[i + 2] == ':' &&
                           data[i + 3] == 0 && (data[i + 4] == '\\' || data[i + 4] == '/') && data[i + 5] == 0;
        const bool unc = data[i] == '\\' && data[i + 1] == 0 && data[i + 2] == '\\' && data[i + 3] == 0;
        if (!drive && !unc) continue;
        std::wstring wide;
        for (size_t j = i; j + 1 < n && wide.size() < 512; j += 2) {
            const wchar_t c = (wchar_t)((unsigned char)data[j] | ((unsigned char)data[j + 1] << 8));
            if (c == 0 || c < 0x20) break;
            wide.push_back(c);
        }
        while (!wide.empty() && wide.back() == L' ') wide.pop_back();
        if (wide.size() <= 3) continue;
        const std::string utf8 = wideToUtf8(wide);
        if (!utf8.empty()) candidates.push_back(utf8);
    }

    std::string bestExisting;
    std::string bestAny;
    for (const std::string &candidate : candidates) {
        if (pathExistsW(ansiToWide(candidate))) {
            if (candidate.size() > bestExisting.size()) bestExisting = candidate;
            continue;
        }
        if (candidate.size() > bestAny.size()) bestAny = candidate;
    }
    return bestExisting.empty() ? bestAny : bestExisting;
}

// .url files are INI text, not link files.
static bool resolveInternetShortcut(const std::string &path, ResolvedShortcut &out) {
    std::ifstream file(path, std::ios::binary);
    if (!file) return false;
    std::string line;
    while (std::getline(file, line)) {
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!equalsNoCasePrefix(line, "URL=")) continue;
        std::string url = line.substr(4);
        const size_t first = url.find_first_not_of(" \t");
        if (first == std::string::npos) continue;
        out.target = url.substr(first);
        out.isShellItem = true;
        return true;
    }
    return false;
}

// Resolves what Explorer itself would open for the given file.
static bool resolveShortcut(const std::string &path, ResolvedShortcut &out) {
    out = ResolvedShortcut();
    if (endsWithNoCase(path, ".url")) return resolveInternetShortcut(path, out);

    if (resolveShellLinkW(ansiToWide(path), out) && !out.target.empty()) return true;

    std::vector<char> data;
    if (readFileBytes(path, data)) {
        const std::string scanned = scanRawLinkForPath(data);
        if (!scanned.empty()) {
            out = ResolvedShortcut();
            out.target = scanned;
            return true;
        }
    }
    return false;
}

// Hands a path to the shell so its default handler (or the shell namespace) runs.
static void shellOpenPath(const std::string &path) {
    const std::wstring wide = ansiToWide(path);
    HINSTANCE result = ShellExecuteW(NULL, L"open", wide.c_str(), NULL, NULL, SW_SHOWNORMAL);
    if ((INT_PTR)result <= 32) {
        MessageBoxA(NULL, ("Could not open:\n" + path).c_str(), "Open", MB_ICONERROR);
    }
}

// Replaces %1 / %l / %L in a shell command. Registry commands are written both
// as `app %1` and as `app "%1"`; the placeholder's own quotes have to be
// honoured or the argument comes out double quoted.
static std::string buildCommandLine(const std::string &command, const std::string &filePath) {
    size_t pos = command.find("%1");
    if (pos == std::string::npos) pos = command.find("%l");
    if (pos == std::string::npos) pos = command.find("%L");

    std::string cmdLine = command;
    if (pos == std::string::npos) {
        if (!cmdLine.empty()) cmdLine += ' ';
        cmdLine += '"' + filePath + '"';
        return cmdLine;
    }

    const bool quotedBefore = pos > 0 && command[pos - 1] == '"';
    const bool quotedAfter = pos + 2 < command.size() && command[pos + 2] == '"';
    const std::string replacement = (quotedBefore && quotedAfter) ? filePath : ("\"" + filePath + "\"");
    cmdLine.replace(pos, 2, replacement);
    return cmdLine;
}

// Launch file with application command line (unchanged behavior)
void openFileWithApplication(const std::string &command, const std::string &filePath) {
    // Expand env vars first
    std::string expandedCmd;
    {
        char expandedBuf[8192];
        if (ExpandEnvironmentStringsA(command.c_str(), expandedBuf, (DWORD)sizeof(expandedBuf)) != 0) {
            expandedCmd = std::string(expandedBuf);
        } else {
            expandedCmd = command;
        }
    }

    const std::string cmdLine = buildCommandLine(expandedCmd, filePath);

    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));

    // CreateProcessA needs mutable buffer
    std::vector<char> buf(cmdLine.begin(), cmdLine.end());
    buf.push_back('\0');

    if (!CreateProcessA(NULL, buf.data(), NULL, NULL, FALSE, 0, NULL, NULL, &si, &pi)) {
        MessageBoxA(NULL, ("Failed to launch application:\n" + cmdLine).c_str(), "Error", MB_ICONERROR);
        return;
    }
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
}

// Native Windows File Open dialog
std::string openNativeFileSelector() {
    OPENFILENAMEW ofn;
    wchar_t szFile[MAX_PATH] = {0};
    ZeroMemory(&ofn, sizeof(ofn));
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = NULL;
    ofn.lpstrFile = szFile;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrFilter = L"All Files\0*.*\0";
    ofn.nFilterIndex = 1;
    ofn.Flags = OFN_PATHMUSTEXIST | OFN_FILEMUSTEXIST;

    if (GetOpenFileNameW(&ofn)) {
        // convert to UTF-8
        return wideToUtf8(std::wstring(szFile));
    }
    return "";
}

// GTK3-compatible list box clear
static void clear_list_box(GtkListBox *box) {
    GList *children, *iter;
    children = gtk_container_get_children(GTK_CONTAINER(box));
    for (iter = children; iter != NULL; iter = g_list_next(iter)) {
        gtk_widget_destroy(GTK_WIDGET(iter->data));
    }
    g_list_free(children);
}

// ---------------- Icon helpers ----------------

// Convert HICON to GdkPixbuf; the DIB plumbing is shared in libicons.
static GdkPixbuf* hicon_to_pixbuf(HICON hicon, int desired_w, int desired_h) {
    return shell_hicon_to_pixbuf(hicon, desired_w, desired_h);
}

static GdkPixbuf* get_icon_for_exe(const std::string &exePathUtf8, int size) {
    if (exePathUtf8.empty()) return NULL;
    std::wstring wexe = ansiToWide(exePathUtf8);
    SHFILEINFOW sfi;
    ZeroMemory(&sfi, sizeof(sfi));
    UINT flags = SHGFI_ICON | SHGFI_SMALLICON | SHGFI_USEFILEATTRIBUTES;
    if (PathFileExistsW(wexe.c_str())) {
        flags = SHGFI_ICON | SHGFI_SMALLICON;
    }
    if (SHGetFileInfoW(wexe.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi), flags)) {
        if (sfi.hIcon) {
            GdkPixbuf *pb = hicon_to_pixbuf(sfi.hIcon, size, size);
            DestroyIcon(sfi.hIcon);
            if (pb) return pb;
        }
    }
    return NULL;
}

// ---------------- GTK GUI Elements ----------------

typedef struct {
    GtkWidget *entryFilePath;
    GtkWidget *fileLabel; // shows "File: <path>" and a shortcut's target
    GtkWidget *listBox;
    std::string currentFile;      // the file the chosen app is launched with
    std::string linkPath;         // the .lnk / .url itself, if that is the selection
    std::vector<AppCommand> appList;
    bool isLinkFile = false;
    bool isShortcut = false;      // linkPath resolved to resolved.target
    ResolvedShortcut resolved;
} AppWidgets;

static void on_open_clicked(GtkButton *button, gpointer user_data) {
    AppWidgets *widgets = (AppWidgets *)user_data;

    // A link to the internet or to a virtual shell folder cannot be handed to an
    // arbitrary application, so it always goes through the shell.
    if (widgets->isShortcut && widgets->resolved.isShellItem && !widgets->resolved.target.empty()) {
        shellOpenPath(widgets->resolved.target);
        return;
    }

    GtkListBoxRow *row = gtk_list_box_get_selected_row(GTK_LIST_BOX(widgets->listBox));
    if (!row) {
        // Nothing selected: for a shortcut, do what Explorer does and let the
        // shell run the link's default action.
        if (widgets->isLinkFile && !widgets->linkPath.empty()) shellOpenPath(widgets->linkPath);
        return;
    }
    int idx = gtk_list_box_row_get_index(row);
    if (idx >= 0 && idx < (int)widgets->appList.size()) {
        // currentFile already holds the shortcut's target, never the .lnk itself.
        openFileWithApplication(widgets->appList[idx].command, widgets->currentFile);
    }
}

static GtkWidget* create_app_row(const AppCommand &app) {
    GtkWidget *row = gtk_list_box_row_new();
    GtkWidget *hbox = gtk_box_new(GTK_ORIENTATION_HORIZONTAL, 6);

    GdkPixbuf *icon = NULL;
    if (!app.exePath.empty()) {
        icon = get_icon_for_exe(app.exePath, 16);
    }
    GtkWidget *img = icon ? gtk_image_new_from_pixbuf(icon)
                          : gtk_image_new_from_icon_name("application-x-executable", GTK_ICON_SIZE_MENU);
    if (icon) g_object_unref(icon);
    gtk_box_pack_start(GTK_BOX(hbox), img, FALSE, FALSE, 6);

    GtkWidget *lbl = gtk_label_new(app.displayName.c_str());
    gtk_widget_set_halign(lbl, GTK_ALIGN_START);
    gtk_box_pack_start(GTK_BOX(hbox), lbl, TRUE, TRUE, 6);

    gtk_container_add(GTK_CONTAINER(row), hbox);
    gtk_widget_show_all(row);
    return row;
}

static void populate_app_list(AppWidgets *widgets) {
    clear_list_box(GTK_LIST_BOX(widgets->listBox));
    for (const auto &app : widgets->appList) {
        GtkWidget *row = create_app_row(app);
        gtk_list_box_insert(GTK_LIST_BOX(widgets->listBox), row, -1);
    }
    gtk_widget_show_all(widgets->listBox);
}

// Selects a file, resolving shortcuts to what Explorer would actually open and
// listing the applications registered for the *target's* extension.
static void apply_selected_file(AppWidgets *widgets, const std::string &path);

static void on_find_clicked(GtkButton *button, gpointer user_data) {
    AppWidgets *widgets = (AppWidgets *)user_data;

    const std::string chosen = openNativeFileSelector();
    if (chosen.empty()) return;

    apply_selected_file(widgets, chosen);
}

static void apply_selected_file(AppWidgets *widgets, const std::string &path) {
    widgets->currentFile = path;
    widgets->linkPath.clear();
    widgets->isLinkFile = endsWithNoCase(path, ".lnk") || endsWithNoCase(path, ".url");
    widgets->isShortcut = false;
    widgets->resolved = ResolvedShortcut();

    std::string label = "File: " + path;

    if (widgets->isLinkFile) {
        widgets->linkPath = path;
        ResolvedShortcut resolved;
        if (resolveShortcut(path, resolved) && !resolved.target.empty()) {
            widgets->isShortcut = true;
            widgets->resolved = resolved;
            widgets->currentFile = resolved.target;
            label += "\nTarget: " + resolved.target;
            if (!resolved.arguments.empty()) label += " " + resolved.arguments;
        } else {
            label += "\nTarget: could not be resolved";
        }
    }

    gtk_entry_set_text(GTK_ENTRY(widgets->entryFilePath), path.c_str());
    gtk_label_set_text(GTK_LABEL(widgets->fileLabel), label.c_str());

    // Apps are listed for the target's extension, not for ".lnk"; a virtual
    // target has no extension at all, only the shell can open it.
    std::string extension;
    if (!(widgets->isShortcut && widgets->resolved.isShellItem) && !widgets->currentFile.empty()) {
        extension = getFileExtension(widgets->currentFile);
    }
    widgets->appList = getApplicationsFromRegistry(extension);
    populate_app_list(widgets);
}

// ---------------- Main Application ----------------

int main(int argc, char *argv[]) {
    gtk_init(&argc, &argv);
    gtk_load_default_css();
    ComScope com; // shell link objects need COM; GTK keeps its own reference

    AppWidgets widgets = {};

    GtkWidget *window = gtk_window_new(GTK_WINDOW_TOPLEVEL);
    gtk_window_set_title(GTK_WINDOW(window), "Open With");
    gtk_window_set_default_size(GTK_WINDOW(window), 700, 420);

    g_signal_connect(window, "destroy", G_CALLBACK(gtk_main_quit), NULL);

    GtkWidget *vbox = gtk_box_new(GTK_ORIENTATION_VERTICAL, 6);
    gtk_container_add(GTK_CONTAINER(window), vbox);

    widgets.entryFilePath = gtk_entry_new();
    gtk_entry_set_placeholder_text(GTK_ENTRY(widgets.entryFilePath), "Selected file path...");
    gtk_box_pack_start(GTK_BOX(vbox), widgets.entryFilePath, FALSE, FALSE, 0);

    GtkWidget *btnChoose = gtk_button_new_with_label("Choose File...");
    g_signal_connect(btnChoose, "clicked", G_CALLBACK(on_find_clicked), &widgets);
    gtk_box_pack_start(GTK_BOX(vbox), btnChoose, FALSE, FALSE, 0);

    widgets.fileLabel = gtk_label_new("File: ");
    gtk_widget_set_halign(widgets.fileLabel, GTK_ALIGN_START);
    gtk_label_set_ellipsize(GTK_LABEL(widgets.fileLabel), PANGO_ELLIPSIZE_MIDDLE);
    gtk_label_set_max_width_chars(GTK_LABEL(widgets.fileLabel), 80);
    gtk_box_pack_start(GTK_BOX(vbox), widgets.fileLabel, FALSE, FALSE, 0);

    widgets.listBox = gtk_list_box_new();
    gtk_list_box_set_selection_mode(GTK_LIST_BOX(widgets.listBox), GTK_SELECTION_SINGLE);
    gtk_box_pack_start(GTK_BOX(vbox), widgets.listBox, TRUE, TRUE, 0);

    GtkWidget *btnOpen = gtk_button_new_with_label("Open");
    g_signal_connect(btnOpen, "clicked", G_CALLBACK(on_open_clicked), &widgets);
    gtk_box_pack_start(GTK_BOX(vbox), btnOpen, FALSE, FALSE, 0);

    gtk_widget_show_all(window);

    // Auto-load from argv[1]
    if (argc > 1) {
        apply_selected_file(&widgets, argv[1]);
    }

    gtk_main();
    return 0;
}