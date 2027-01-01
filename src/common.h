#pragma once

#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif

#include <windows.h>
#include <cstdint>
#include <string>
#include <vector>
#include <algorithm>

struct SaveLocation {
    std::wstring path;        // Existing directory or specific file path
    bool is_file = false;     // If true, explorer /select,"path"; else explorer "path"
    bool is_save = true;      // true = save data, false = config only
    std::wstring tag;         // e.g. L"主存档", L"Steam云档", L"Goldberg", L"CODEX", L"配置"
    uint64_t size_bytes = 0;
    uint64_t mtime = 0;       // FILETIME as uint64
};

struct GameEntry {
    std::wstring name;            // Display name (canonical or detected)
    std::wstring zh_alias;        // Chinese alias (displayed muted + searchable)
    std::wstring source;          // e.g. L"Steam", L"Epic", L"学习版 (Goldberg)", L"存档反查"
    uint32_t steam_id = 0;
    uint32_t gog_id = 0;
    std::wstring install_dir;     // Detected game install directory (if any)
    std::wstring exe_path;        // Detected main .exe for icon extraction (if any)
    std::vector<SaveLocation> saves;
    uint64_t total_save_size = 0;
    uint64_t latest_mtime = 0;
    bool is_cracked = false;
    bool is_legit = false;
    int icon_index = -1;          // Index in UI HIMAGELIST

    // Precomputed lowercase search text (name + zh_alias + steam_id + primary save path)
    std::wstring search_blob;

    bool has_saves() const { return !saves.empty(); }
    const SaveLocation* primary_save() const {
        if (saves.empty()) return nullptr;
        for (const auto& s : saves) {
            if (s.is_save) return &s;
        }
        return &saves[0];
    }
};

// UTF-8 <-> UTF-16 helpers
inline std::wstring Utf8ToWide(const std::string& s) {
    if (s.empty()) return {};
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), out.data(), len);
    return out;
}

inline std::string WideToUtf8(const std::wstring& w) {
    if (w.empty()) return {};
    int len = WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), nullptr, 0, nullptr, nullptr);
    if (len <= 0) return {};
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), (int)w.size(), out.data(), len, nullptr, nullptr);
    return out;
}

inline std::wstring ToLowerW(std::wstring s) {
    if (!s.empty()) {
        CharLowerBuffW(s.data(), (DWORD)s.size());
    }
    return s;
}

inline std::wstring NormalizePathW(std::wstring p) {
    for (auto& ch : p) {
        if (ch == L'/') ch = L'\\';
    }
    // Collapse duplicate backslashes (preserve UNC prefix \\)
    std::wstring out;
    out.reserve(p.size());
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == L'\\' && i > 0 && !out.empty() && out.back() == L'\\') {
            if (i == 1) out.push_back(L'\\');
            continue;
        }
        out.push_back(p[i]);
    }
    // Strip trailing backslash unless drive root like "C:\"
    while (out.size() > 3 && out.back() == L'\\') {
        out.pop_back();
    }
    return out;
}

inline bool PathExistsW(const std::wstring& p, bool* is_dir = nullptr) {
    DWORD attr = GetFileAttributesW(p.c_str());
    if (attr == INVALID_FILE_ATTRIBUTES) return false;
    if (is_dir) *is_dir = (attr & FILE_ATTRIBUTE_DIRECTORY) != 0;
    return true;
}

inline bool EnsureDirectoryTreeW(const std::wstring& dirPath) {
    std::wstring norm = NormalizePathW(dirPath);
    if (norm.empty()) return false;
    bool isDir = false;
    if (PathExistsW(norm, &isDir)) return isDir;

    size_t start = 0;
    if (norm.size() >= 2 && norm[1] == L':') start = 3; // skip "C:\"
    while (start <= norm.size()) {
        size_t pos = norm.find(L'\\', start);
        std::wstring sub = (pos == std::wstring::npos) ? norm : norm.substr(0, pos);
        if (sub.size() > 2 && !PathExistsW(sub)) {
            if (!CreateDirectoryW(sub.c_str(), nullptr)) {
                DWORD err = GetLastError();
                if (err != ERROR_ALREADY_EXISTS) return false;
            }
        }
        if (pos == std::wstring::npos) break;
        start = pos + 1;
    }
    return PathExistsW(norm, &isDir) && isDir;
}

inline std::wstring FormatSizeW(uint64_t bytes) {
    wchar_t buf[64];
    if (bytes == 0) return L"-";
    if (bytes < 1024ULL) {
        swprintf_s(buf, L"%llu B", (unsigned long long)bytes);
    } else if (bytes < 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.1f KB", bytes / 1024.0);
    } else if (bytes < 1024ULL * 1024ULL * 1024ULL) {
        swprintf_s(buf, L"%.2f MB", bytes / (1024.0 * 1024.0));
    } else {
        swprintf_s(buf, L"%.2f GB", bytes / (1024.0 * 1024.0 * 1024.0));
    }
    return buf;
}

inline std::wstring FormatDateW(uint64_t ft64) {
    if (ft64 == 0) return L"-";
    FILETIME ft;
    ft.dwLowDateTime = (DWORD)(ft64 & 0xFFFFFFFFULL);
    ft.dwHighDateTime = (DWORD)(ft64 >> 32);
    FILETIME localFt;
    SYSTEMTIME st;
    if (!FileTimeToLocalFileTime(&ft, &localFt) || !FileTimeToSystemTime(&localFt, &st)) {
        return L"-";
    }
    wchar_t buf[64];
    swprintf_s(buf, L"%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return buf;
}
