#include "common.h"
#include "database.h"
#include "scanner.h"
#include "zip_backup.h"
#include "dark_ui.h"
#include "resource.h"

#include <commctrl.h>
#include <commdlg.h>
#include <shlobj.h>
#include <shellapi.h>
#include <uxtheme.h>
#include <thread>
#include <memory>
#include <atomic>
#include <fstream>
#include <cstdio>

namespace {

constexpr UINT WM_APP_SCAN_DONE = WM_APP + 1;
constexpr wchar_t kWndClass[] = L"SaveFinderMainWnd";
constexpr wchar_t kRegSettingsKey[] = L"Software\\SaveFinder";

enum class FilterMode {
    AllSaves = 0,
    LegitOnly = 1,
    CrackOnly = 2,
    UninstalledOnly = 3,
};

struct SavedWinRect {
    bool valid = false;
    int x = 0, y = 0, w = 0, h = 0;
    bool maximized = false;
};

struct AppState {
    HINSTANCE hInst = nullptr;
    HWND hwndMain = nullptr;
    HWND hwndList = nullptr;
    HWND hwndHeader = nullptr;
    HWND hwndSearch = nullptr;
    HMENU hMenu = nullptr;
    HFONT hFontMain = nullptr;
    HFONT hFontBold = nullptr;
    HFONT hFontSmall = nullptr;
    HBRUSH hBrushBg = nullptr;
    HBRUSH hBrushSearch = nullptr;
    HIMAGELIST hImgList = nullptr;

    int dpi = 96;
    int searchHeight = 28;
    int statusHeight = 26;
    int hoverRow = -1;
    ULONGLONG lastOpenTick = 0;
    int lastOpenRow = -1;

    // Transient status bar notice (e.g. after quick backup)
    std::wstring statusNotice;
    ULONGLONG statusNoticeUntil = 0;

    GameDatabase db;
    bool dbLoaded = false;

    std::vector<GameEntry> allGames;
    std::vector<int> filteredIndices;
    uint64_t totalScanBytes = 0;
    uint32_t lastScanMs = 0;
    bool scanning = false;

    // View & filter settings
    FilterMode filterMode = FilterMode::AllSaves;
    bool showEmptyGames = false;
    bool singleClickOpen = true;
    int sortCol = 0;       // 0: Name, 1: Source, 2: Size, 3: Date, 4: Path
    bool sortAsc = true;
    std::wstring searchText;
    std::vector<std::wstring> customDirs;
    std::wstring backupDir;
    SavedWinRect savedRect;

    WNDPROC origListProc = nullptr;
    WNDPROC origHeaderProc = nullptr;
    WNDPROC origSearchProc = nullptr;
};

AppState g_app;

int ScaleDpi(int px) {
    return MulDiv(px, g_app.dpi, 96);
}

std::wstring GetActiveBackupDir() {
    return g_app.backupDir.empty() ? GetDefaultBackupDir() : g_app.backupDir;
}

void ShowStatusNotice(const std::wstring& msg, ULONGLONG durationMs = 5000) {
    g_app.statusNotice = msg;
    g_app.statusNoticeUntil = GetTickCount64() + durationMs;
    if (g_app.hwndMain) InvalidateRect(g_app.hwndMain, nullptr, FALSE);
}

// ---------------- Registry Settings ----------------

std::wstring ReadRegStrSetting(HKEY hk, const wchar_t* name) {
    DWORD type = 0, sz = 0;
    if (RegQueryValueExW(hk, name, nullptr, &type, nullptr, &sz) != ERROR_SUCCESS || type != REG_SZ || sz <= 2) {
        return {};
    }
    std::wstring buf(sz / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(hk, name, nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &sz) == ERROR_SUCCESS) {
        while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
        return buf;
    }
    return {};
}

void LoadSettings() {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRegSettingsKey, 0, KEY_READ, &hk) != ERROR_SUCCESS) return;
    DWORD val = 0, sz = sizeof(val);
    if (RegQueryValueExW(hk, L"SingleClickOpen", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS) {
        g_app.singleClickOpen = (val != 0);
    }
    sz = sizeof(val);
    if (RegQueryValueExW(hk, L"ShowEmptyGames", nullptr, nullptr, reinterpret_cast<LPBYTE>(&val), &sz) == ERROR_SUCCESS) {
        g_app.showEmptyGames = (val != 0);
    }

    g_app.backupDir = ReadRegStrSetting(hk, L"BackupDir");

    std::wstring dirs = ReadRegStrSetting(hk, L"CustomDirs");
    size_t start = 0;
    while (start < dirs.size()) {
        size_t sep = dirs.find(L'|', start);
        std::wstring item = (sep == std::wstring::npos) ? dirs.substr(start) : dirs.substr(start, sep - start);
        if (!item.empty()) g_app.customDirs.push_back(item);
        if (sep == std::wstring::npos) break;
        start = sep + 1;
    }

    DWORD wx = 0, wy = 0, ww = 0, wh = 0, wmax = 0;
    sz = sizeof(DWORD);
    bool okW = RegQueryValueExW(hk, L"WinW", nullptr, nullptr, reinterpret_cast<LPBYTE>(&ww), &sz) == ERROR_SUCCESS;
    sz = sizeof(DWORD);
    bool okH = RegQueryValueExW(hk, L"WinH", nullptr, nullptr, reinterpret_cast<LPBYTE>(&wh), &sz) == ERROR_SUCCESS;
    sz = sizeof(DWORD);
    bool okX = RegQueryValueExW(hk, L"WinX", nullptr, nullptr, reinterpret_cast<LPBYTE>(&wx), &sz) == ERROR_SUCCESS;
    sz = sizeof(DWORD);
    bool okY = RegQueryValueExW(hk, L"WinY", nullptr, nullptr, reinterpret_cast<LPBYTE>(&wy), &sz) == ERROR_SUCCESS;
    sz = sizeof(DWORD);
    RegQueryValueExW(hk, L"WinMax", nullptr, nullptr, reinterpret_cast<LPBYTE>(&wmax), &sz);
    if (okW && okH && okX && okY && ww >= 500 && wh >= 400) {
        g_app.savedRect.valid = true;
        g_app.savedRect.x = static_cast<int>(wx);
        g_app.savedRect.y = static_cast<int>(wy);
        g_app.savedRect.w = static_cast<int>(ww);
        g_app.savedRect.h = static_cast<int>(wh);
        g_app.savedRect.maximized = (wmax != 0);
    }

    RegCloseKey(hk);
}

void SaveSettings() {
    HKEY hk = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, kRegSettingsKey, 0, nullptr, 0, KEY_WRITE, nullptr, &hk, nullptr) != ERROR_SUCCESS)
        return;
    DWORD v1 = g_app.singleClickOpen ? 1 : 0;
    DWORD v2 = g_app.showEmptyGames ? 1 : 0;
    RegSetValueExW(hk, L"SingleClickOpen", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v1), sizeof(v1));
    RegSetValueExW(hk, L"ShowEmptyGames", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v2), sizeof(v2));

    RegSetValueExW(hk, L"BackupDir", 0, REG_SZ, reinterpret_cast<const BYTE*>(g_app.backupDir.c_str()),
                   (DWORD)((g_app.backupDir.size() + 1) * sizeof(wchar_t)));

    std::wstring joined;
    for (size_t i = 0; i < g_app.customDirs.size(); ++i) {
        if (i > 0) joined.push_back(L'|');
        joined += g_app.customDirs[i];
    }
    RegSetValueExW(hk, L"CustomDirs", 0, REG_SZ, reinterpret_cast<const BYTE*>(joined.c_str()),
                   (DWORD)((joined.size() + 1) * sizeof(wchar_t)));

    if (g_app.hwndMain) {
        WINDOWPLACEMENT wp{};
        wp.length = sizeof(wp);
        if (GetWindowPlacement(g_app.hwndMain, &wp)) {
            RECT rc = wp.rcNormalPosition;
            DWORD wx = static_cast<DWORD>(rc.left);
            DWORD wy = static_cast<DWORD>(rc.top);
            DWORD ww = static_cast<DWORD>(rc.right - rc.left);
            DWORD wh = static_cast<DWORD>(rc.bottom - rc.top);
            DWORD wmax = (wp.showCmd == SW_SHOWMAXIMIZED) ? 1 : 0;
            RegSetValueExW(hk, L"WinX", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wx), sizeof(wx));
            RegSetValueExW(hk, L"WinY", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wy), sizeof(wy));
            RegSetValueExW(hk, L"WinW", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&ww), sizeof(ww));
            RegSetValueExW(hk, L"WinH", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wh), sizeof(wh));
            RegSetValueExW(hk, L"WinMax", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&wmax), sizeof(wmax));
        }
    }

    RegCloseKey(hk);
}

// ---------------- Icons ----------------

void RebuildIcons() {
    if (g_app.hImgList) {
        ImageList_Destroy(g_app.hImgList);
        g_app.hImgList = nullptr;
    }
    int iconSz = ScaleDpi(16);
    g_app.hImgList = ImageList_Create(iconSz, iconSz, ILC_COLOR32 | ILC_MASK, 64, 64);

    // Index 0: Default folder icon
    SHSTOCKICONINFO sii{};
    sii.cbSize = sizeof(sii);
    if (SUCCEEDED(SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON | SHGSI_SMALLICON, &sii)) && sii.hIcon) {
        ImageList_AddIcon(g_app.hImgList, sii.hIcon);
        DestroyIcon(sii.hIcon);
    } else {
        HICON hApp = (HICON)LoadImageW(g_app.hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, iconSz, iconSz, 0);
        ImageList_AddIcon(g_app.hImgList, hApp);
        if (hApp) DestroyIcon(hApp);
    }

    // Index 1: App icon fallback
    HICON hApp = (HICON)LoadImageW(g_app.hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, iconSz, iconSz, 0);
    if (hApp) {
        ImageList_AddIcon(g_app.hImgList, hApp);
        DestroyIcon(hApp);
    }

    // Extract real game icons from detected executables
    for (auto& g : g_app.allGames) {
        g.icon_index = g.has_saves() ? 0 : 1;
        if (!g.exe_path.empty()) {
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(g.exe_path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | SHGFI_SMALLICON) && sfi.hIcon) {
                int idx = ImageList_AddIcon(g_app.hImgList, sfi.hIcon);
                if (idx >= 0) g.icon_index = idx;
                DestroyIcon(sfi.hIcon);
            }
        }
    }

    ListView_SetImageList(g_app.hwndList, g_app.hImgList, LVSIL_SMALL);
}

// ---------------- Filtering & Sorting ----------------

void ApplyFilterAndSort() {
    std::wstring q = ToLowerW(g_app.searchText);
    std::vector<std::wstring> tokens;
    size_t pos = 0;
    while (pos < q.size()) {
        while (pos < q.size() && iswspace(q[pos])) ++pos;
        size_t start = pos;
        while (pos < q.size() && !iswspace(q[pos])) ++pos;
        if (pos > start) tokens.push_back(q.substr(start, pos - start));
    }

    g_app.filteredIndices.clear();
    g_app.filteredIndices.reserve(g_app.allGames.size());

    for (int i = 0; i < (int)g_app.allGames.size(); ++i) {
        const auto& g = g_app.allGames[i];
        if (!g_app.showEmptyGames && !g.has_saves()) continue;
        if (g_app.filterMode == FilterMode::LegitOnly && !g.is_legit) continue;
        if (g_app.filterMode == FilterMode::CrackOnly && !g.is_cracked) continue;
        if (g_app.filterMode == FilterMode::UninstalledOnly && (g.is_legit || g.is_cracked)) continue;

        bool match = true;
        for (const auto& tok : tokens) {
            if (g.search_blob.find(tok) == std::wstring::npos) {
                match = false;
                break;
            }
        }
        if (match) g_app.filteredIndices.push_back(i);
    }

    std::sort(g_app.filteredIndices.begin(), g_app.filteredIndices.end(), [](int ia, int ib) {
        const auto& a = g_app.allGames[ia];
        const auto& b = g_app.allGames[ib];
        int cmp = 0;
        switch (g_app.sortCol) {
            case 0: cmp = _wcsicmp(a.name.c_str(), b.name.c_str()); break;
            case 1: cmp = _wcsicmp(a.source.c_str(), b.source.c_str()); break;
            case 2:
                cmp = (a.total_save_size < b.total_save_size) ? -1 :
                      (a.total_save_size > b.total_save_size) ? 1 : 0;
                break;
            case 3:
                cmp = (a.latest_mtime < b.latest_mtime) ? -1 :
                      (a.latest_mtime > b.latest_mtime) ? 1 : 0;
                break;
            case 4: {
                const auto* pa = a.primary_save();
                const auto* pb = b.primary_save();
                std::wstring sa = pa ? pa->path : L"";
                std::wstring sb = pb ? pb->path : L"";
                cmp = _wcsicmp(sa.c_str(), sb.c_str());
                break;
            }
        }
        if (cmp == 0) cmp = _wcsicmp(a.name.c_str(), b.name.c_str());
        return g_app.sortAsc ? (cmp < 0) : (cmp > 0);
    });

    g_app.hoverRow = -1;
    ListView_SetItemCountEx(g_app.hwndList, (int)g_app.filteredIndices.size(), LVSICF_NOINVALIDATEALL);
    InvalidateRect(g_app.hwndList, nullptr, TRUE);
    if (g_app.hwndHeader) InvalidateRect(g_app.hwndHeader, nullptr, TRUE);
    InvalidateRect(g_app.hwndMain, nullptr, FALSE);
}

const GameEntry* GetGameAtRow(int row) {
    if (row < 0 || row >= (int)g_app.filteredIndices.size()) return nullptr;
    return &g_app.allGames[g_app.filteredIndices[row]];
}

int GetSelectedRow() {
    return ListView_GetNextItem(g_app.hwndList, -1, LVNI_SELECTED);
}

void UpdateMenuCheckmarks() {
    if (!g_app.hMenu) return;
    CheckMenuItem(g_app.hMenu, IDM_VIEW_ALL_SAVES,
                  MF_BYCOMMAND | (g_app.filterMode == FilterMode::AllSaves ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_app.hMenu, IDM_VIEW_LEGIT_ONLY,
                  MF_BYCOMMAND | (g_app.filterMode == FilterMode::LegitOnly ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_app.hMenu, IDM_VIEW_CRACK_ONLY,
                  MF_BYCOMMAND | (g_app.filterMode == FilterMode::CrackOnly ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_app.hMenu, IDM_VIEW_UNINST_ONLY,
                  MF_BYCOMMAND | (g_app.filterMode == FilterMode::UninstalledOnly ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_app.hMenu, IDM_VIEW_SHOW_EMPTY,
                  MF_BYCOMMAND | (g_app.showEmptyGames ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(g_app.hMenu, IDM_VIEW_SINGLE_CLICK,
                  MF_BYCOMMAND | (g_app.singleClickOpen ? MF_CHECKED : MF_UNCHECKED));
}

// ---------------- Actions ----------------

void StartBackgroundScan();

void CopyTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!OpenClipboard(hwnd)) return;
    EmptyClipboard();
    size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem) {
        void* p = GlobalLock(hMem);
        if (p) {
            memcpy(p, text.c_str(), bytes);
            GlobalUnlock(hMem);
            SetClipboardData(CF_UNICODETEXT, hMem);
        }
    }
    CloseClipboard();
}

void TriggerOpenPrimarySave(int row, bool fromClickDebounce) {
    const GameEntry* g = GetGameAtRow(row);
    if (!g) return;
    ULONGLONG now = GetTickCount64();
    if (fromClickDebounce && row == g_app.lastOpenRow && (now - g_app.lastOpenTick) < 450) {
        return;
    }
    g_app.lastOpenRow = row;
    g_app.lastOpenTick = now;

    if (const auto* loc = g->primary_save()) {
        OpenSaveLocationInExplorer(*loc);
    } else if (!g->install_dir.empty()) {
        OpenFolderInExplorer(g->install_dir);
    } else {
        MessageBoxW(g_app.hwndMain, L"该游戏尚未检测到本地存档文件。", L"提示", MB_ICONINFORMATION);
    }
}

std::wstring MakeTimestampStr() {
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t buf[32];
    swprintf_s(buf, L"%04d%02d%02d_%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
    return buf;
}

void ActionQuickBackup(const GameEntry* g) {
    if (!g || !g->has_saves()) {
        MessageBoxW(g_app.hwndMain, L"该游戏没有可备份的存档。", L"提示", MB_ICONINFORMATION);
        return;
    }
    std::wstring dir = GetActiveBackupDir();
    std::wstring fname = SanitizeFilenameW(g->name) + L"_" + MakeTimestampStr() + L".zip";
    std::wstring fullZip = NormalizePathW(dir + L"\\" + fname);

    std::wstring err;
    if (BackupGameSavesToZip(*g, fullZip, err)) {
        ShowStatusNotice(L"已快速备份到: " + fullZip, 8000);
    } else {
        MessageBoxW(g_app.hwndMain, err.c_str(), L"快速备份失败", MB_ICONERROR);
    }
}

void ActionBackupZipAs(const GameEntry* g) {
    if (!g || !g->has_saves()) {
        MessageBoxW(g_app.hwndMain, L"该游戏没有可备份的存档。", L"提示", MB_ICONINFORMATION);
        return;
    }

    std::wstring cleanName = SanitizeFilenameW(g->name);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t fileBuf[MAX_PATH]{};
    swprintf_s(fileBuf, L"%s_save_%04d%02d%02d.zip", cleanName.c_str(), st.wYear, st.wMonth, st.wDay);

    std::wstring initDir = GetActiveBackupDir();
    EnsureDirectoryTreeW(initDir);

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwndMain;
    ofn.lpstrFilter = L"ZIP 压缩包 (*.zip)\0*.zip\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = initDir.c_str();
    ofn.lpstrDefExt = L"zip";
    ofn.lpstrTitle = L"另存为 ZIP 备份";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;

    if (!GetSaveFileNameW(&ofn)) return;

    std::wstring err;
    if (BackupGameSavesToZip(*g, fileBuf, err)) {
        ShowStatusNotice(L"备份成功: " + std::wstring(fileBuf), 8000);
        std::wstring msg = L"存档已成功备份到：\n" + std::wstring(fileBuf);
        MessageBoxW(g_app.hwndMain, msg.c_str(), L"备份成功", MB_ICONINFORMATION);
    } else {
        MessageBoxW(g_app.hwndMain, err.c_str(), L"备份失败", MB_ICONERROR);
    }
}

void ActionRestoreFromZip(const GameEntry* g) {
    if (!g || !g->has_saves()) {
        MessageBoxW(g_app.hwndMain, L"该游戏当前没有已知的存档目录，无法还原。", L"提示", MB_ICONINFORMATION);
        return;
    }

    std::wstring initDir = GetActiveBackupDir();
    wchar_t fileBuf[MAX_PATH]{};

    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwndMain;
    ofn.lpstrFilter = L"ZIP 存档备份 (*.zip)\0*.zip\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrInitialDir = PathExistsW(initDir) ? initDir.c_str() : nullptr;
    ofn.lpstrTitle = L"选择要还原的 ZIP 存档备份";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST;

    if (!GetOpenFileNameW(&ofn)) return;

    const auto* primary = g->primary_save();
    std::wstring confirmMsg = L"确定将以下备份还原到《" + g->name + L"》吗？\n\n"
                              L"备份文件：\n" + std::wstring(fileBuf) + L"\n\n"
                              L"目标位置：\n" + primary->path +
                              (g->saves.size() > 1 ? L"\n（以及该游戏的其他关联存档位置）" : L"") +
                              L"\n\n为防误操作，还原前会自动把当前存档先备份到：\n" + initDir;

    if (MessageBoxW(g_app.hwndMain, confirmMsg.c_str(), L"确认还原存档", MB_ICONQUESTION | MB_YESNO) != IDYES) {
        return;
    }

    // Safety pre-backup of current saves before overwriting
    std::wstring preBackupPath = NormalizePathW(
        initDir + L"\\" + SanitizeFilenameW(g->name) + L"_还原前自动备份_" + MakeTimestampStr() + L".zip");
    std::wstring preErr;
    bool preOk = BackupGameSavesToZip(*g, preBackupPath, preErr);

    int restoredCount = 0;
    std::wstring err;
    if (RestoreGameSavesFromZip(*g, fileBuf, restoredCount, err)) {
        wchar_t doneMsg[1024];
        swprintf_s(doneMsg,
            L"存档还原成功，共写入 %d 个文件。\n\n%s",
            restoredCount,
            preOk ? (L"原有存档已自动保护备份至：\n" + preBackupPath).c_str() : L"");
        MessageBoxW(g_app.hwndMain, doneMsg, L"还原成功", MB_ICONINFORMATION);
        StartBackgroundScan();
    } else {
        MessageBoxW(g_app.hwndMain, err.c_str(), L"还原失败", MB_ICONERROR);
    }
}

void ActionRecycleSaves(const GameEntry* g) {
    if (!g || !g->has_saves()) {
        MessageBoxW(g_app.hwndMain, L"该游戏没有可清理的存档。", L"提示", MB_ICONINFORMATION);
        return;
    }

    std::wstring pathList;
    for (size_t i = 0; i < g->saves.size() && i < 6; ++i) {
        pathList += L"• " + g->saves[i].path + L"\n";
    }
    if (g->saves.size() > 6) {
        pathList += L"• ... 共 " + std::to_wstring(g->saves.size()) + L" 处路径\n";
    }

    std::wstring msg = L"确定要将《" + g->name + L"》的以下存档移入 Windows 回收站吗？\n"
                       L"总计大小：" + FormatSizeW(g->total_save_size) + L"\n\n" +
                       pathList + L"\n（文件将安全移入系统回收站，随时可从回收站恢复）";

    if (MessageBoxW(g_app.hwndMain, msg.c_str(), L"清理存档到回收站", MB_ICONWARNING | MB_YESNO | MB_DEFBUTTON2) != IDYES) {
        return;
    }

    std::wstring err;
    if (RecycleGameSaves(g_app.hwndMain, *g, err)) {
        ShowStatusNotice(L"已将《" + g->name + L"》的存档安全移入回收站", 6000);
        StartBackgroundScan();
    } else {
        MessageBoxW(g_app.hwndMain, err.c_str(), L"清理失败", MB_ICONERROR);
    }
}

void ActionExportCsv() {
    wchar_t fileBuf[MAX_PATH] = L"savefinder_list.csv";
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_app.hwndMain;
    ofn.lpstrFilter = L"CSV 文件 (*.csv)\0*.csv\0所有文件 (*.*)\0*.*\0";
    ofn.lpstrFile = fileBuf;
    ofn.nMaxFile = MAX_PATH;
    ofn.lpstrDefExt = L"csv";
    ofn.lpstrTitle = L"导出游戏存档列表";
    ofn.Flags = OFN_OVERWRITEPROMPT | OFN_PATHMUSTEXIST;
    if (!GetSaveFileNameW(&ofn)) return;

    auto csvEsc = [](const std::wstring& s) {
        std::string u = WideToUtf8(s);
        std::string out = "\"";
        for (char c : u) {
            if (c == '"') out += "\"\"";
            else out.push_back(c);
        }
        out.push_back('"');
        return out;
    };

    HANDLE h = CreateFileW(fileBuf, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) {
        MessageBoxW(g_app.hwndMain, L"无法写入导出文件。", L"导出失败", MB_ICONERROR);
        return;
    }

    std::string content = "\xEF\xBB\xBF游戏名称,中文别名,来源,存档大小,修改日期,存档路径,安装目录\r\n";
    for (int idx : g_app.filteredIndices) {
        const auto& g = g_app.allGames[idx];
        const auto* p = g.primary_save();
        content += csvEsc(g.name) + "," + csvEsc(g.zh_alias) + "," + csvEsc(g.source) + "," +
                   csvEsc(FormatSizeW(g.total_save_size)) + "," + csvEsc(FormatDateW(g.latest_mtime)) + "," +
                   csvEsc(p ? p->path : L"") + "," + csvEsc(g.install_dir) + "\r\n";
    }
    DWORD w = 0;
    WriteFile(h, content.data(), (DWORD)content.size(), &w, nullptr);
    CloseHandle(h);
    MessageBoxW(g_app.hwndMain, L"列表已成功导出为 CSV（UTF-8）。", L"导出成功", MB_ICONINFORMATION);
}

void StartBackgroundScan() {
    if (g_app.scanning) return;
    g_app.scanning = true;
    InvalidateRect(g_app.hwndMain, nullptr, FALSE);

    ScanOptions opts;
    opts.custom_dirs = g_app.customDirs;
    opts.scan_fixed_drives_shallow = true;
    opts.include_games_without_saves = true;

    std::thread([opts]() {
        if (!g_app.dbLoaded) {
            g_app.dbLoaded = g_app.db.LoadFromEmbeddedResource(g_app.hInst, IDR_GAMESDB);
        }
        auto* res = new ScanResult(RunFullScan(g_app.db, opts));
        PostMessageW(g_app.hwndMain, WM_APP_SCAN_DONE, 0, reinterpret_cast<LPARAM>(res));
    }).detach();
}

std::wstring PickFolderDialog(const wchar_t* title) {
    std::wstring result;
    IFileDialog* pfd = nullptr;
    if (SUCCEEDED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&pfd)))) {
        DWORD dwOpts = 0;
        pfd->GetOptions(&dwOpts);
        pfd->SetOptions(dwOpts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM);
        pfd->SetTitle(title);
        if (SUCCEEDED(pfd->Show(g_app.hwndMain))) {
            IShellItem* psi = nullptr;
            if (SUCCEEDED(pfd->GetResult(&psi))) {
                PWSTR path = nullptr;
                if (SUCCEEDED(psi->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) {
                    result = NormalizePathW(path);
                    CoTaskMemFree(path);
                }
                psi->Release();
            }
        }
        pfd->Release();
    }
    return result;
}

void ActionAddCustomDir() {
    std::wstring dir = PickFolderDialog(L"选择游戏所在目录（支持学习版/绿色版游戏文件夹）");
    if (dir.empty()) return;
    for (const auto& d : g_app.customDirs) {
        if (_wcsicmp(d.c_str(), dir.c_str()) == 0) return;
    }
    g_app.customDirs.push_back(dir);
    SaveSettings();
    StartBackgroundScan();
}

void ActionSetBackupDir() {
    std::wstring dir = PickFolderDialog(L"选择快速备份默认保存目录");
    if (dir.empty()) return;
    g_app.backupDir = dir;
    SaveSettings();
    ShowStatusNotice(L"默认快速备份目录已改为: " + dir, 6000);
}

void ActionOpenBackupDir() {
    std::wstring dir = GetActiveBackupDir();
    EnsureDirectoryTreeW(dir);
    OpenFolderInExplorer(dir);
}

void ShowContextMenu(int row, POINT ptScreen) {
    const GameEntry* g = GetGameAtRow(row);
    if (!g) return;

    HMENU hPop = CreatePopupMenu();
    HMENU hAllSaves = nullptr;
    UINT disIfNoSave = g->has_saves() ? 0 : MF_GRAYED;

    AppendMenuW(hPop, MF_STRING | disIfNoSave, IDM_ACT_OPEN_SAVE, L"打开存档位置\tEnter");
    SetMenuDefaultItem(hPop, IDM_ACT_OPEN_SAVE, FALSE);

    if (g->saves.size() > 1) {
        hAllSaves = CreatePopupMenu();
        for (size_t i = 0; i < g->saves.size() && i < 32; ++i) {
            const auto& s = g->saves[i];
            std::wstring item = L"[" + s.tag + L" · " + FormatSizeW(s.size_bytes) + L"]  " + s.path;
            AppendMenuW(hAllSaves, MF_STRING, IDM_OPEN_SAVE_BASE + (UINT)i, item.c_str());
        }
        wchar_t subTitle[64];
        swprintf_s(subTitle, L"全部存档路径 (%zu 处)", g->saves.size());
        AppendMenuW(hPop, MF_POPUP, reinterpret_cast<UINT_PTR>(hAllSaves), subTitle);
    }

    AppendMenuW(hPop, MF_STRING | (!g->install_dir.empty() ? 0 : MF_GRAYED), IDM_ACT_OPEN_INSTALL, L"打开游戏安装目录");
    AppendMenuW(hPop, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hPop, MF_STRING | disIfNoSave, IDM_ACT_QUICK_BACKUP, L"一键快速备份");
    AppendMenuW(hPop, MF_STRING | disIfNoSave, IDM_ACT_BACKUP_ZIP, L"另存为 ZIP 备份...");
    AppendMenuW(hPop, MF_STRING | disIfNoSave, IDM_ACT_RESTORE_ZIP, L"从 ZIP 还原存档...");
    AppendMenuW(hPop, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hPop, MF_STRING | disIfNoSave, IDM_ACT_COPY_PATH, L"复制存档路径");
    AppendMenuW(hPop, MF_STRING | disIfNoSave, IDM_ACT_RECYCLE_SAVES, L"清理存档 (移入回收站)...");
    AppendMenuW(hPop, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hPop, MF_STRING, IDM_ACT_PCGW, L"在 PCGamingWiki 查看存档说明");
    AppendMenuW(hPop, MF_STRING, IDM_FILE_RESCAN, L"重新扫描 (F5)");

    TrackPopupMenu(hPop, TPM_LEFTALIGN | TPM_TOPALIGN | TPM_RIGHTBUTTON, ptScreen.x, ptScreen.y, 0, g_app.hwndMain, nullptr);
    DestroyMenu(hPop);
}

// ---------------- Custom Drawing (Geek Uninstaller Dark Look) ----------------

void PaintDarkHeader(HWND hwndHdr, HDC hdc) {
    RECT rcHdr{};
    GetClientRect(hwndHdr, &rcHdr);

    HBRUSH brBg = CreateSolidBrush(DarkTheme::kBgHeader);
    FillRect(hdc, &rcHdr, brBg);
    DeleteObject(brBg);

    HPEN penBorder = CreatePen(PS_SOLID, 1, DarkTheme::kBorder);
    HPEN oldPen = (HPEN)SelectObject(hdc, penBorder);
    HFONT oldFont = (HFONT)SelectObject(hdc, g_app.hFontMain);
    SetBkMode(hdc, TRANSPARENT);
    SetTextColor(hdc, DarkTheme::kTextPrimary);

    int count = Header_GetItemCount(hwndHdr);
    for (int i = 0; i < count; ++i) {
        RECT rcItem{};
        Header_GetItemRect(hwndHdr, i, &rcItem);

        wchar_t text[128]{};
        HDITEMW hdi{};
        hdi.mask = HDI_TEXT | HDI_FORMAT;
        hdi.pszText = text;
        hdi.cchTextMax = _countof(text) - 1;
        Header_GetItem(hwndHdr, i, &hdi);

        std::wstring label = text;
        if (i == g_app.sortCol) {
            label += g_app.sortAsc ? L"  ▾" : L"  ▴";
        }

        RECT rcTxt = rcItem;
        rcTxt.left += ScaleDpi(8);
        rcTxt.right -= ScaleDpi(8);
        UINT align = (i == 2 || i == 3) ? DT_RIGHT : DT_LEFT;
        DrawTextW(hdc, label.c_str(), -1, &rcTxt, align | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);

        MoveToEx(hdc, rcItem.right - 1, rcItem.top + 3, nullptr);
        LineTo(hdc, rcItem.right - 1, rcItem.bottom - 3);
    }

    MoveToEx(hdc, rcHdr.left, rcHdr.bottom - 1, nullptr);
    LineTo(hdc, rcHdr.right, rcHdr.bottom - 1);

    SelectObject(hdc, oldFont);
    SelectObject(hdc, oldPen);
    DeleteObject(penBorder);
}

LRESULT CALLBACK HeaderSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_ERASEBKGND) return 1;
    if (msg == WM_PAINT) {
        PAINTSTRUCT ps{};
        HDC hdc = BeginPaint(hwnd, &ps);
        PaintDarkHeader(hwnd, hdc);
        EndPaint(hwnd, &ps);
        return 0;
    }
    return CallWindowProcW(g_app.origHeaderProc, hwnd, msg, wParam, lParam);
}

void DrawListViewRow(NMLVCUSTOMDRAW* cd) {
    int row = (int)cd->nmcd.dwItemSpec;
    const GameEntry* g = GetGameAtRow(row);
    if (!g) return;

    HDC hdc = cd->nmcd.hdc;
    RECT rcRow{};
    ListView_GetItemRect(g_app.hwndList, row, &rcRow, LVIR_BOUNDS);

    bool selected = (ListView_GetItemState(g_app.hwndList, row, LVIS_SELECTED) & LVIS_SELECTED) != 0;
    bool hovered = (!selected && row == g_app.hoverRow);

    COLORREF bg = selected ? DarkTheme::kBgSelected :
                  hovered  ? DarkTheme::kBgHover :
                  ((row & 1) ? DarkTheme::kBgAlt : DarkTheme::kBgMain);

    HBRUSH br = CreateSolidBrush(bg);
    FillRect(hdc, &rcRow, br);
    DeleteObject(br);

    SetBkMode(hdc, TRANSPARENT);
    HFONT oldFont = (HFONT)SelectObject(hdc, g_app.hFontMain);

    int colCount = Header_GetItemCount(g_app.hwndHeader);
    int iconSz = ScaleDpi(16);

    for (int col = 0; col < colCount; ++col) {
        RECT rcSub{};
        ListView_GetSubItemRect(g_app.hwndList, row, col, LVIR_BOUNDS, &rcSub);
        if (col == 0) {
            rcSub.right = rcSub.left + ListView_GetColumnWidth(g_app.hwndList, 0);
        }

        RECT rcTxt = rcSub;
        rcTxt.left += ScaleDpi(8);
        rcTxt.right -= ScaleDpi(8);
        if (rcTxt.right <= rcTxt.left) continue;

        if (col == 0) {
            int iy = rcSub.top + ((rcSub.bottom - rcSub.top) - iconSz) / 2;
            int ix = rcSub.left + ScaleDpi(8);
            if (g_app.hImgList && g->icon_index >= 0) {
                ImageList_DrawEx(g_app.hImgList, g->icon_index, hdc, ix, iy, iconSz, iconSz,
                                 CLR_NONE, CLR_NONE, ILD_TRANSPARENT);
            }
            rcTxt.left = ix + iconSz + ScaleDpi(8);

            SetTextColor(hdc, selected ? DarkTheme::kTextSelected : DarkTheme::kTextPrimary);
            RECT rcMeasure = rcTxt;
            DrawTextW(hdc, g->name.c_str(), -1, &rcMeasure, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_CALCRECT | DT_NOPREFIX);
            DrawTextW(hdc, g->name.c_str(), -1, &rcTxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);

            std::wstring suffix;
            if (!g->zh_alias.empty()) {
                size_t sp = g->zh_alias.find(L' ');
                std::wstring firstZh = (sp == std::wstring::npos) ? g->zh_alias : g->zh_alias.substr(0, sp);
                suffix += L"  (" + firstZh + L")";
            }
            if (g->saves.size() > 1) {
                wchar_t b[32];
                swprintf_s(b, L"  [%zu处]", g->saves.size());
                suffix += b;
            }
            if (!suffix.empty() && rcMeasure.right + ScaleDpi(4) < rcTxt.right) {
                RECT rcSuf = rcTxt;
                rcSuf.left = rcMeasure.right;
                SetTextColor(hdc, selected ? DarkTheme::kTextSelMuted : DarkTheme::kTextMuted);
                DrawTextW(hdc, suffix.c_str(), -1, &rcSuf, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
            }
        } else if (col == 1) {
            COLORREF c = selected ? DarkTheme::kTextSelected :
                         (g->is_cracked ? DarkTheme::kTextCracked : DarkTheme::kTextMuted);
            SetTextColor(hdc, c);
            DrawTextW(hdc, g->source.c_str(), -1, &rcTxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS | DT_NOPREFIX);
        } else if (col == 2) {
            SetTextColor(hdc, selected ? DarkTheme::kTextSelected : DarkTheme::kTextPrimary);
            std::wstring sz = FormatSizeW(g->total_save_size);
            DrawTextW(hdc, sz.c_str(), -1, &rcTxt, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else if (col == 3) {
            SetTextColor(hdc, selected ? DarkTheme::kTextSelected : DarkTheme::kTextMuted);
            std::wstring dt = FormatDateW(g->latest_mtime);
            DrawTextW(hdc, dt.c_str(), -1, &rcTxt, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);
        } else if (col == 4) {
            SetTextColor(hdc, selected ? DarkTheme::kTextSelMuted : DarkTheme::kTextMuted);
            const auto* ps = g->primary_save();
            std::wstring ptxt = ps ? ps->path : (g->install_dir.empty() ? L"未检测到本地存档" : L"(未建档) " + g->install_dir);
            DrawTextW(hdc, ptxt.c_str(), -1, &rcTxt, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);
        }
    }

    SelectObject(hdc, oldFont);
}

// ---------------- Subclassed Controls ----------------

LRESULT CALLBACK ListViewSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_MOUSEMOVE: {
            LVHITTESTINFO hti{};
            hti.pt.x = (short)LOWORD(lParam);
            hti.pt.y = (short)HIWORD(lParam);
            int row = ListView_HitTest(hwnd, &hti);
            if (row != g_app.hoverRow) {
                int oldHover = g_app.hoverRow;
                g_app.hoverRow = row;
                if (oldHover >= 0) ListView_RedrawItems(hwnd, oldHover, oldHover);
                if (row >= 0) ListView_RedrawItems(hwnd, row, row);
                InvalidateRect(g_app.hwndMain, nullptr, FALSE);
            }
            TRACKMOUSEEVENT tme{ sizeof(tme), TME_LEAVE, hwnd, 0 };
            TrackMouseEvent(&tme);
            break;
        }
        case WM_MOUSELEAVE: {
            if (g_app.hoverRow >= 0) {
                int oldHover = g_app.hoverRow;
                g_app.hoverRow = -1;
                ListView_RedrawItems(hwnd, oldHover, oldHover);
                InvalidateRect(g_app.hwndMain, nullptr, FALSE);
            }
            break;
        }
        case WM_CHAR: {
            if (wParam >= 32 && !(GetKeyState(VK_CONTROL) & 0x8000)) {
                SetFocus(g_app.hwndSearch);
                int len = GetWindowTextLengthW(g_app.hwndSearch);
                SendMessageW(g_app.hwndSearch, EM_SETSEL, len, len);
                SendMessageW(g_app.hwndSearch, WM_CHAR, wParam, lParam);
                return 0;
            }
            break;
        }
        case WM_KEYDOWN: {
            if (wParam == VK_RETURN) {
                int sel = GetSelectedRow();
                if (sel >= 0) TriggerOpenPrimarySave(sel, false);
                return 0;
            }
            if (wParam == VK_F5) {
                StartBackgroundScan();
                return 0;
            }
            if (wParam == 'F' && (GetKeyState(VK_CONTROL) & 0x8000)) {
                SetFocus(g_app.hwndSearch);
                SendMessageW(g_app.hwndSearch, EM_SETSEL, 0, -1);
                return 0;
            }
            break;
        }
    }
    return CallWindowProcW(g_app.origListProc, hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK SearchEditSubclassProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_KEYDOWN) {
        if (wParam == VK_ESCAPE) {
            if (GetWindowTextLengthW(hwnd) > 0) {
                SetWindowTextW(hwnd, L"");
            } else {
                SetFocus(g_app.hwndList);
            }
            return 0;
        }
        if (wParam == VK_DOWN || wParam == VK_UP) {
            SetFocus(g_app.hwndList);
            SendMessageW(g_app.hwndList, WM_KEYDOWN, wParam, lParam);
            return 0;
        }
        if (wParam == VK_RETURN) {
            if (!g_app.filteredIndices.empty()) {
                int sel = GetSelectedRow();
                if (sel < 0) sel = 0;
                TriggerOpenPrimarySave(sel, false);
            }
            return 0;
        }
    }
    LRESULT res = CallWindowProcW(g_app.origSearchProc, hwnd, msg, wParam, lParam);

    if (msg == WM_PAINT && GetWindowTextLengthW(hwnd) == 0 && GetFocus() != hwnd) {
        HDC hdc = GetDC(hwnd);
        if (hdc) {
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HFONT oldFont = (HFONT)SelectObject(hdc, g_app.hFontMain);
            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, DarkTheme::kTextMuted);
            DrawTextW(hdc, L"输入即可查找游戏（支持中英文名 / Steam AppID）", -1, &rc,
                      DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            SelectObject(hdc, oldFont);
            ReleaseDC(hwnd, hdc);
        }
    }
    return res;
}

// ---------------- Layout & Status Bar Painting ----------------

void LayoutChildren(HWND hwnd) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;

    int sh = g_app.searchHeight;
    int st = g_app.statusHeight;
    int listH = std::max(0, h - sh - st - 2);

    MoveWindow(g_app.hwndList, 0, 0, w, listH, TRUE);
    MoveWindow(g_app.hwndSearch, ScaleDpi(8), listH + 4, std::max(0, w - ScaleDpi(16)), sh - 6, TRUE);

    if (g_app.hwndList) {
        int fixed = 0;
        for (int i = 0; i < 4; ++i) fixed += ListView_GetColumnWidth(g_app.hwndList, i);
        int scrollW = GetSystemMetrics(SM_CXVSCROLL) + ScaleDpi(4);
        int remain = std::max(ScaleDpi(140), w - fixed - scrollW);
        ListView_SetColumnWidth(g_app.hwndList, 4, remain);
    }
}

void PaintBottomBars(HWND hwnd, HDC hdc) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    int w = rc.right - rc.left;
    int h = rc.bottom - rc.top;
    int sh = g_app.searchHeight;
    int st = g_app.statusHeight;
    int listH = std::max(0, h - sh - st - 2);

    RECT rcSearchBar{ 0, listH, w, listH + sh + 1 };
    FillRect(hdc, &rcSearchBar, g_app.hBrushSearch);

    RECT rcStatus{ 0, listH + sh + 1, w, h };
    HBRUSH brStatus = CreateSolidBrush(DarkTheme::kBgStatus);
    FillRect(hdc, &rcStatus, brStatus);
    DeleteObject(brStatus);

    HPEN pen = CreatePen(PS_SOLID, 1, DarkTheme::kBorder);
    HPEN oldPen = (HPEN)SelectObject(hdc, pen);
    MoveToEx(hdc, 0, listH, nullptr);
    LineTo(hdc, w, listH);
    MoveToEx(hdc, 0, listH + sh + 1, nullptr);
    LineTo(hdc, w, listH + sh + 1);
    SelectObject(hdc, oldPen);
    DeleteObject(pen);

    SetBkMode(hdc, TRANSPARENT);
    HFONT oldFont = (HFONT)SelectObject(hdc, g_app.hFontSmall);

    bool hasNotice = (!g_app.statusNotice.empty() && GetTickCount64() < g_app.statusNoticeUntil);
    std::wstring leftText;
    if (g_app.scanning) {
        leftText = L"正在扫描本机正版与学习版游戏存档...";
    } else if (hasNotice) {
        leftText = g_app.statusNotice;
    } else {
        uint64_t visBytes = 0;
        for (int idx : g_app.filteredIndices) visBytes += g_app.allGames[idx].total_save_size;
        wchar_t buf[160];
        swprintf_s(buf, L"共 %zu 个游戏，存档总大小 %s", g_app.filteredIndices.size(), FormatSizeW(visBytes).c_str());
        leftText = buf;

        int previewRow = (g_app.hoverRow >= 0) ? g_app.hoverRow : GetSelectedRow();
        if (const auto* g = GetGameAtRow(previewRow)) {
            if (const auto* ps = g->primary_save()) {
                leftText += L"    |    " + ps->path;
            }
        }
    }

    std::wstring rightText;
    if (!g_app.scanning) {
        wchar_t rbuf[128];
        swprintf_s(rbuf, L"%s  |  规则库 %zu 款  |  %u ms",
                   g_app.singleClickOpen ? L"单击打开" : L"双击打开",
                   g_app.db.games.size(),
                   g_app.lastScanMs);
        rightText = rbuf;
    }

    RECT rcRight = rcStatus;
    rcRight.right -= ScaleDpi(10);
    rcRight.left = rcRight.right - ScaleDpi(320);
    SetTextColor(hdc, DarkTheme::kTextMuted);
    DrawTextW(hdc, rightText.c_str(), -1, &rcRight, DT_RIGHT | DT_VCENTER | DT_SINGLELINE | DT_NOPREFIX);

    RECT rcLeft = rcStatus;
    rcLeft.left += ScaleDpi(10);
    rcLeft.right = rcRight.left - ScaleDpi(10);
    SetTextColor(hdc, hasNotice ? DarkTheme::kTextCracked : DarkTheme::kTextPrimary);
    DrawTextW(hdc, leftText.c_str(), -1, &rcLeft, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_PATH_ELLIPSIS | DT_NOPREFIX);

    SelectObject(hdc, oldFont);
}

// ---------------- Menu & Window Creation ----------------

HMENU CreateMainMenu() {
    HMENU hBar = CreateMenu();

    HMENU hFile = CreatePopupMenu();
    AppendMenuW(hFile, MF_STRING, IDM_FILE_RESCAN, L"重新扫描\tF5");
    AppendMenuW(hFile, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hFile, MF_STRING, IDM_FILE_ADD_DIR, L"添加自定义游戏目录...");
    AppendMenuW(hFile, MF_STRING, IDM_FILE_CLEAR_DIRS, L"清空自定义游戏目录");
    AppendMenuW(hFile, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hFile, MF_STRING, IDM_FILE_OPEN_BACKUPDIR, L"打开快速备份目录");
    AppendMenuW(hFile, MF_STRING, IDM_FILE_SET_BACKUPDIR, L"设置默认快速备份目录...");
    AppendMenuW(hFile, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hFile, MF_STRING, IDM_FILE_EXPORT_CSV, L"导出列表为 CSV...");
    AppendMenuW(hFile, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hFile, MF_STRING, IDM_FILE_EXIT, L"退出\tAlt+F4");

    HMENU hAct = CreatePopupMenu();
    AppendMenuW(hAct, MF_STRING, IDM_ACT_OPEN_SAVE, L"打开存档位置\tEnter");
    AppendMenuW(hAct, MF_STRING, IDM_ACT_OPEN_INSTALL, L"打开游戏安装目录");
    AppendMenuW(hAct, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hAct, MF_STRING, IDM_ACT_QUICK_BACKUP, L"一键快速备份");
    AppendMenuW(hAct, MF_STRING, IDM_ACT_BACKUP_ZIP, L"另存为 ZIP 备份...");
    AppendMenuW(hAct, MF_STRING, IDM_ACT_RESTORE_ZIP, L"从 ZIP 还原存档...");
    AppendMenuW(hAct, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hAct, MF_STRING, IDM_ACT_COPY_PATH, L"复制存档路径");
    AppendMenuW(hAct, MF_STRING, IDM_ACT_RECYCLE_SAVES, L"清理存档 (移入回收站)...");
    AppendMenuW(hAct, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hAct, MF_STRING, IDM_ACT_PCGW, L"在 PCGamingWiki 查看");

    HMENU hView = CreatePopupMenu();
    AppendMenuW(hView, MF_STRING, IDM_VIEW_ALL_SAVES, L"显示全部游戏");
    AppendMenuW(hView, MF_STRING, IDM_VIEW_LEGIT_ONLY, L"仅显示正版平台游戏");
    AppendMenuW(hView, MF_STRING, IDM_VIEW_CRACK_ONLY, L"仅显示学习版游戏");
    AppendMenuW(hView, MF_STRING, IDM_VIEW_UNINST_ONLY, L"仅显示残留存档");
    AppendMenuW(hView, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hView, MF_STRING, IDM_VIEW_SHOW_EMPTY, L"包含暂未建档的已安装游戏");
    AppendMenuW(hView, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(hView, MF_STRING, IDM_VIEW_SINGLE_CLICK, L"单击直接打开存档位置");

    HMENU hHelp = CreatePopupMenu();
    AppendMenuW(hHelp, MF_STRING, IDM_HELP_ABOUT, L"关于 SaveFinder");

    AppendMenuW(hBar, MF_POPUP, reinterpret_cast<UINT_PTR>(hFile), L"文件(&F)");
    AppendMenuW(hBar, MF_POPUP, reinterpret_cast<UINT_PTR>(hAct), L"操作(&A)");
    AppendMenuW(hBar, MF_POPUP, reinterpret_cast<UINT_PTR>(hView), L"查看(&V)");
    AppendMenuW(hBar, MF_POPUP, reinterpret_cast<UINT_PTR>(hHelp), L"帮助(&H)");
    return hBar;
}

void InitFonts() {
    if (g_app.hFontMain) DeleteObject(g_app.hFontMain);
    if (g_app.hFontBold) DeleteObject(g_app.hFontBold);
    if (g_app.hFontSmall) DeleteObject(g_app.hFontSmall);

    g_app.hFontMain = CreateFontW(-ScaleDpi(13), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_app.hFontBold = CreateFontW(-ScaleDpi(13), 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                                  DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                  CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
    g_app.hFontSmall = CreateFontW(-ScaleDpi(12), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                                   DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                                   CLEARTYPE_QUALITY, DEFAULT_PITCH | FF_DONTCARE, L"Microsoft YaHei UI");
}

LRESULT CALLBACK MainWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    LRESULT uahRes = 0;
    if (DarkTheme::HandleDarkMenuBarMessage(hwnd, msg, wParam, lParam, uahRes)) {
        return uahRes;
    }

    switch (msg) {
        case WM_CREATE: {
            g_app.hwndMain = hwnd;
            g_app.dpi = GetDpiForWindow(hwnd);
            g_app.searchHeight = ScaleDpi(28);
            g_app.statusHeight = ScaleDpi(26);
            g_app.hBrushBg = CreateSolidBrush(DarkTheme::kBgMain);
            g_app.hBrushSearch = CreateSolidBrush(DarkTheme::kBgSearch);

            DarkTheme::ApplyDarkTitleBar(hwnd);
            InitFonts();

            g_app.hwndList = CreateWindowExW(
                0, WC_LISTVIEWW, L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | LVS_REPORT | LVS_SINGLESEL | LVS_SHOWSELALWAYS | LVS_OWNERDATA,
                0, 0, 100, 100, hwnd, reinterpret_cast<HMENU>(IDC_LISTVIEW), g_app.hInst, nullptr);

            ListView_SetExtendedListViewStyle(
                g_app.hwndList,
                LVS_EX_DOUBLEBUFFER | LVS_EX_FULLROWSELECT);
            ListView_SetBkColor(g_app.hwndList, DarkTheme::kBgMain);
            ListView_SetTextBkColor(g_app.hwndList, DarkTheme::kBgMain);
            ListView_SetTextColor(g_app.hwndList, DarkTheme::kTextPrimary);
            DarkTheme::ApplyDarkControlTheme(g_app.hwndList, L"DarkMode_Explorer");

            SendMessageW(g_app.hwndList, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.hFontMain), FALSE);

            struct ColDef { const wchar_t* title; int width; int fmt; };
            const ColDef cols[] = {
                { L"游戏名称", 300, LVCFMT_LEFT },
                { L"来源",     115, LVCFMT_LEFT },
                { L"存档大小",  92, LVCFMT_RIGHT },
                { L"修改日期", 128, LVCFMT_RIGHT },
                { L"存档位置", 260, LVCFMT_LEFT },
            };
            for (int i = 0; i < 5; ++i) {
                LVCOLUMNW c{};
                c.mask = LVCF_TEXT | LVCF_WIDTH | LVCF_FMT;
                c.pszText = const_cast<wchar_t*>(cols[i].title);
                c.cx = ScaleDpi(cols[i].width);
                c.fmt = cols[i].fmt;
                ListView_InsertColumn(g_app.hwndList, i, &c);
            }

            g_app.origListProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(g_app.hwndList, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(ListViewSubclassProc)));

            g_app.hwndHeader = ListView_GetHeader(g_app.hwndList);
            if (g_app.hwndHeader) {
                g_app.origHeaderProc = reinterpret_cast<WNDPROC>(
                    SetWindowLongPtrW(g_app.hwndHeader, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(HeaderSubclassProc)));
            }

            g_app.hwndSearch = CreateWindowExW(
                0, L"EDIT", L"",
                WS_CHILD | WS_VISIBLE | WS_TABSTOP | ES_AUTOHSCROLL,
                0, 0, 100, 22, hwnd, reinterpret_cast<HMENU>(IDC_SEARCH_EDIT), g_app.hInst, nullptr);
            SendMessageW(g_app.hwndSearch, WM_SETFONT, reinterpret_cast<WPARAM>(g_app.hFontMain), FALSE);
            g_app.origSearchProc = reinterpret_cast<WNDPROC>(
                SetWindowLongPtrW(g_app.hwndSearch, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(SearchEditSubclassProc)));

            UpdateMenuCheckmarks();
            LayoutChildren(hwnd);
            StartBackgroundScan();
            return 0;
        }

        case WM_NCPAINT:
        case WM_NCACTIVATE: {
            LRESULT lr = DefWindowProcW(hwnd, msg, wParam, lParam);
            DarkTheme::PaintDarkMenuBarBottomLine(hwnd);
            return lr;
        }

        case WM_SIZE:
            LayoutChildren(hwnd);
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;

        case WM_CLOSE:
            SaveSettings();
            DestroyWindow(hwnd);
            return 0;

        case WM_ERASEBKGND:
            return 1;

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            PaintBottomBars(hwnd, hdc);
            EndPaint(hwnd, &ps);
            return 0;
        }

        case WM_CTLCOLOREDIT: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            SetTextColor(hdc, DarkTheme::kTextPrimary);
            SetBkColor(hdc, DarkTheme::kBgSearch);
            return reinterpret_cast<LRESULT>(g_app.hBrushSearch);
        }

        case WM_APP_SCAN_DONE: {
            std::unique_ptr<ScanResult> res(reinterpret_cast<ScanResult*>(lParam));
            g_app.scanning = false;
            if (res) {
                g_app.allGames = std::move(res->games);
                g_app.totalScanBytes = res->total_save_bytes;
                g_app.lastScanMs = res->elapsed_ms;
                RebuildIcons();
                ApplyFilterAndSort();
            }
            return 0;
        }

        case WM_COMMAND: {
            int id = LOWORD(wParam);
            int code = HIWORD(wParam);

            if (id == IDC_SEARCH_EDIT && code == EN_CHANGE) {
                int len = GetWindowTextLengthW(g_app.hwndSearch);
                std::wstring buf(len, L'\0');
                if (len > 0) GetWindowTextW(g_app.hwndSearch, buf.data(), len + 1);
                g_app.searchText = std::move(buf);
                ApplyFilterAndSort();
                return 0;
            }
            if (id == IDC_SEARCH_EDIT && (code == EN_SETFOCUS || code == EN_KILLFOCUS)) {
                InvalidateRect(g_app.hwndSearch, nullptr, TRUE);
                return 0;
            }

            if (id >= IDM_OPEN_SAVE_BASE && id < IDM_OPEN_SAVE_MAX) {
                int idx = id - IDM_OPEN_SAVE_BASE;
                if (const auto* g = GetGameAtRow(GetSelectedRow())) {
                    if (idx >= 0 && idx < (int)g->saves.size()) {
                        OpenSaveLocationInExplorer(g->saves[idx]);
                    }
                }
                return 0;
            }

            switch (id) {
                case IDM_FILE_RESCAN:
                    StartBackgroundScan();
                    break;
                case IDM_FILE_ADD_DIR:
                    ActionAddCustomDir();
                    break;
                case IDM_FILE_CLEAR_DIRS:
                    if (!g_app.customDirs.empty()) {
                        g_app.customDirs.clear();
                        SaveSettings();
                        StartBackgroundScan();
                    }
                    break;
                case IDM_FILE_OPEN_BACKUPDIR:
                    ActionOpenBackupDir();
                    break;
                case IDM_FILE_SET_BACKUPDIR:
                    ActionSetBackupDir();
                    break;
                case IDM_FILE_EXPORT_CSV:
                    ActionExportCsv();
                    break;
                case IDM_FILE_EXIT:
                    PostMessageW(hwnd, WM_CLOSE, 0, 0);
                    break;

                case IDM_ACT_OPEN_SAVE:
                    if (int sel = GetSelectedRow(); sel >= 0) TriggerOpenPrimarySave(sel, false);
                    break;
                case IDM_ACT_OPEN_INSTALL:
                    if (const auto* g = GetGameAtRow(GetSelectedRow())) {
                        if (!g->install_dir.empty()) OpenFolderInExplorer(g->install_dir);
                    }
                    break;
                case IDM_ACT_COPY_PATH:
                    if (const auto* g = GetGameAtRow(GetSelectedRow())) {
                        if (const auto* ps = g->primary_save()) {
                            CopyTextToClipboard(hwnd, ps->path);
                            ShowStatusNotice(L"已复制路径: " + ps->path, 4000);
                        }
                    }
                    break;
                case IDM_ACT_QUICK_BACKUP:
                    ActionQuickBackup(GetGameAtRow(GetSelectedRow()));
                    break;
                case IDM_ACT_BACKUP_ZIP:
                    ActionBackupZipAs(GetGameAtRow(GetSelectedRow()));
                    break;
                case IDM_ACT_RESTORE_ZIP:
                    ActionRestoreFromZip(GetGameAtRow(GetSelectedRow()));
                    break;
                case IDM_ACT_RECYCLE_SAVES:
                    ActionRecycleSaves(GetGameAtRow(GetSelectedRow()));
                    break;
                case IDM_ACT_PCGW:
                    if (const auto* g = GetGameAtRow(GetSelectedRow())) {
                        std::wstring url = L"https://www.pcgamingwiki.com/w/index.php?search=" + g->name;
                        ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
                    }
                    break;

                case IDM_VIEW_ALL_SAVES:
                    g_app.filterMode = FilterMode::AllSaves;
                    UpdateMenuCheckmarks();
                    ApplyFilterAndSort();
                    break;
                case IDM_VIEW_LEGIT_ONLY:
                    g_app.filterMode = FilterMode::LegitOnly;
                    UpdateMenuCheckmarks();
                    ApplyFilterAndSort();
                    break;
                case IDM_VIEW_CRACK_ONLY:
                    g_app.filterMode = FilterMode::CrackOnly;
                    UpdateMenuCheckmarks();
                    ApplyFilterAndSort();
                    break;
                case IDM_VIEW_UNINST_ONLY:
                    g_app.filterMode = FilterMode::UninstalledOnly;
                    UpdateMenuCheckmarks();
                    ApplyFilterAndSort();
                    break;
                case IDM_VIEW_SHOW_EMPTY:
                    g_app.showEmptyGames = !g_app.showEmptyGames;
                    SaveSettings();
                    UpdateMenuCheckmarks();
                    ApplyFilterAndSort();
                    break;
                case IDM_VIEW_SINGLE_CLICK:
                    g_app.singleClickOpen = !g_app.singleClickOpen;
                    SaveSettings();
                    UpdateMenuCheckmarks();
                    InvalidateRect(hwnd, nullptr, FALSE);
                    break;

                case IDM_HELP_ABOUT: {
                    wchar_t msg[768];
                    swprintf_s(msg,
                        L"SaveFinder 1.1\n\n"
                        L"轻量化单文件 Windows 游戏存档查找工具\n"
                        L"• 内置 %zu 款 PC 游戏存档规则（基于 Ludusavi / PCGamingWiki）\n"
                        L"• 支持 Steam / Epic / GOG / 注册表 正版平台检测\n"
                        L"• 支持学习版（常见破解模拟器与绿色版）及已卸载残留存档反查\n"
                        L"• 支持中英文名即时搜索、点击直达资源管理器\n"
                        L"• 右键支持一键快速备份、另存为 ZIP、从 ZIP 安全还原、清理存档到回收站\n\n"
                        L"当前默认快速备份目录：\n%s",
                        g_app.db.games.size(),
                        GetActiveBackupDir().c_str());
                    MessageBoxW(hwnd, msg, L"关于 SaveFinder", MB_ICONINFORMATION);
                    break;
                }
            }
            return 0;
        }

        case WM_NOTIFY: {
            auto* hdr = reinterpret_cast<NMHDR*>(lParam);
            if (hdr->hwndFrom == g_app.hwndList) {
                switch (hdr->code) {
                    case NM_CUSTOMDRAW: {
                        auto* cd = reinterpret_cast<NMLVCUSTOMDRAW*>(lParam);
                        if (cd->nmcd.dwDrawStage == CDDS_PREPAINT) return CDRF_NOTIFYITEMDRAW;
                        if (cd->nmcd.dwDrawStage == CDDS_ITEMPREPAINT) {
                            DrawListViewRow(cd);
                            return CDRF_SKIPDEFAULT;
                        }
                        return CDRF_DODEFAULT;
                    }
                    case LVN_GETDISPINFOW: {
                        auto* di = reinterpret_cast<NMLVDISPINFOW*>(lParam);
                        if (const auto* g = GetGameAtRow(di->item.iItem)) {
                            if (di->item.mask & LVIF_TEXT) {
                                wcsncpy_s(di->item.pszText, di->item.cchTextMax, g->name.c_str(), _TRUNCATE);
                            }
                            if (di->item.mask & LVIF_IMAGE) {
                                di->item.iImage = g->icon_index;
                            }
                        }
                        return 0;
                    }
                    case LVN_COLUMNCLICK: {
                        auto* lv = reinterpret_cast<NMLISTVIEW*>(lParam);
                        if (lv->iSubItem == g_app.sortCol) {
                            g_app.sortAsc = !g_app.sortAsc;
                        } else {
                            g_app.sortCol = lv->iSubItem;
                            g_app.sortAsc = (lv->iSubItem == 0 || lv->iSubItem == 1 || lv->iSubItem == 4);
                        }
                        ApplyFilterAndSort();
                        return 0;
                    }
                    case LVN_ITEMCHANGED:
                        InvalidateRect(hwnd, nullptr, FALSE);
                        return 0;
                    case NM_CLICK: {
                        auto* ia = reinterpret_cast<NMITEMACTIVATE*>(lParam);
                        if (ia->iItem >= 0 && g_app.singleClickOpen) {
                            TriggerOpenPrimarySave(ia->iItem, true);
                        }
                        return 0;
                    }
                    case NM_DBLCLK: {
                        auto* ia = reinterpret_cast<NMITEMACTIVATE*>(lParam);
                        if (ia->iItem >= 0) {
                            TriggerOpenPrimarySave(ia->iItem, true);
                        }
                        return 0;
                    }
                    case NM_RCLICK: {
                        auto* ia = reinterpret_cast<NMITEMACTIVATE*>(lParam);
                        if (ia->iItem >= 0) {
                            ListView_SetItemState(g_app.hwndList, ia->iItem, LVIS_SELECTED | LVIS_FOCUSED, LVIS_SELECTED | LVIS_FOCUSED);
                            POINT pt{};
                            GetCursorPos(&pt);
                            ShowContextMenu(ia->iItem, pt);
                        }
                        return 0;
                    }
                }
            }
            break;
        }

        case WM_DESTROY:
            if (g_app.hImgList) ImageList_Destroy(g_app.hImgList);
            if (g_app.hFontMain) DeleteObject(g_app.hFontMain);
            if (g_app.hFontBold) DeleteObject(g_app.hFontBold);
            if (g_app.hFontSmall) DeleteObject(g_app.hFontSmall);
            if (g_app.hBrushBg) DeleteObject(g_app.hBrushBg);
            if (g_app.hBrushSearch) DeleteObject(g_app.hBrushSearch);
            PostQuitMessage(0);
            return 0;
    }

    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

// Headless CLI verification mode (`SaveFinder.exe --dump=<out.txt>`)
int RunCliDump(HINSTANCE hInst, const wchar_t* arg) {
    FILE* fOut = nullptr;
    const wchar_t* eq = wcschr(arg, L'=');
    if (eq && eq[1]) {
        std::wstring outPath = eq + 1;
        if (outPath.size() >= 2 && outPath.front() == L'"' && outPath.back() == L'"') {
            outPath = outPath.substr(1, outPath.size() - 2);
        }
        _wfopen_s(&fOut, outPath.c_str(), L"wb");
    } else {
        AttachConsole(ATTACH_PARENT_PROCESS);
        freopen_s(&fOut, "CONOUT$", "w", stdout);
        fOut = stdout;
    }
    if (!fOut) return 1;

    GameDatabase db;
    if (!db.LoadFromEmbeddedResource(hInst, IDR_GAMESDB)) {
        fprintf(fOut, "ERROR: failed to load embedded gamesdb\n");
        if (fOut != stdout) fclose(fOut);
        return 1;
    }
    ScanOptions opts;
    opts.scan_fixed_drives_shallow = true;
    opts.include_games_without_saves = false;
    ScanResult res = RunFullScan(db, opts);

    fprintf(fOut, "DB games: %u | Detected games with saves: %zu | Total size: %s | Elapsed: %u ms\n",
            res.db_game_count, res.games.size(), WideToUtf8(FormatSizeW(res.total_save_bytes)).c_str(), res.elapsed_ms);
    for (const auto& g : res.games) {
        const auto* ps = g.primary_save();
        fprintf(fOut, " - %s [%s] | %s | %s | %s (%zu locs)\n",
                WideToUtf8(g.name).c_str(),
                WideToUtf8(g.source).c_str(),
                WideToUtf8(FormatSizeW(g.total_save_size)).c_str(),
                WideToUtf8(FormatDateW(g.latest_mtime)).c_str(),
                ps ? WideToUtf8(ps->path).c_str() : "-",
                g.saves.size());
    }
    if (fOut != stdout) fclose(fOut);
    return 0;
}

// Self-test ZIP backup & restore round-trip (`SaveFinder.exe --test-zip=<workdir>`)
int RunZipSelfTest(const wchar_t* arg) {
    const wchar_t* eq = wcschr(arg, L'=');
    if (!eq || !eq[1]) return 2;
    std::wstring base = eq + 1;
    if (base.size() >= 2 && base.front() == L'"' && base.back() == L'"') {
        base = base.substr(1, base.size() - 2);
    }
    std::wstring srcDir = base + L"\\orig\\MySaveDir";
    std::wstring dstDir = base + L"\\restored\\MySaveDir";
    std::wstring zipFile = base + L"\\test_backup.zip";
    EnsureDirectoryTreeW(srcDir + L"\\sub");
    EnsureDirectoryTreeW(dstDir);

    const std::string payload1 = "SAVE_SLOT_1_DATA_1234567890_ABCDEF";
    const std::string payload2 = "NESTED_CONFIG_UTF8_测试数据";
    auto writeStr = [](const std::wstring& p, const std::string& s) {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return false;
        DWORD w = 0;
        BOOL ok = WriteFile(h, s.data(), (DWORD)s.size(), &w, nullptr);
        CloseHandle(h);
        return ok && w == s.size();
    };
    if (!writeStr(srcDir + L"\\slot1.sav", payload1) ||
        !writeStr(srcDir + L"\\sub\\配置.ini", payload2)) {
        return 3;
    }

    GameEntry gSrc;
    gSrc.name = L"TestGame";
    gSrc.saves.push_back({srcDir, false, true, L"主存档", 0, 0});
    std::wstring err;
    if (!BackupGameSavesToZip(gSrc, zipFile, err)) return 4;

    GameEntry gDst;
    gDst.name = L"TestGame";
    gDst.saves.push_back({dstDir, false, true, L"主存档", 0, 0});
    int count = 0;
    if (!RestoreGameSavesFromZip(gDst, zipFile, count, err) || count != 2) return 5;

    auto readStr = [](const std::wstring& p) {
        HANDLE h = CreateFileW(p.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (h == INVALID_HANDLE_VALUE) return std::string();
        LARGE_INTEGER li{};
        GetFileSizeEx(h, &li);
        std::string s((size_t)li.QuadPart, '\0');
        DWORD r = 0;
        ReadFile(h, s.data(), (DWORD)s.size(), &r, nullptr);
        CloseHandle(h);
        return s;
    };
    if (readStr(dstDir + L"\\slot1.sav") != payload1) return 6;
    if (readStr(dstDir + L"\\sub\\配置.ini") != payload2) return 7;
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE hInst, HINSTANCE, PWSTR lpCmdLine, int nCmdShow) {
    g_app.hInst = hInst;
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);

    if (lpCmdLine) {
        if (const wchar_t* p = wcsstr(lpCmdLine, L"--dump")) {
            int rc = RunCliDump(hInst, p);
            CoUninitialize();
            return rc;
        }
        if (const wchar_t* p = wcsstr(lpCmdLine, L"--test-zip")) {
            int rc = RunZipSelfTest(p);
            CoUninitialize();
            return rc;
        }
    }

    DarkTheme::InitAppDarkMode();
    LoadSettings();

    INITCOMMONCONTROLSEX icc{ sizeof(icc), ICC_LISTVIEW_CLASSES | ICC_STANDARD_CLASSES };
    InitCommonControlsEx(&icc);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = MainWndProc;
    wc.hInstance = hInst;
    wc.hIcon = LoadIconW(hInst, MAKEINTRESOURCEW(IDI_APPICON));
    wc.hIconSm = (HICON)LoadImageW(hInst, MAKEINTRESOURCEW(IDI_APPICON), IMAGE_ICON, 16, 16, 0);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(DarkTheme::kBgMain);
    wc.lpszClassName = kWndClass;
    RegisterClassExW(&wc);

    g_app.hMenu = CreateMainMenu();

    // Compute DPI-aware tall default window matching screen work area (no more short/clipped window!)
    RECT rcWork{};
    SystemParametersInfoW(SPI_GETWORKAREA, 0, &rcWork, 0);
    int workW = rcWork.right - rcWork.left;
    int workH = rcWork.bottom - rcWork.top;
    int sysDpi = GetDpiForSystem();

    int winW = std::min((workW * 88) / 100, MulDiv(1040, sysDpi, 96));
    int winH = std::min((workH * 86) / 100, std::max((workH * 80) / 100, MulDiv(780, sysDpi, 96)));
    int x = rcWork.left + std::max(0, (workW - winW) / 2);
    int y = rcWork.top + std::max(0, (workH - winH) / 2);
    int showMode = nCmdShow;

    if (g_app.savedRect.valid) {
        int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
        int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
        int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN);
        int vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        if (g_app.savedRect.x + g_app.savedRect.w > vx + 60 && g_app.savedRect.x < vx + vw - 60 &&
            g_app.savedRect.y + g_app.savedRect.h > vy + 60 && g_app.savedRect.y < vy + vh - 60) {
            x = g_app.savedRect.x;
            y = g_app.savedRect.y;
            winW = g_app.savedRect.w;
            winH = g_app.savedRect.h;
            if (g_app.savedRect.maximized) showMode = SW_SHOWMAXIMIZED;
        }
    }

    HWND hwnd = CreateWindowExW(
        0, kWndClass, L"SaveFinder 1.1",
        WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
        x, y, winW, winH,
        nullptr, g_app.hMenu, hInst, nullptr);

    if (!hwnd) {
        CoUninitialize();
        return 1;
    }

    ShowWindow(hwnd, showMode);
    UpdateWindow(hwnd);
    DarkTheme::PaintDarkMenuBarBottomLine(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }

    CoUninitialize();
    return (int)msg.wParam;
}
