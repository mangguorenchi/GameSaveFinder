#pragma once
#include "common.h"
#include "database.h"
#include <functional>

struct ScanOptions {
    std::vector<std::wstring> custom_dirs;
    bool scan_fixed_drives_shallow = true;
    bool include_games_without_saves = false; // Show detected games even if no save file exists yet
};

struct ScanResult {
    std::vector<GameEntry> games;
    uint64_t total_save_bytes = 0;
    uint32_t elapsed_ms = 0;
    uint32_t db_game_count = 0;
};

ScanResult RunFullScan(const GameDatabase& db, const ScanOptions& opts);

// Helper to open Explorer at a SaveLocation (folder directly or /select for file)
void OpenSaveLocationInExplorer(const SaveLocation& loc);
void OpenFolderInExplorer(const std::wstring& dirPath);
