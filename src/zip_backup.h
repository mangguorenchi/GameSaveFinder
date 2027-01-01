#pragma once
#include "common.h"

// Default quick backup directory: <Documents>\SaveFinder Backups
std::wstring GetDefaultBackupDir();

// Sanitize a game name into a safe Windows filename stem
std::wstring SanitizeFilenameW(const std::wstring& name);

// Creates a standard UTF-8 ZIP archive containing all save locations of a game.
bool BackupGameSavesToZip(const GameEntry& game, const std::wstring& zipPath, std::wstring& errorMsg);

// Restores a ZIP archive into a game's save location(s).
// Supports both SaveFinder-created archives (single/multi-location) and regular user ZIPs.
// Writes count of restored files to outRestoredCount.
bool RestoreGameSavesFromZip(const GameEntry& game, const std::wstring& zipPath,
                             int& outRestoredCount, std::wstring& errorMsg);

// Moves all detected save locations of a game safely to the Windows Recycle Bin.
bool RecycleGameSaves(HWND hwndOwner, const GameEntry& game, std::wstring& errorMsg);
