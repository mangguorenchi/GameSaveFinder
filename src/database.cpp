#include "database.h"
#include <zlib.h>
#include <fstream>
#include <cstring>

namespace {

std::wstring NormalizeNameKey(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t ch : s) {
        // Strip trademark/registered symbols, spaces, and common punctuation so "BongoCat" matches "Bongo Cat"
        if (ch == L'\u2122' || ch == L'\u00AE' || ch == L'\u00A9') continue;
        if (ch == L' ' || ch == L'\t' || ch == L':' || ch == L'-' || ch == L'_' || ch == L'\'' || ch == L'.') continue;
        out.push_back(ch);
    }
    return ToLowerW(out);
}

bool ReadU32(const uint8_t* buf, size_t size, size_t& pos, uint32_t& out) {
    if (pos + 4 > size) return false;
    std::memcpy(&out, buf + pos, 4);
    pos += 4;
    return true;
}

bool ReadU16(const uint8_t* buf, size_t size, size_t& pos, uint16_t& out) {
    if (pos + 2 > size) return false;
    std::memcpy(&out, buf + pos, 2);
    pos += 2;
    return true;
}

bool ReadU8(const uint8_t* buf, size_t size, size_t& pos, uint8_t& out) {
    if (pos + 1 > size) return false;
    out = buf[pos++];
    return true;
}

bool ReadStrW(const uint8_t* buf, size_t size, size_t& pos, std::wstring& out) {
    uint16_t len = 0;
    if (!ReadU16(buf, size, pos, len)) return false;
    if (pos + len > size) return false;
    if (len == 0) {
        out.clear();
    } else {
        std::string utf8(reinterpret_cast<const char*>(buf + pos), len);
        out = Utf8ToWide(utf8);
    }
    pos += len;
    return true;
}

} // namespace

bool GameDatabase::LoadFromCompressedBuffer(const uint8_t* data, size_t size) {
    if (!data || size < 8) return false;
    uint32_t rawSize = 0;
    std::memcpy(&rawSize, data, 4);
    if (rawSize == 0 || rawSize > 128 * 1024 * 1024) return false;

    std::vector<uint8_t> raw(rawSize);
    uLongf destLen = rawSize;
    int rc = uncompress(raw.data(), &destLen, data + 4, (uLong)(size - 4));
    if (rc != Z_OK || destLen != rawSize) return false;

    return ParseRaw(raw.data(), raw.size());
}

bool GameDatabase::LoadFromEmbeddedResource(HINSTANCE hInst, int resId) {
    HRSRC hRes = FindResourceW(hInst, MAKEINTRESOURCEW(resId), RT_RCDATA);
    if (!hRes) return false;
    HGLOBAL hMem = LoadResource(hInst, hRes);
    if (!hMem) return false;
    DWORD sz = SizeofResource(hInst, hRes);
    const uint8_t* ptr = static_cast<const uint8_t*>(LockResource(hMem));
    return LoadFromCompressedBuffer(ptr, sz);
}

bool GameDatabase::LoadFromFile(const std::wstring& path) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart <= 8 || li.QuadPart > 64 * 1024 * 1024) {
        CloseHandle(h);
        return false;
    }
    std::vector<uint8_t> buf((size_t)li.QuadPart);
    DWORD rd = 0;
    BOOL ok = ReadFile(h, buf.data(), (DWORD)buf.size(), &rd, nullptr);
    CloseHandle(h);
    if (!ok || rd != buf.size()) return false;
    return LoadFromCompressedBuffer(buf.data(), buf.size());
}

bool GameDatabase::ParseRaw(const uint8_t* raw, size_t rawSize) {
    if (rawSize < 8 || std::memcmp(raw, "GSF1", 4) != 0) return false;
    size_t pos = 4;
    uint32_t count = 0;
    if (!ReadU32(raw, rawSize, pos, count)) return false;

    games.clear();
    games.reserve(count);

    for (uint32_t i = 0; i < count; ++i) {
        DbGame g;
        g.id = i;
        if (!ReadStrW(raw, rawSize, pos, g.name)) return false;
        if (!ReadStrW(raw, rawSize, pos, g.zh_alias)) return false;
        if (!ReadU32(raw, rawSize, pos, g.steam_id)) return false;
        if (!ReadU32(raw, rawSize, pos, g.gog_id)) return false;

        uint8_t extraCount = 0;
        if (!ReadU8(raw, rawSize, pos, extraCount)) return false;
        g.steam_extra.reserve(extraCount);
        for (uint8_t j = 0; j < extraCount; ++j) {
            uint32_t sid = 0;
            if (!ReadU32(raw, rawSize, pos, sid)) return false;
            g.steam_extra.push_back(sid);
        }

        uint8_t dirCount = 0;
        if (!ReadU8(raw, rawSize, pos, dirCount)) return false;
        g.install_dirs.reserve(dirCount);
        for (uint8_t j = 0; j < dirCount; ++j) {
            std::wstring d;
            if (!ReadStrW(raw, rawSize, pos, d)) return false;
            g.install_dirs.push_back(std::move(d));
        }

        uint8_t fileCount = 0;
        if (!ReadU8(raw, rawSize, pos, fileCount)) return false;
        g.files.reserve(fileCount);
        for (uint8_t j = 0; j < fileCount; ++j) {
            DbFileRule fr;
            if (!ReadU8(raw, rawSize, pos, fr.flags)) return false;
            if (!ReadStrW(raw, rawSize, pos, fr.path)) return false;
            g.files.push_back(std::move(fr));
        }

        games.push_back(std::move(g));
    }

    BuildIndices();
    return true;
}

void GameDatabase::BuildIndices() {
    by_steam_id.clear();
    by_gog_id.clear();
    by_name_lower.clear();
    by_install_dir_lower.clear();

    by_steam_id.reserve(games.size());
    by_name_lower.reserve(games.size());
    by_install_dir_lower.reserve(games.size());

    for (const auto& g : games) {
        if (g.steam_id != 0) {
            by_steam_id.emplace(g.steam_id, g.id);
        }
        for (uint32_t sid : g.steam_extra) {
            if (sid != 0) by_steam_id.emplace(sid, g.id);
        }
        if (g.gog_id != 0) {
            by_gog_id.emplace(g.gog_id, g.id);
        }
        by_name_lower.emplace(NormalizeNameKey(g.name), g.id);
        for (const auto& d : g.install_dirs) {
            auto key = ToLowerW(d);
            if (!key.empty()) {
                by_install_dir_lower[key].push_back(g.id);
            }
        }
    }
}

const DbGame* GameDatabase::FindBySteamId(uint32_t appid) const {
    auto it = by_steam_id.find(appid);
    if (it == by_steam_id.end()) return nullptr;
    return &games[it->second];
}

const DbGame* GameDatabase::FindByGogId(uint32_t gogid) const {
    auto it = by_gog_id.find(gogid);
    if (it == by_gog_id.end()) return nullptr;
    return &games[it->second];
}

const DbGame* GameDatabase::FindByName(const std::wstring& name) const {
    auto it = by_name_lower.find(NormalizeNameKey(name));
    if (it == by_name_lower.end()) return nullptr;
    return &games[it->second];
}

const std::vector<uint32_t>* GameDatabase::FindByInstallDir(const std::wstring& folderName) const {
    auto it = by_install_dir_lower.find(ToLowerW(folderName));
    if (it == by_install_dir_lower.end()) return nullptr;
    return &it->second;
}
