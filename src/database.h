#pragma once
#include "common.h"
#include <unordered_map>

struct DbFileRule {
    uint8_t flags = 0;       // bit 0: save, bit 1: config
    std::wstring path;       // Normalized with '/' placeholders, e.g. <winAppData>/EldenRing/<storeUserId>
};

struct DbGame {
    uint32_t id = 0;         // Index in GameDatabase::games
    std::wstring name;
    std::wstring zh_alias;
    uint32_t steam_id = 0;
    uint32_t gog_id = 0;
    std::vector<uint32_t> steam_extra;
    std::vector<std::wstring> install_dirs;
    std::vector<DbFileRule> files;
};

class GameDatabase {
public:
    std::vector<DbGame> games;
    std::unordered_map<uint32_t, uint32_t> by_steam_id;
    std::unordered_map<uint32_t, uint32_t> by_gog_id;
    std::unordered_map<std::wstring, uint32_t> by_name_lower;
    std::unordered_map<std::wstring, std::vector<uint32_t>> by_install_dir_lower;

    bool LoadFromCompressedBuffer(const uint8_t* data, size_t size);
    bool LoadFromEmbeddedResource(HINSTANCE hInst, int resId);
    bool LoadFromFile(const std::wstring& path);

    const DbGame* FindBySteamId(uint32_t appid) const;
    const DbGame* FindByGogId(uint32_t gogid) const;
    const DbGame* FindByName(const std::wstring& name) const;
    const std::vector<uint32_t>* FindByInstallDir(const std::wstring& folderName) const;

private:
    bool ParseRaw(const uint8_t* raw, size_t rawSize);
    void BuildIndices();
};
