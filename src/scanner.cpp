#include "scanner.h"
#include <shlobj.h>
#include <shellapi.h>
#include <knownfolders.h>
#include <unordered_map>
#include <unordered_set>
#include <set>
#include <fstream>
#include <sstream>
#include <regex>

namespace {

struct KnownPaths {
    std::wstring appData;
    std::wstring localAppData;
    std::wstring localAppDataLow;
    std::wstring documents;
    std::wstring savedGames;
    std::wstring publicDir;
    std::wstring publicDocs;
    std::wstring programData;
    std::wstring home;
    std::wstring winDir;
    std::vector<std::wstring> steamRoots; // e.g. C:\Program Files (x86)\Steam
};

std::wstring GetKnownFolder(REFKNOWNFOLDERID rfid, const wchar_t* envFallback = nullptr) {
    PWSTR p = nullptr;
    std::wstring res;
    if (SUCCEEDED(SHGetKnownFolderPath(rfid, 0, nullptr, &p)) && p) {
        res = NormalizePathW(p);
        CoTaskMemFree(p);
        if (!res.empty() && PathExistsW(res)) return res;
    }
    if (envFallback) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = GetEnvironmentVariableW(envFallback, buf, _countof(buf));
        if (n > 0 && n < _countof(buf)) {
            return NormalizePathW(buf);
        }
    }
    return res;
}

KnownPaths GatherKnownPaths() {
    KnownPaths kp;
    kp.home = GetKnownFolder(FOLDERID_Profile, L"USERPROFILE");
    kp.appData = GetKnownFolder(FOLDERID_RoamingAppData, L"APPDATA");
    kp.localAppData = GetKnownFolder(FOLDERID_LocalAppData, L"LOCALAPPDATA");
    kp.localAppDataLow = GetKnownFolder(FOLDERID_LocalAppDataLow);
    kp.documents = GetKnownFolder(FOLDERID_Documents);
    kp.savedGames = GetKnownFolder(FOLDERID_SavedGames);
    kp.publicDir = GetKnownFolder(FOLDERID_Public, L"PUBLIC");
    kp.publicDocs = GetKnownFolder(FOLDERID_PublicDocuments);
    kp.programData = GetKnownFolder(FOLDERID_ProgramData, L"PROGRAMDATA");

    // Ensure LocalLow / Roaming / Local / SavedGames also work if KnownFolder returned redirected/virtual paths
    if (!kp.home.empty()) {
        std::wstring stdLocalLow = kp.home + L"\\AppData\\LocalLow";
        if (kp.localAppDataLow.empty() ||
            (_wcsicmp(kp.localAppDataLow.c_str(), stdLocalLow.c_str()) != 0 && PathExistsW(stdLocalLow))) {
            kp.localAppDataLow = stdLocalLow;
        }
        if (kp.appData.empty()) kp.appData = kp.home + L"\\AppData\\Roaming";
        if (kp.localAppData.empty()) kp.localAppData = kp.home + L"\\AppData\\Local";
        if (kp.savedGames.empty()) kp.savedGames = kp.home + L"\\Saved Games";
        if (kp.documents.empty()) kp.documents = kp.home + L"\\Documents";
    }
    wchar_t wdir[MAX_PATH];
    if (GetWindowsDirectoryW(wdir, MAX_PATH)) {
        kp.winDir = NormalizePathW(wdir);
    }
    return kp;
}

std::unordered_set<std::wstring> ListDirLower(const std::wstring& dir) {
    std::unordered_set<std::wstring> res;
    if (dir.empty()) return res;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return res;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        res.insert(ToLowerW(fd.cFileName));
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    return res;
}

struct DirCache {
    std::unordered_set<std::wstring> appData;
    std::unordered_set<std::wstring> localAppData;
    std::unordered_set<std::wstring> localAppDataPackages;
    std::unordered_set<std::wstring> localAppDataLow;
    std::unordered_set<std::wstring> savedGames;
    std::unordered_set<std::wstring> documents;
    std::unordered_set<std::wstring> myGames;
    std::unordered_set<std::wstring> publicDocs;
    std::unordered_set<std::wstring> programData;
    std::unordered_set<std::wstring> home;
    std::unordered_set<std::wstring> forbiddenRoots;

    void Build(const KnownPaths& kp) {
        appData = ListDirLower(kp.appData);
        localAppData = ListDirLower(kp.localAppData);
        if (!kp.localAppData.empty()) {
            localAppDataPackages = ListDirLower(kp.localAppData + L"\\Packages");
        }
        localAppDataLow = ListDirLower(kp.localAppDataLow);
        savedGames = ListDirLower(kp.savedGames);
        documents = ListDirLower(kp.documents);
        if (!kp.documents.empty()) {
            myGames = ListDirLower(kp.documents + L"\\My Games");
        }
        publicDocs = ListDirLower(kp.publicDocs);
        programData = ListDirLower(kp.programData);
        home = ListDirLower(kp.home);

        auto addForb = [&](const std::wstring& p) {
            if (!p.empty()) forbiddenRoots.insert(ToLowerW(NormalizePathW(p)));
        };
        addForb(kp.appData);
        addForb(kp.localAppData);
        addForb(kp.localAppDataLow);
        addForb(kp.documents);
        if (!kp.documents.empty()) addForb(kp.documents + L"\\My Games");
        addForb(kp.savedGames);
        addForb(kp.publicDir);
        addForb(kp.publicDocs);
        addForb(kp.programData);
        addForb(kp.home);
        addForb(kp.winDir);
        if (!kp.localAppData.empty()) {
            addForb(kp.localAppData + L"\\Packages");
            addForb(kp.localAppData + L"\\Temp");
        }
        if (!kp.appData.empty()) {
            addForb(kp.appData + L"\\Microsoft");
            addForb(kp.appData + L"\\MMFApplications");
        }
    }

    bool IsForbiddenRoot(const std::wstring& dir) const {
        if (dir.size() <= 3) return true; // Drive root like C:/
        return forbiddenRoots.count(ToLowerW(NormalizePathW(dir))) > 0;
    }
};

std::wstring ReadRegString(HKEY root, const std::wstring& subkey, const std::wstring& valName) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(root, subkey.c_str(), 0, KEY_READ, &hk) != ERROR_SUCCESS) return {};
    DWORD type = 0, sz = 0;
    std::wstring res;
    if (RegQueryValueExW(hk, valName.c_str(), nullptr, &type, nullptr, &sz) == ERROR_SUCCESS &&
        (type == REG_SZ || type == REG_EXPAND_SZ) && sz > 0) {
        std::wstring buf(sz / sizeof(wchar_t), L'\0');
        if (RegQueryValueExW(hk, valName.c_str(), nullptr, &type, reinterpret_cast<LPBYTE>(buf.data()), &sz) == ERROR_SUCCESS) {
            while (!buf.empty() && buf.back() == L'\0') buf.pop_back();
            if (type == REG_EXPAND_SZ) {
                wchar_t exp[MAX_PATH * 4];
                DWORD n = ExpandEnvironmentStringsW(buf.c_str(), exp, _countof(exp));
                if (n > 0 && n < _countof(exp)) res = exp;
                else res = buf;
            } else {
                res = buf;
            }
        }
    }
    RegCloseKey(hk);
    return res;
}

std::string ReadSmallTextFile(const std::wstring& path, size_t maxBytes = 512 * 1024) {
    HANDLE h = CreateFileW(path.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                           nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return {};
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(h, &li) || li.QuadPart <= 0 || (size_t)li.QuadPart > maxBytes) {
        CloseHandle(h);
        return {};
    }
    std::string out((size_t)li.QuadPart, '\0');
    DWORD rd = 0;
    if (!ReadFile(h, out.data(), (DWORD)out.size(), &rd, nullptr)) out.clear();
    else out.resize(rd);
    CloseHandle(h);
    return out;
}

std::wstring UnescapeVdf(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == '\\' && i + 1 < s.size()) {
            char nxt = s[++i];
            if (nxt == '\\') out.push_back('\\');
            else if (nxt == '"') out.push_back('"');
            else if (nxt == 'n') out.push_back('\n');
            else if (nxt == 't') out.push_back('\t');
            else out.push_back(nxt);
        } else {
            out.push_back(s[i]);
        }
    }
    return Utf8ToWide(out);
}

// Compute directory size & latest mtime (capped at 4000 files / depth 8 to stay ultra fast)
void MeasurePath(const std::wstring& path, bool isFile, uint64_t& outBytes, uint64_t& outMtime,
                 uint32_t& outFileCount, int depth = 0) {
    if (isFile) {
        WIN32_FILE_ATTRIBUTE_DATA fad{};
        if (GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fad)) {
            uint64_t sz = ((uint64_t)fad.nFileSizeHigh << 32) | fad.nFileSizeLow;
            uint64_t mt = ((uint64_t)fad.ftLastWriteTime.dwHighDateTime << 32) | fad.ftLastWriteTime.dwLowDateTime;
            outBytes += sz;
            if (mt > outMtime) outMtime = mt;
            outFileCount += 1;
        }
        return;
    }
    if (depth > 8 || outFileCount > 4000) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((path + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                MeasurePath(path + L"\\" + fd.cFileName, false, outBytes, outMtime, outFileCount, depth + 1);
            }
        } else {
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            uint64_t mt = ((uint64_t)fd.ftLastWriteTime.dwHighDateTime << 32) | fd.ftLastWriteTime.dwLowDateTime;
            outBytes += sz;
            if (mt > outMtime) outMtime = mt;
            outFileCount += 1;
        }
        if (outFileCount > 4000) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool HasAnyWildcard(const std::wstring& s) {
    return s.find(L'*') != std::wstring::npos || s.find(L'?') != std::wstring::npos;
}

bool WildcardMatchI(const wchar_t* pat, const wchar_t* str) {
    while (*pat) {
        if (*pat == L'*') {
            while (*pat == L'*') ++pat;
            if (!*pat) return true;
            while (*str) {
                if (WildcardMatchI(pat, str)) return true;
                ++str;
            }
            return false;
        } else if (*pat == L'?') {
            if (!*str) return false;
            ++pat;
            ++str;
        } else {
            if (towlower(*pat) != towlower(*str)) return false;
            ++pat;
            ++str;
        }
    }
    return *str == L'\0';
}

std::vector<std::wstring> SplitRuleSegments(const std::wstring& s) {
    std::vector<std::wstring> segs;
    size_t start = 0;
    while (start < s.size()) {
        size_t pos = s.find_first_of(L"/\\", start);
        if (pos == std::wstring::npos) {
            if (start < s.size()) segs.push_back(s.substr(start));
            break;
        }
        if (pos > start) segs.push_back(s.substr(start, pos - start));
        start = pos + 1;
    }
    return segs;
}

// Fast O(1) prefix reject against DirCache for non-<base>/<root> rules
bool QuickPrefixCheck(const std::vector<std::wstring>& segs, const DirCache& dc) {
    if (segs.size() < 2) return false;
    const auto& s0 = segs[0];
    const auto& s1 = segs[1];

    auto checkIn = [](const std::wstring& seg, const std::unordered_set<std::wstring>& set) -> bool {
        if (seg == L"<storeUserId>" || seg == L"**" || HasAnyWildcard(seg)) return true;
        return set.count(ToLowerW(seg)) > 0;
    };

    if (s0 == L"<winAppData>") {
        return checkIn(s1, dc.appData);
    }
    if (s0 == L"<winLocalAppData>") {
        if (!checkIn(s1, dc.localAppData)) return false;
        if (segs.size() >= 3 && ToLowerW(s1) == L"packages") {
            return checkIn(segs[2], dc.localAppDataPackages);
        }
        return true;
    }
    if (s0 == L"<winDocuments>") {
        if (!checkIn(s1, dc.documents)) return false;
        if (segs.size() >= 3 && ToLowerW(s1) == L"my games") {
            return checkIn(segs[2], dc.myGames);
        }
        return true;
    }
    if (s0 == L"<winPublic>") {
        if (segs.size() >= 3 && ToLowerW(s1) == L"documents") {
            return checkIn(segs[2], dc.publicDocs);
        }
        return true;
    }
    if (s0 == L"<winProgramData>") {
        return checkIn(s1, dc.programData);
    }
    if (s0 == L"<home>") {
        std::wstring s1l = ToLowerW(s1);
        if (s1l == L"appdata" && segs.size() >= 4) {
            std::wstring s2l = ToLowerW(segs[2]);
            if (s2l == L"locallow") return checkIn(segs[3], dc.localAppDataLow);
            if (s2l == L"roaming") return checkIn(segs[3], dc.appData);
            if (s2l == L"local") return checkIn(segs[3], dc.localAppData);
        }
        if (s1l == L"saved games" && segs.size() >= 3) {
            return checkIn(segs[2], dc.savedGames);
        }
        return checkIn(s1, dc.home);
    }
    return true;
}

struct MatchedPath {
    std::wstring path;
    bool is_file;
};

void MatchSegmentsRec(const std::wstring& curDir, const std::vector<std::wstring>& segs, size_t idx,
                      std::vector<MatchedPath>& out, int depth = 0) {
    if (out.size() >= 24 || depth > 6) return;
    if (idx >= segs.size()) {
        bool isDir = false;
        if (PathExistsW(curDir, &isDir)) {
            out.push_back({NormalizePathW(curDir), !isDir});
        }
        return;
    }

    const std::wstring& seg = segs[idx];
    bool isLast = (idx + 1 == segs.size());

    if (seg == L"**") {
        // Match 0 levels first
        MatchSegmentsRec(curDir, segs, idx + 1, out, depth);
        if (out.size() >= 24) return;
        // Match 1+ subdirectories
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((curDir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                    MatchSegmentsRec(curDir + L"\\" + fd.cFileName, segs, idx, out, depth + 1);
                }
            }
        } while (FindNextFileW(h, &fd) && out.size() < 24);
        FindClose(h);
        return;
    }

    if (seg == L"<storeUserId>" || HasAnyWildcard(seg)) {
        std::wstring pattern = (seg == L"<storeUserId>") ? L"*" : seg;
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((curDir + L"\\" + pattern).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            bool isDir = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
            std::wstring nextPath = curDir + L"\\" + fd.cFileName;
            if (isLast) {
                out.push_back({NormalizePathW(nextPath), !isDir});
            } else if (isDir && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                MatchSegmentsRec(nextPath, segs, idx + 1, out, depth + 1);
            }
        } while (FindNextFileW(h, &fd) && out.size() < 24);
        FindClose(h);
        return;
    }

    // Literal segment
    std::wstring nextPath = curDir + L"\\" + seg;
    bool isDir = false;
    if (!PathExistsW(nextPath, &isDir)) return;
    if (isLast) {
        out.push_back({NormalizePathW(nextPath), !isDir});
    } else if (isDir) {
        MatchSegmentsRec(nextPath, segs, idx + 1, out, depth);
    }
}

void ResolveRule(const DbFileRule& rule, const KnownPaths& kp, const DirCache& dc,
                 const std::wstring& baseDir, std::vector<MatchedPath>& out) {
    auto segs = SplitRuleSegments(rule.path);
    if (segs.empty()) return;

    std::vector<std::wstring> roots;
    size_t startIdx = 1;
    const auto& s0 = segs[0];

    if (s0 == L"<winAppData>") {
        if (kp.appData.empty() || !QuickPrefixCheck(segs, dc)) return;
        roots.push_back(kp.appData);
    } else if (s0 == L"<winLocalAppData>") {
        if (kp.localAppData.empty() || !QuickPrefixCheck(segs, dc)) return;
        roots.push_back(kp.localAppData);
    } else if (s0 == L"<winDocuments>") {
        if (kp.documents.empty() || !QuickPrefixCheck(segs, dc)) return;
        roots.push_back(kp.documents);
    } else if (s0 == L"<winPublic>") {
        if (kp.publicDir.empty() || !QuickPrefixCheck(segs, dc)) return;
        roots.push_back(kp.publicDir);
    } else if (s0 == L"<winProgramData>") {
        if (kp.programData.empty() || !QuickPrefixCheck(segs, dc)) return;
        roots.push_back(kp.programData);
    } else if (s0 == L"<home>") {
        if (kp.home.empty() || !QuickPrefixCheck(segs, dc)) return;
        // Redirect known subfolders directly so relocated Documents/SavedGames/LocalLow always resolve!
        if (segs.size() >= 4 && _wcsicmp(segs[1].c_str(), L"AppData") == 0) {
            if (_wcsicmp(segs[2].c_str(), L"LocalLow") == 0 && !kp.localAppDataLow.empty()) {
                roots.push_back(kp.localAppDataLow);
                startIdx = 3;
            } else if (_wcsicmp(segs[2].c_str(), L"Roaming") == 0 && !kp.appData.empty()) {
                roots.push_back(kp.appData);
                startIdx = 3;
            } else if (_wcsicmp(segs[2].c_str(), L"Local") == 0 && !kp.localAppData.empty()) {
                roots.push_back(kp.localAppData);
                startIdx = 3;
            }
        } else if (segs.size() >= 3 && _wcsicmp(segs[1].c_str(), L"Saved Games") == 0 && !kp.savedGames.empty()) {
            roots.push_back(kp.savedGames);
            startIdx = 2;
        }
        if (roots.empty()) {
            roots.push_back(kp.home);
        }
    } else if (s0 == L"<winDir>") {
        if (kp.winDir.empty()) return;
        roots.push_back(kp.winDir);
    } else if (s0 == L"<base>") {
        if (baseDir.empty()) return;
        roots.push_back(baseDir);
    } else if (s0 == L"<root>") {
        if (kp.steamRoots.empty()) return;
        roots = kp.steamRoots;
    } else {
        return;
    }

    if (segs.size() <= startIdx) return;

    for (const auto& r : roots) {
        MatchSegmentsRec(r, segs, startIdx, out);
    }
}

std::wstring ParentDirW(const std::wstring& path) {
    size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos || pos <= 2) return {};
    return path.substr(0, pos);
}

// Check if a folder name is too generic for automatic portable folder guessing
bool IsGenericFolderName(const std::wstring& low) {
    static const std::unordered_set<std::wstring> kGeneric = {
        L"windows", L"users", L"program files", L"program files (x86)", L"programdata",
        L"perflogs", L"recovery", L"system volume information", L"$recycle.bin", L"msocache",
        L"intel", L"amd", L"nvidia", L"microsoft", L"adobe", L"autodesk", L"common files",
        L"games", L"game", L"steam", L"steamlibrary", L"steamapps", L"common", L"epic games",
        L"gog games", L"xboxgames", L"origin games", L"ea games", L"ubisoft", L"downloads",
        L"download", L"baidunetdiskdownload", L"quarkclouddrive", L"xunlei", L"pc",
        L"desktop", L"documents", L"pictures", L"videos", L"music", L"temp", L"tmp",
        L"backup", L"backups", L"tools", L"software", L"apps", L"app", L"bin", L"data",
        L"src", L"build", L"dist", L"out", L"test", L"tests", L"docs", L"work", L"dev",
        L"git", L"python", L"nodejs", L"java", L"mingw64", L"msys64", L"cygwin64",
        L"cache", L"logs", L"config", L"settings", L"saves", L"save", L"drivers",
        L"clash", L"v2ray", L"wechat", L"qq", L"tencent", L"baidu", L"alibaba",
        L"home", L"inside", L"control", L"life", L"time", L"code", L"core", L"system",
        L"play", L"start", L"run", L"demo", L"beta", L"alpha", L"release", L"debug",
        L"crack", L"patch", L"update", L"mod", L"mods", L"dlc", L"soundtrack", L"ost",
        L"image", L"images", L"movies", L"manual", L"redist", L"ali213", L"3dmgame",
        L"1", L"2", L"3", L"a", L"b", L"c", L"d", L"e", L"f", L"g", L"new folder", L"新建文件夹"
    };
    if (low.size() < 3) return true;
    return kGeneric.count(low) > 0;
}

bool IsIgnoredAssetSubdir(const std::wstring& low) {
    static const std::unordered_set<std::wstring> kSkip = {
        L"windows", L"users", L"programdata", L"$recycle.bin", L"system volume information",
        L"recovery", L"perflogs", L"node_modules", L".git", L".svn", L".vscode", L"steamapps",
        L"redist", L"_commonredist", L"directx", L"vcredist", L"support", L"backup", L"backups",
        L"movies", L"movie", L"videos", L"video", L"audio", L"sound", L"sounds", L"music",
        L"bgm", L"wav", L"voice", L"koe", L"g00", L"gan", L"mov", L"dat", L"data",
        L"assets", L"textures", L"shaders", L"maps", L"zone", L"main", L"miles",
        L"image", L"images", L"manual", L"cn_uninst", L"logs", L"cache", L"temp", L"tmp",
        L"engine", L"content", L"binaries", L"plugins", L"mods", L"mod", L"patches", L"patch",
        L"ali213", L"players", L"players2", L"saves", L"save", L"savedata", L"save_chs",
        L"游戏必备软件", L"运行库", L"补丁＆附件", L"补丁", L"攻略"
    };
    return kSkip.count(low) > 0;
}

bool IsLauncherRootDir(const std::wstring& dir) {
    return PathExistsW(dir + L"\\steam.exe") ||
           PathExistsW(dir + L"\\EpicGamesLauncher.exe") ||
           PathExistsW(dir + L"\\GalaxyClient.exe") ||
           PathExistsW(dir + L"\\upc.exe") ||
           PathExistsW(dir + L"\\EADesktop.exe");
}

bool IsHelperExeName(const std::wstring& low) {
    return low == L"steam.exe" ||
           low == L"epicgameslauncher.exe" ||
           low == L"galaxyclient.exe" ||
           low == L"eadesktop.exe" ||
           low == L"upc.exe" ||
           low.find(L"unins") != std::wstring::npos ||
           low.find(L"crash") != std::wstring::npos ||
           low.find(L"redist") != std::wstring::npos ||
           low.find(L"setup") != std::wstring::npos ||
           low.find(L"dxweb") != std::wstring::npos ||
           low.find(L"prereq") != std::wstring::npos ||
           low.find(L"updater") != std::wstring::npos ||
           low.find(L"report") != std::wstring::npos ||
           low.find(L"helper") != std::wstring::npos ||
           low.find(L"cef") != std::wstring::npos ||
           low.find(L"overlay") != std::wstring::npos ||
           low.find(L"easyanticheat") != std::wstring::npos ||
           low.find(L"battleye") != std::wstring::npos ||
           low.find(L"activation") != std::wstring::npos ||
           low.find(L"c2008") != std::wstring::npos ||
           low.find(L"vcredist") != std::wstring::npos ||
           low.find(L"server") != std::wstring::npos ||
           low.find(L"counter") != std::wstring::npos ||
           low.find(L"点我启动") != std::wstring::npos ||
           low.find(L"开始游戏") != std::wstring::npos ||
           low.find(L"替换存档") != std::wstring::npos;
}

std::vector<std::wstring> ListTopGameExes(const std::wstring& dir) {
    std::vector<std::wstring> exes;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*.exe").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return exes;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName;
        std::wstring low = ToLowerW(name);
        if (IsHelperExeName(low)) continue;
        exes.push_back(name);
    } while (FindNextFileW(h, &fd) && exes.size() < 16);
    FindClose(h);
    return exes;
}

const DbGame* MatchDbByExes(const std::vector<std::wstring>& exeNames, const GameDatabase& db) {
    static const wchar_t* kSuffixes[] = {
        L"_ali213", L"_3dm", L"_codex", L"_rune", L"_cn", L"_chs", L"_cht",
        L"-win64-shipping", L"-win32-shipping", L"_x64", L"_x86", L"64", L"32"
    };
    for (const auto& exe : exeNames) {
        if (exe.size() <= 4) continue;
        std::wstring stem = exe.substr(0, exe.size() - 4);
        if (stem.size() < 4) continue;
        if (const DbGame* g = db.FindByName(stem)) return g;
        if (auto* vec = db.FindByInstallDir(stem); vec && !vec->empty()) return &db.games[(*vec)[0]];

        std::wstring low = ToLowerW(stem);
        for (const auto* suf : kSuffixes) {
            size_t slen = wcslen(suf);
            if (low.size() > slen + 3 && low.compare(low.size() - slen, slen, suf) == 0) {
                std::wstring trimmed = stem.substr(0, stem.size() - slen);
                if (const DbGame* g = db.FindByName(trimmed)) return g;
                if (auto* vec = db.FindByInstallDir(trimmed); vec && !vec->empty()) return &db.games[(*vec)[0]];
            }
        }
    }
    return nullptr;
}

bool HasNonEmptyLocalSaveSubdir(const std::wstring& dir) {
    static const wchar_t* kLocalSaveDirs[] = {
        L"\\Saves", L"\\Save", L"\\SaveGames", L"\\SaveData",
        L"\\Saved\\SaveGames", L"\\save_chs", L"\\save_cn", L"\\save_zh",
        L"\\savedata_zh", L"\\savedata_chs", L"\\savedata_cn", L"\\savedata_en",
        L"\\save_jp", L"\\save_en", L"\\players2\\save", L"\\players\\save",
        L"\\Profile\\Saves", L"\\UserData"
    };
    for (const auto* rel : kLocalSaveDirs) {
        std::wstring cand = dir + rel;
        bool isDir = false;
        if (!PathExistsW(cand, &isDir) || !isDir) continue;
        uint64_t b = 0, mt = 0;
        uint32_t fc = 0;
        MeasurePath(cand, false, b, mt, fc);
        if (fc > 0) return true;
    }
    return false;
}

bool IsIgnoredSteamInternalAppId(uint32_t appid) {
    static const std::unordered_set<uint32_t> kIgnored = {
        7, 760, 228980, 241100, 250820, 431960 /* Wallpaper Engine? keep! wait remove 431960 */,
        1070560, 1391110, 1493710, 1628350, 1887720, 2348590, 2180100, 1826330, 1161040, 1245040
    };
    if (appid == 431960) return false;
    return kIgnored.count(appid) > 0;
}

// Find best game executable in an install directory for icon extraction
std::wstring FindGameExe(const std::wstring& dir, int depth = 0) {
    if (dir.empty() || depth > 2) return {};
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return {};

    std::wstring bestExe;
    uint64_t bestSize = 0;
    std::vector<std::wstring> subdirs;

    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring name = fd.cFileName;
        std::wstring low = ToLowerW(name);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (depth < 2 && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                if (low == L"bin" || low == L"binaries" || low == L"win64" || low == L"win32" ||
                    low == L"x64" || low == L"game" || low == L"engine" || low == L"b1") {
                    subdirs.push_back(dir + L"\\" + name);
                }
            }
        } else if (low.size() > 4 && low.substr(low.size() - 4) == L".exe") {
            if (IsHelperExeName(low)) {
                continue;
            }
            uint64_t sz = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            if (sz > bestSize) {
                bestSize = sz;
                bestExe = dir + L"\\" + name;
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);

    if (!bestExe.empty()) return bestExe;
    for (const auto& sd : subdirs) {
        bestExe = FindGameExe(sd, depth + 1);
        if (!bestExe.empty()) return bestExe;
    }
    return {};
}

// Try reading a Steam AppID from crack/emulator marker files inside a game folder
uint32_t DetectCrackAppId(const std::wstring& dir, std::wstring& crackLabel) {
    auto parseNum = [](const std::string& txt) -> uint32_t {
        std::string digits;
        for (char c : txt) {
            if (c >= '0' && c <= '9') digits.push_back(c);
            else if (!digits.empty()) break;
        }
        if (digits.empty()) return 0;
        try {
            unsigned long v = std::stoul(digits);
            return (v > 10 && v < 10000000) ? (uint32_t)v : 0;
        } catch (...) { return 0; }
    };

    auto parseIniAppId = [&](const std::string& txt) -> uint32_t {
        std::istringstream iss(txt);
        std::string line;
        while (std::getline(iss, line)) {
            std::string low = line;
            for (char& c : low) c = (char)tolower((unsigned char)c);
            auto pos = low.find("appid");
            if (pos != std::string::npos) {
                auto eq = low.find('=', pos);
                if (eq != std::string::npos) {
                    uint32_t id = parseNum(line.substr(eq + 1));
                    if (id) return id;
                }
            }
        }
        return 0;
    };

    // Direct steam_settings/steam_appid.txt (Goldberg) or steam_appid.txt outside steamapps/common
    {
        std::string s = ReadSmallTextFile(dir + L"\\steam_settings\\steam_appid.txt", 4096);
        if (!s.empty()) {
            uint32_t id = parseNum(s);
            if (id) {
                crackLabel = L"学习版 (Goldberg)";
                return id;
            }
        }
        std::wstring dirLow = ToLowerW(dir);
        if (dirLow.find(L"\\steamapps\\common\\") == std::wstring::npos) {
            std::string s2 = ReadSmallTextFile(dir + L"\\steam_appid.txt", 4096);
            if (!s2.empty()) {
                uint32_t id = parseNum(s2);
                if (id) {
                    crackLabel = L"学习版/绿色版";
                    return id;
                }
            }
        }
    }

    struct IniMarker { const wchar_t* rel; const wchar_t* label; };
    const IniMarker iniCandidates[] = {
        { L"\\steam_emu.ini", L"学习版 (CODEX/RUNE)" },
        { L"\\codex.ini", L"学习版 (CODEX)" },
        { L"\\rune.ini", L"学习版 (RUNE)" },
        { L"\\OnlineFix.ini", L"学习版 (OnlineFix)" },
        { L"\\flt.ini", L"学习版 (FLT)" },
        { L"\\skidrow.ini", L"学习版 (SKIDROW)" },
        { L"\\3dmgame.ini", L"学习版 (3DM)" },
        { L"\\ali213.ini", L"学习版 (游侠)" },
        { L"\\tenoke.ini", L"学习版 (TENOKE)" },
        { L"\\SmartSteamEmu.ini", L"学习版 (SSE)" },
        { L"\\cream_api.ini", L"学习版 (CreamAPI)" },
    };
    for (const auto& m : iniCandidates) {
        std::string s = ReadSmallTextFile(dir + m.rel, 65536);
        if (!s.empty()) {
            crackLabel = m.label;
            uint32_t id = parseIniAppId(s);
            if (id) return id;
            return 0;
        }
    }
    if (PathExistsW(dir + L"\\ali213\\ali213.dll") || PathExistsW(dir + L"\\ali213")) {
        crackLabel = L"学习版 (游侠)";
    }
    return 0;
}

class ResultAggregator {
public:
    explicit ResultAggregator(const GameDatabase& db) : db_(db) {}

    GameEntry& GetOrCreateByDb(const DbGame* dbg, const std::wstring& fallbackName = {}) {
        if (dbg) {
            auto it = by_db_id_.find(dbg->id);
            if (it != by_db_id_.end()) return entries_[it->second];
            size_t idx = entries_.size();
            by_db_id_[dbg->id] = idx;
            GameEntry e;
            e.name = dbg->name;
            e.zh_alias = dbg->zh_alias;
            e.steam_id = dbg->steam_id;
            e.gog_id = dbg->gog_id;
            entries_.push_back(std::move(e));
            return entries_.back();
        }
        std::wstring key = ToLowerW(fallbackName);
        auto it = by_custom_name_.find(key);
        if (it != by_custom_name_.end()) return entries_[it->second];
        size_t idx = entries_.size();
        by_custom_name_[key] = idx;
        GameEntry e;
        e.name = fallbackName;
        entries_.push_back(std::move(e));
        return entries_.back();
    }

    void AddSource(GameEntry& e, const std::wstring& src, bool isLegit, bool isCracked) {
        if (isLegit) e.is_legit = true;
        if (isCracked) e.is_cracked = true;
        if (src.empty()) return;
        // Collapse all cracked/portable source labels into unified L"学习版"
        std::wstring displaySrc = isCracked ? std::wstring(L"学习版") : src;
        if (e.source.empty()) {
            e.source = displaySrc;
        } else if (e.source == L"残留存档" && displaySrc != L"残留存档") {
            e.source = displaySrc;
        } else if (e.source.find(displaySrc) == std::wstring::npos && displaySrc != L"残留存档") {
            e.source += L" / " + displaySrc;
        }
    }

    void AddSaveLocation(GameEntry& e, const std::wstring& rawPath, bool isFile, bool isSave,
                         const std::wstring& tag, const DirCache& dc) {
        std::wstring norm = NormalizePathW(rawPath);
        if (norm.empty()) return;
        if (!isFile && dc.IsForbiddenRoot(norm)) return;

        std::wstring low = ToLowerW(norm);
        // Check duplicate or parent/child consolidation
        for (auto& existing : e.saves) {
            std::wstring elow = ToLowerW(existing.path);
            if (elow == low) {
                if (isSave && !existing.is_save) existing.is_save = true;
                return;
            }
            // If existing is a parent directory of this path and same save/config type, skip child duplication
            if (!existing.is_file && low.size() > elow.size() &&
                low.compare(0, elow.size(), elow) == 0 && low[elow.size()] == L'\\' &&
                existing.is_save == isSave) {
                return;
            }
        }

        uint64_t bytes = 0, mtime = 0;
        uint32_t fcount = 0;
        MeasurePath(norm, isFile, bytes, mtime, fcount);
        if (fcount == 0) return; // Empty folder -> not a real save

        SaveLocation loc;
        loc.path = norm;
        loc.is_file = isFile;
        loc.is_save = isSave;
        loc.tag = tag;
        loc.size_bytes = bytes;
        loc.mtime = mtime;
        e.saves.push_back(std::move(loc));
    }

    std::vector<GameEntry> Finalize(bool includeWithoutSaves) {
        std::vector<GameEntry> result;
        result.reserve(entries_.size());
        for (auto& e : entries_) {
            if (!includeWithoutSaves && e.saves.empty()) continue;

            // Sort saves: actual saves before config, directories before single files,
            // live saves before backup folders, then larger/newer first
            auto isBackupFolder = [](const SaveLocation& s) {
                std::wstring low = ToLowerW(s.path);
                return low.find(L"backup") != std::wstring::npos;
            };
            std::sort(e.saves.begin(), e.saves.end(), [&](const SaveLocation& a, const SaveLocation& b) {
                if (a.is_save != b.is_save) return a.is_save > b.is_save;
                if (a.is_file != b.is_file) return !a.is_file;
                bool aBak = isBackupFolder(a);
                bool bBak = isBackupFolder(b);
                if (aBak != bBak) return !aBak;
                if (a.size_bytes != b.size_bytes) return a.size_bytes > b.size_bytes;
                return a.mtime > b.mtime;
            });

            e.total_save_size = 0;
            e.latest_mtime = 0;
            for (const auto& s : e.saves) {
                e.total_save_size += s.size_bytes;
                if (s.mtime > e.latest_mtime) e.latest_mtime = s.mtime;
            }

            if (e.exe_path.empty() && !e.install_dir.empty()) {
                e.exe_path = FindGameExe(e.install_dir);
            }

            if (e.source.empty()) {
                e.source = L"残留存档";
            }

            // Build search blob
            std::wstring blob = e.name;
            if (!e.zh_alias.empty()) blob += L" " + e.zh_alias;
            if (e.steam_id != 0) blob += L" " + std::to_wstring(e.steam_id);
            blob += L" " + e.source;
            if (!e.saves.empty()) blob += L" " + e.saves[0].path;
            e.search_blob = ToLowerW(blob);

            result.push_back(std::move(e));
        }

        // Default sort: name A-Z (like Geek Uninstaller!)
        std::sort(result.begin(), result.end(), [](const GameEntry& a, const GameEntry& b) {
            return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0;
        });
        return result;
    }

    const std::unordered_map<uint32_t, size_t>& DbMap() const { return by_db_id_; }
    std::vector<GameEntry>& Entries() { return entries_; }

private:
    const GameDatabase& db_;
    std::vector<GameEntry> entries_;
    std::unordered_map<uint32_t, size_t> by_db_id_;
    std::unordered_map<std::wstring, size_t> by_custom_name_;
};

// ---------------- Platform Scanners ----------------

void ScanSteam(const GameDatabase& db, KnownPaths& kp, const DirCache& dc, ResultAggregator& agg) {
    std::vector<std::wstring> roots;
    auto addRoot = [&](std::wstring p) {
        p = NormalizePathW(p);
        if (p.empty() || !PathExistsW(p)) return;
        std::wstring low = ToLowerW(p);
        for (const auto& r : roots) if (ToLowerW(r) == low) return;
        roots.push_back(p);
    };

    addRoot(ReadRegString(HKEY_CURRENT_USER, L"Software\\Valve\\Steam", L"SteamPath"));
    addRoot(ReadRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Valve\\Steam", L"InstallPath"));
    addRoot(ReadRegString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Valve\\Steam", L"InstallPath"));
    addRoot(L"C:\\Program Files (x86)\\Steam");

    kp.steamRoots = roots;

    std::vector<std::wstring> libraries;
    auto addLib = [&](std::wstring p) {
        p = NormalizePathW(p);
        if (p.empty() || !PathExistsW(p + L"\\steamapps")) return;
        std::wstring low = ToLowerW(p);
        for (const auto& l : libraries) if (ToLowerW(l) == low) return;
        libraries.push_back(p);
    };

    for (const auto& root : roots) {
        addLib(root);
        const wchar_t* vdfPaths[] = { L"\\steamapps\\libraryfolders.vdf", L"\\config\\libraryfolders.vdf" };
        for (const auto* rel : vdfPaths) {
            std::string txt = ReadSmallTextFile(root + rel);
            if (txt.empty()) continue;
            std::regex pathRe("\"path\"\\s+\"([^\"]+)\"");
            for (auto it = std::sregex_iterator(txt.begin(), txt.end(), pathRe); it != std::sregex_iterator(); ++it) {
                addLib(UnescapeVdf((*it)[1].str()));
            }
        }
    }

    // Parse appmanifest_*.acf across all Steam libraries
    std::regex appidRe("\"appid\"\\s+\"([0-9]+)\"");
    std::regex nameRe("\"name\"\\s+\"([^\"]+)\"");
    std::regex dirRe("\"installdir\"\\s+\"([^\"]+)\"");

    for (const auto& lib : libraries) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((lib + L"\\steamapps\\appmanifest_*.acf").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            std::string txt = ReadSmallTextFile(lib + L"\\steamapps\\" + fd.cFileName, 128 * 1024);
            if (txt.empty()) continue;
            std::smatch mId, mName, mDir;
            if (!std::regex_search(txt, mId, appidRe)) continue;
            uint32_t appid = 0;
            try { appid = (uint32_t)std::stoul(mId[1].str()); } catch (...) { continue; }
            if (IsIgnoredSteamInternalAppId(appid)) continue;

            std::wstring name = std::regex_search(txt, mName, nameRe) ? UnescapeVdf(mName[1].str()) : L"";
            std::wstring idir = std::regex_search(txt, mDir, dirRe) ? UnescapeVdf(mDir[1].str()) : L"";
            std::wstring fullInstall = idir.empty() ? L"" : NormalizePathW(lib + L"\\steamapps\\common\\" + idir);

            const DbGame* dbg = db.FindBySteamId(appid);
            if (!dbg && !name.empty()) dbg = db.FindByName(name);

            GameEntry& e = agg.GetOrCreateByDb(dbg, name.empty() ? (L"Steam App " + std::to_wstring(appid)) : name);
            if (e.steam_id == 0) e.steam_id = appid;
            if (e.install_dir.empty() && !fullInstall.empty() && PathExistsW(fullInstall)) {
                e.install_dir = fullInstall;
            }
            agg.AddSource(e, L"Steam", true, false);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }

    // Scan Steam userdata/<userid>/<appid>/remote (also catches uninstalled Steam games with local cloud saves!)
    for (const auto& root : roots) {
        std::wstring ud = root + L"\\userdata";
        WIN32_FIND_DATAW ufd{};
        HANDLE hu = FindFirstFileW((ud + L"\\*").c_str(), &ufd);
        if (hu == INVALID_HANDLE_VALUE) continue;
        do {
            if (!(ufd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(ufd.cFileName, L".") == 0 || wcscmp(ufd.cFileName, L"..") == 0) continue;
            if (wcscmp(ufd.cFileName, L"0") == 0 || wcscmp(ufd.cFileName, L"anonymous") == 0) continue;

            std::wstring userDir = ud + L"\\" + ufd.cFileName;
            WIN32_FIND_DATAW afd{};
            HANDLE ha = FindFirstFileW((userDir + L"\\*").c_str(), &afd);
            if (ha == INVALID_HANDLE_VALUE) continue;
            do {
                if (!(afd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
                uint32_t appid = 0;
                bool allDigits = true;
                for (const wchar_t* p = afd.cFileName; *p; ++p) {
                    if (*p < L'0' || *p > L'9') { allDigits = false; break; }
                }
                if (!allDigits || afd.cFileName[0] == L'\0') continue;
                try { appid = (uint32_t)std::stoul(afd.cFileName); } catch (...) { continue; }
                if (appid < 10 || IsIgnoredSteamInternalAppId(appid)) continue;

                std::wstring appDir = userDir + L"\\" + afd.cFileName;
                std::wstring remoteDir = appDir + L"\\remote";
                std::wstring localDir = appDir + L"\\local";
                bool hasRemote = PathExistsW(remoteDir);
                bool hasLocal = PathExistsW(localDir);
                if (!hasRemote && !hasLocal) continue;

                const DbGame* dbg = db.FindBySteamId(appid);
                if (!dbg) continue; // Only register known games from userdata to avoid Steam tool clutter

                GameEntry& e = agg.GetOrCreateByDb(dbg);
                // Only label as "Steam" if actually installed (already detected via appmanifest);
                // otherwise leftover userdata from an uninstalled Steam game belongs to "残留存档".
                if (!e.is_legit && e.install_dir.empty()) {
                    agg.AddSource(e, L"残留存档", false, false);
                }
                if (hasRemote) agg.AddSaveLocation(e, remoteDir, false, true, L"Steam 云存档", dc);
                if (hasLocal) agg.AddSaveLocation(e, localDir, false, true, L"Steam 本地存档", dc);
            } while (FindNextFileW(ha, &afd));
            FindClose(ha);
        } while (FindNextFileW(hu, &ufd));
        FindClose(hu);
    }
}

void ScanEpic(const GameDatabase& db, const KnownPaths& kp, ResultAggregator& agg) {
    if (kp.programData.empty()) return;
    std::wstring mdir = kp.programData + L"\\Epic\\EpicGamesLauncher\\Data\\Manifests";
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((mdir + L"\\*.item").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    std::regex nameRe("\"DisplayName\"\\s*:\\s*\"([^\"]+)\"");
    std::regex locRe("\"InstallLocation\"\\s*:\\s*\"([^\"]+)\"");
    std::regex exeRe("\"LaunchExecutable\"\\s*:\\s*\"([^\"]+)\"");

    do {
        std::string txt = ReadSmallTextFile(mdir + L"\\" + fd.cFileName, 256 * 1024);
        if (txt.empty()) continue;
        std::smatch mName, mLoc, mExe;
        if (!std::regex_search(txt, mName, nameRe)) continue;
        std::wstring name = UnescapeVdf(mName[1].str());
        std::wstring loc = std::regex_search(txt, mLoc, locRe) ? NormalizePathW(UnescapeVdf(mLoc[1].str())) : L"";
        std::wstring exe = std::regex_search(txt, mExe, exeRe) ? UnescapeVdf(mExe[1].str()) : L"";

        const DbGame* dbg = db.FindByName(name);
        if (!dbg && !loc.empty()) {
            size_t sl = loc.find_last_of(L'\\');
            if (sl != std::wstring::npos) {
                if (auto* vec = db.FindByInstallDir(loc.substr(sl + 1)); vec && !vec->empty()) {
                    dbg = &db.games[(*vec)[0]];
                }
            }
        }
        GameEntry& e = agg.GetOrCreateByDb(dbg, name);
        if (e.install_dir.empty() && !loc.empty() && PathExistsW(loc)) e.install_dir = loc;
        if (e.exe_path.empty() && !loc.empty() && !exe.empty()) {
            std::wstring fullExe = NormalizePathW(loc + L"\\" + exe);
            if (PathExistsW(fullExe)) e.exe_path = fullExe;
        }
        agg.AddSource(e, L"Epic", true, false);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void ScanGog(const GameDatabase& db, ResultAggregator& agg) {
    HKEY hk = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\GOG.com\\Games", 0, KEY_READ, &hk) != ERROR_SUCCESS)
        return;

    wchar_t sub[256];
    for (DWORD i = 0; ; ++i) {
        DWORD len = _countof(sub);
        if (RegEnumKeyExW(hk, i, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        std::wstring fullKey = std::wstring(L"SOFTWARE\\WOW6432Node\\GOG.com\\Games\\") + sub;
        std::wstring name = ReadRegString(HKEY_LOCAL_MACHINE, fullKey, L"gameName");
        std::wstring path = NormalizePathW(ReadRegString(HKEY_LOCAL_MACHINE, fullKey, L"path"));
        std::wstring exe = NormalizePathW(ReadRegString(HKEY_LOCAL_MACHINE, fullKey, L"exe"));
        uint32_t gogId = 0;
        try { gogId = (uint32_t)std::stoul(sub); } catch (...) {}

        const DbGame* dbg = gogId ? db.FindByGogId(gogId) : nullptr;
        if (!dbg && !name.empty()) dbg = db.FindByName(name);
        if (name.empty() && !dbg) continue;

        GameEntry& e = agg.GetOrCreateByDb(dbg, name);
        if (e.install_dir.empty() && !path.empty() && PathExistsW(path)) e.install_dir = path;
        if (e.exe_path.empty() && !exe.empty() && PathExistsW(exe)) e.exe_path = exe;
        agg.AddSource(e, L"GOG", true, false);
    }
    RegCloseKey(hk);
}

void ScanUninstallRegistry(const GameDatabase& db, ResultAggregator& agg) {
    struct HivePath { HKEY root; const wchar_t* path; };
    const HivePath hives[] = {
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
        { HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
        { HKEY_CURRENT_USER,  L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall" },
    };

    for (const auto& hp : hives) {
        HKEY hk = nullptr;
        if (RegOpenKeyExW(hp.root, hp.path, 0, KEY_READ, &hk) != ERROR_SUCCESS) continue;
        wchar_t sub[256];
        for (DWORD i = 0; ; ++i) {
            DWORD len = _countof(sub);
            if (RegEnumKeyExW(hk, i, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            std::wstring subStr = sub;
            std::wstring keyPath = std::wstring(hp.path) + L"\\" + subStr;
            std::wstring dispName = ReadRegString(hp.root, keyPath, L"DisplayName");
            if (dispName.empty()) continue;

            const DbGame* dbg = nullptr;
            bool isSteam = false;
            if (subStr.rfind(L"Steam App ", 0) == 0) {
                isSteam = true;
                try {
                    uint32_t sid = (uint32_t)std::stoul(subStr.substr(10));
                    if (!IsIgnoredSteamInternalAppId(sid)) dbg = db.FindBySteamId(sid);
                } catch (...) {}
            }
            if (!dbg) dbg = db.FindByName(dispName);
            if (!dbg) continue; // Strict filter: only match known games from 52k DB!

            std::wstring installLoc = NormalizePathW(ReadRegString(hp.root, keyPath, L"InstallLocation"));
            std::wstring dispIcon = ReadRegString(hp.root, keyPath, L"DisplayIcon");
            // Strip ",0" suffix and quotes from DisplayIcon
            if (!dispIcon.empty()) {
                if (dispIcon.front() == L'"') {
                    size_t q = dispIcon.find(L'"', 1);
                    if (q != std::wstring::npos) dispIcon = dispIcon.substr(1, q - 1);
                } else {
                    size_t comma = dispIcon.rfind(L',');
                    if (comma != std::wstring::npos) dispIcon = dispIcon.substr(0, comma);
                }
                dispIcon = NormalizePathW(dispIcon);
            }

            GameEntry& e = agg.GetOrCreateByDb(dbg, dispName);
            if (e.install_dir.empty() && !installLoc.empty() && PathExistsW(installLoc)) {
                e.install_dir = installLoc;
            }
            if (e.exe_path.empty() && !dispIcon.empty() && PathExistsW(dispIcon)) {
                std::wstring low = ToLowerW(dispIcon);
                if (low.size() > 4 && (low.substr(low.size() - 4) == L".exe" || low.substr(low.size() - 4) == L".ico")) {
                    e.exe_path = dispIcon;
                }
            }

            // Detect if it's a repack/cracked install in installLoc
            std::wstring crackLabel;
            if (!e.install_dir.empty()) {
                DetectCrackAppId(e.install_dir, crackLabel);
            }
            if (!crackLabel.empty()) {
                agg.AddSource(e, crackLabel, false, true);
            } else if (isSteam) {
                agg.AddSource(e, L"Steam", true, false);
            } else {
                agg.AddSource(e, L"已安装", true, false);
            }
        }
        RegCloseKey(hk);
    }
}

void ScanCrackedSaveRoots(const GameDatabase& db, const KnownPaths& kp, const DirCache& dc, ResultAggregator& agg) {
    struct CrackRoot {
        std::wstring dir;
        std::wstring label;
        bool hasSubUserLevel; // e.g., CPY_SAVES/<user>/<appid>
    };

    std::vector<CrackRoot> roots;
    auto add = [&](const std::wstring& base, const wchar_t* rel, const wchar_t* label, bool subUser = false) {
        if (base.empty()) return;
        std::wstring full = NormalizePathW(base + L"\\" + rel);
        if (PathExistsW(full)) roots.push_back({full, label, subUser});
    };

    add(kp.publicDocs, L"Steam\\CODEX", L"学习版 (CODEX)");
    add(kp.publicDocs, L"Steam\\RUNE", L"学习版 (RUNE)");
    add(kp.publicDocs, L"OnlineFix", L"学习版 (OnlineFix)");
    add(kp.publicDocs, L"EMPRESS", L"学习版 (EMPRESS)");
    add(kp.publicDocs, L"uPlay\\CODEX", L"学习版 (uPlay/CODEX)");
    add(kp.appData, L"Goldberg SteamEmu Saves", L"学习版 (Goldberg)");
    add(kp.appData, L"GSE Saves", L"学习版 (GSE)");
    add(kp.appData, L"Steam\\CODEX", L"学习版 (CODEX)");
    add(kp.appData, L"SmartSteamEmu", L"学习版 (SSE)");
    add(kp.appData, L"FLT", L"学习版 (FLT)");
    add(kp.appData, L"SKIDROW", L"学习版 (SKIDROW)");
    add(kp.appData, L"3DMGAME", L"学习版 (3DM)");
    add(kp.appData, L"CreamAPI", L"学习版 (CreamAPI)");
    add(kp.appData, L"EMPRESS", L"学习版 (EMPRESS)");
    add(kp.appData, L"OnlineFix", L"学习版 (OnlineFix)");
    add(kp.appData, L"uPlay\\CODEX", L"学习版 (uPlay/CODEX)");
    add(kp.localAppData, L"SKIDROW", L"学习版 (SKIDROW)");
    add(kp.localAppData, L"FLT", L"学习版 (FLT)");
    add(kp.localAppData, L"Goldberg SteamEmu Saves", L"学习版 (Goldberg)");
    add(kp.documents, L"CPY_SAVES", L"学习版 (CPY)", true);
    add(kp.documents, L"CODEX", L"学习版 (CODEX)");
    add(kp.documents, L"SKIDROW", L"学习版 (SKIDROW)");
    add(kp.documents, L"3DMGAME", L"学习版 (3DM)");
    add(kp.documents, L"ALI213", L"学习版 (游侠)");
    add(kp.documents, L"EMPRESS", L"学习版 (EMPRESS)");
    add(kp.appData, L"ALI213", L"学习版 (游侠)");
    add(kp.publicDocs, L"ALI213", L"学习版 (游侠)");
    add(kp.publicDocs, L"3DMGAME", L"学习版 (3DM)");
    add(kp.localAppData, L"3DMGAME", L"学习版 (3DM)");

    auto scanLevel = [&](const std::wstring& parentDir, const std::wstring& label) {
        WIN32_FIND_DATAW fd{};
        HANDLE h = FindFirstFileW((parentDir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return;
        do {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
            if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
            std::wstring subName = fd.cFileName;
            std::wstring low = ToLowerW(subName);
            if (low == L"settings" || low == L"common" || low == L"cache") continue;

            std::wstring full = parentDir + L"\\" + subName;
            bool allDigits = !subName.empty();
            for (wchar_t c : subName) if (c < L'0' || c > L'9') { allDigits = false; break; }

            const DbGame* dbg = nullptr;
            uint32_t appid = 0;
            if (allDigits) {
                try { appid = (uint32_t)std::stoul(subName); } catch (...) {}
                if (appid > 10) dbg = db.FindBySteamId(appid);
                // Reject small year-like numbers (e.g. 2025, 2026) unless they are a real DB Steam AppID
                if (!dbg && appid < 10000) continue;
            } else {
                // Non-numeric folder inside CODEX/crack root (e.g. "2026-11-02") MUST match a real game in DB!
                dbg = db.FindByName(subName);
                if (!dbg) {
                    if (auto* vec = db.FindByInstallDir(subName); vec && !vec->empty()) {
                        dbg = &db.games[(*vec)[0]];
                    }
                }
                if (!dbg) continue;
            }

            std::wstring fallback = allDigits ? (L"Steam App " + subName) : subName;
            GameEntry& e = agg.GetOrCreateByDb(dbg, fallback);
            if (e.steam_id == 0 && appid > 10) e.steam_id = appid;
            agg.AddSource(e, L"学习版", false, true);

            // Prefer <full>\remote if it exists and is non-empty, else <full>
            std::wstring target = PathExistsW(full + L"\\remote") ? (full + L"\\remote") : full;
            agg.AddSaveLocation(e, target, false, true, label, dc);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    };

    for (const auto& cr : roots) {
        if (cr.hasSubUserLevel) {
            WIN32_FIND_DATAW fd{};
            HANDLE h = FindFirstFileW((cr.dir + L"\\*").c_str(), &fd);
            if (h == INVALID_HANDLE_VALUE) continue;
            do {
                if ((fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                    wcscmp(fd.cFileName, L".") != 0 && wcscmp(fd.cFileName, L"..") != 0) {
                    scanLevel(cr.dir + L"\\" + fd.cFileName, cr.label);
                }
            } while (FindNextFileW(h, &fd));
            FindClose(h);
        } else {
            scanLevel(cr.dir, cr.label);
        }
    }
}

// Returns true if this folder was identified as a concrete game root (so caller doesn't waste time recursing into assets)
bool InspectCandidateGameFolder(const std::wstring& fullPath, const std::wstring& folderName,
                                bool inGameContainer, const GameDatabase& db, ResultAggregator& agg) {
    if (IsLauncherRootDir(fullPath)) return false;

    std::wstring crackLabel;
    uint32_t crackAppId = DetectCrackAppId(fullPath, crackLabel);
    const DbGame* dbg = nullptr;

    if (crackAppId > 10) {
        dbg = db.FindBySteamId(crackAppId);
    }

    auto topExes = ListTopGameExes(fullPath);
    bool hasExe = !topExes.empty();

    if (!dbg) {
        std::wstring low = ToLowerW(folderName);
        if (!IsGenericFolderName(low)) {
            if (hasExe || !crackLabel.empty()) {
                if (auto* vec = db.FindByInstallDir(folderName); vec && !vec->empty()) {
                    dbg = &db.games[(*vec)[0]];
                }
                if (!dbg) {
                    dbg = db.FindByName(folderName);
                }
            }
        }
    }

    // Try matching game via executable filename (catches Chinese Pinyin folder names like SiWangKongJian2 -> deadspace2.exe!)
    if (!dbg && hasExe) {
        dbg = MatchDbByExes(topExes, db);
    }

    // Generic fallback for Galgames / Chinese fan-translated repacks inside game containers (e.g. Summer Pockets REFLECTION BLUE + save_chs)
    bool hasLocalSave = false;
    if (!dbg && inGameContainer && hasExe && !IsGenericFolderName(ToLowerW(folderName))) {
        hasLocalSave = HasNonEmptyLocalSaveSubdir(fullPath);
    }

    if (!dbg && crackAppId == 0 && !hasLocalSave) {
        return false;
    }

    // Avoid falsely flagging a wrapper dir that only contains a subfolder with the same name and no exe/crack
    if (!hasExe && crackAppId == 0 && crackLabel.empty()) {
        return false;
    }

    std::wstring fallback = dbg ? dbg->name : folderName;
    GameEntry& e = agg.GetOrCreateByDb(dbg, fallback);
    if (e.steam_id == 0 && crackAppId > 10) e.steam_id = crackAppId;
    bool sameLegitInstall = e.is_legit && !e.install_dir.empty() &&
                            _wcsicmp(e.install_dir.c_str(), fullPath.c_str()) == 0;
    if (e.install_dir.empty()) e.install_dir = fullPath;

    // Don't taint an already-detected legit Steam/Epic/GOG install as 学习版 unless a crack INI/marker exists
    if (!sameLegitInstall || !crackLabel.empty()) {
        agg.AddSource(e, L"学习版", false, true);
    }
    return true;
}

bool IsLikelyGameContainerName(const std::wstring& low) {
    return low.find(L"game") != std::wstring::npos ||
           low.find(L"游戏") != std::wstring::npos ||
           low.find(L"单机") != std::wstring::npos ||
           low.find(L"gal") != std::wstring::npos ||
           low.find(L"repack") != std::wstring::npos ||
           low.find(L"download") != std::wstring::npos ||
           low.find(L"baidunetdisk") != std::wstring::npos ||
           low.find(L"steam") != std::wstring::npos ||
           low.find(L"gog") != std::wstring::npos ||
           low.find(L"epic") != std::wstring::npos ||
           low.find(L"xbox") != std::wstring::npos ||
           low.find(L"3dm") != std::wstring::npos ||
           low.find(L"ali213") != std::wstring::npos ||
           low.find(L"crack") != std::wstring::npos;
}

void ScanDirectoryForGames(const std::wstring& root, int maxDepth, bool inGameContainer,
                           const GameDatabase& db, ResultAggregator& agg,
                           uint32_t& visitedCount, int depth = 0) {
    if (depth > maxDepth || visitedCount > 4000) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((root + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;

    do {
        if (visitedCount > 4000) break;
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_REPARSE_POINT | FILE_ATTRIBUTE_SYSTEM)) continue;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;

        std::wstring name = fd.cFileName;
        std::wstring low = ToLowerW(name);
        if (IsIgnoredAssetSubdir(low)) continue;

        ++visitedCount;
        std::wstring full = (root.back() == L'\\') ? (root + name) : (root + L"\\" + name);
        bool childInContainer = inGameContainer || IsLikelyGameContainerName(low);

        bool matchedGame = InspectCandidateGameFolder(full, name, childInContainer, db, agg);
        if (matchedGame) {
            // Stop recursing inside an already-matched game root so we don't traverse assets!
            continue;
        }

        // Inside a known game/download container (e.g. E:\GAME\BaiduNetdiskDownload\...), allow deeper recursion up to depth 5!
        int effMaxDepth = childInContainer ? std::max(maxDepth, 5) : maxDepth;
        if (depth < effMaxDepth) {
            if (childInContainer || depth == 0) {
                ScanDirectoryForGames(full, effMaxDepth, childInContainer, db, agg, visitedCount, depth + 1);
            }
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

void ScanPortableAndCustomDirs(const GameDatabase& db, const ScanOptions& opts, ResultAggregator& agg) {
    if (opts.scan_fixed_drives_shallow) {
        DWORD drives = GetLogicalDrives();
        for (int i = 0; i < 26; ++i) {
            if (!(drives & (1u << i))) continue;
            wchar_t root[4] = { (wchar_t)(L'A' + i), L':', L'\\', L'\0' };
            UINT dt = GetDriveTypeW(root);
            if (dt != DRIVE_FIXED && dt != DRIVE_REMOVABLE) continue;
            uint32_t visited = 0;
            ScanDirectoryForGames(root, 1, false, db, agg, visited, 0);
        }
    }
    for (const auto& dir : opts.custom_dirs) {
        if (!dir.empty() && PathExistsW(dir)) {
            uint32_t visited = 0;
            ScanDirectoryForGames(NormalizePathW(dir), 5, true, db, agg, visited, 0);
        }
    }
}

void ApplyDbRulesForEntry(const DbGame& dbg, GameEntry& e, const KnownPaths& kp,
                          const DirCache& dc, ResultAggregator& agg, bool allowBase) {
    for (const auto& rule : dbg.files) {
        bool isBaseRule = rule.path.rfind(L"<base>", 0) == 0;
        if (isBaseRule && (!allowBase || e.install_dir.empty())) continue;

        std::vector<MatchedPath> matches;
        ResolveRule(rule, kp, dc, e.install_dir, matches);
        if (matches.empty()) continue;

        bool isSave = (rule.flags & 1) != 0;
        std::wstring tag = isSave ? L"主存档" : L"配置文件";

        // Collapse wildcard file matches inside the same directory into that directory
        bool ruleHasWildcard = HasAnyWildcard(rule.path);
        std::unordered_set<std::wstring> addedDirs;

        for (const auto& mp : matches) {
            if (mp.is_file && ruleHasWildcard) {
                std::wstring parent = ParentDirW(mp.path);
                if (!parent.empty() && !dc.IsForbiddenRoot(parent)) {
                    std::wstring plow = ToLowerW(parent);
                    if (addedDirs.insert(plow).second) {
                        agg.AddSaveLocation(e, parent, false, isSave, tag, dc);
                    }
                    continue;
                }
            }
            agg.AddSaveLocation(e, mp.path, mp.is_file, isSave, tag, dc);
        }
    }
}

void ApplyFallbackInstallSaves(GameEntry& e, const DirCache& dc, ResultAggregator& agg) {
    if (e.install_dir.empty() || !e.saves.empty()) return;
    const wchar_t* commonSubdirs[] = {
        L"\\Saves", L"\\Save", L"\\SaveGames", L"\\SaveData",
        L"\\Saved\\SaveGames", L"\\save_chs", L"\\save_cn", L"\\save_zh",
        L"\\savedata_zh", L"\\savedata_chs", L"\\savedata_cn", L"\\savedata_en",
        L"\\save_jp", L"\\save_en", L"\\players2\\save", L"\\players\\save",
        L"\\Profile\\Saves", L"\\Profile", L"\\Profiles", L"\\UserData",
        L"\\3DMGAME", L"\\DMGAME", L"\\ALI213\\Storage"
    };
    for (const auto* rel : commonSubdirs) {
        std::wstring cand = e.install_dir + rel;
        bool isDir = false;
        if (PathExistsW(cand, &isDir) && isDir) {
            agg.AddSaveLocation(e, cand, false, true, L"游戏目录存档", dc);
        }
    }
}

// Fast reverse scan over all 52,002 games using DirCache O(1) pre-filtering
void ReverseScanAllDbRules(const GameDatabase& db, const KnownPaths& kp, const DirCache& dc, ResultAggregator& agg) {
    for (const auto& dbg : db.games) {
        if (dbg.files.empty()) continue;

        // If already detected via platform/portable scanner, we'll also process its rules (including <base>) in next pass
        auto itExisting = agg.DbMap().find(dbg.id);
        if (itExisting != agg.DbMap().end()) continue;

        // For reverse-only discovery (game not explicitly detected as installed),
        // require at least one non-config (save) rule match to avoid generic config-only false positives!
        std::vector<std::pair<MatchedPath, const DbFileRule*>> found;

        for (const auto& rule : dbg.files) {
            if (!(rule.flags & 1)) continue; // save-tagged rules only for unknown/reverse-discovered games
            if (rule.path.rfind(L"<base>", 0) == 0) continue;
            if (rule.path.rfind(L"<root>", 0) == 0) continue; // Steam userdata already scanned cleanly
            // Skip overly broad rules with < 2 concrete path segments after root
            auto segs = SplitRuleSegments(rule.path);
            if (segs.size() < 2) continue;
            if (segs.size() == 2 && (HasAnyWildcard(segs[1]) || segs[1] == L"<storeUserId>")) continue;

            std::vector<MatchedPath> matches;
            ResolveRule(rule, kp, dc, {}, matches);
            for (auto& m : matches) {
                // Skip if matched directory is a forbidden generic root
                if (!m.is_file && dc.IsForbiddenRoot(m.path)) continue;
                found.emplace_back(std::move(m), &rule);
            }
        }

        if (found.empty()) continue;

        // Create entry only if at least one match actually contains non-empty files!
        GameEntry temp;
        temp.name = dbg.name;
        temp.zh_alias = dbg.zh_alias;
        temp.steam_id = dbg.steam_id;
        temp.gog_id = dbg.gog_id;

        bool anyValid = false;
        std::unordered_set<std::wstring> addedDirs;
        for (const auto& [mp, rulePtr] : found) {
            bool ruleHasWildcard = HasAnyWildcard(rulePtr->path);
            std::wstring targetPath = mp.path;
            bool isFile = mp.is_file;
            if (isFile && ruleHasWildcard) {
                std::wstring parent = ParentDirW(mp.path);
                if (!parent.empty() && !dc.IsForbiddenRoot(parent)) {
                    targetPath = parent;
                    isFile = false;
                }
            }
            if (!isFile && dc.IsForbiddenRoot(targetPath)) continue;
            uint64_t b = 0, mt = 0;
            uint32_t fc = 0;
            MeasurePath(targetPath, isFile, b, mt, fc);
            if (fc > 0) {
                anyValid = true;
                break;
            }
        }

        if (anyValid) {
            GameEntry& e = agg.GetOrCreateByDb(&dbg);
            agg.AddSource(e, L"残留存档", false, false);
            ApplyDbRulesForEntry(dbg, e, kp, dc, agg, false);
        }
    }
}

} // namespace

ScanResult RunFullScan(const GameDatabase& db, const ScanOptions& opts) {
    ULONGLONG t0 = GetTickCount64();

    KnownPaths kp = GatherKnownPaths();
    DirCache dc;
    dc.Build(kp);

    ResultAggregator agg(db);

    // 1. Positive discovery: legit platforms + Windows Uninstall + cracked save roots + portable dirs
    ScanSteam(db, kp, dc, agg);
    ScanEpic(db, kp, agg);
    ScanGog(db, agg);
    ScanUninstallRegistry(db, agg);
    ScanCrackedSaveRoots(db, kp, dc, agg);
    ScanPortableAndCustomDirs(db, opts, agg);

    // 2. Apply full DB rules (including <base> install_dir rules!) to all positively discovered games
    for (const auto& [dbId, entryIdx] : agg.DbMap()) {
        ApplyDbRulesForEntry(db.games[dbId], agg.Entries()[entryIdx], kp, dc, agg, true);
    }
    for (auto& e : agg.Entries()) {
        ApplyFallbackInstallSaves(e, dc, agg);
    }

    // 3. Fast reverse scan across all 52,002 DB games to catch any unindexed/deleted/portable game saves!
    ReverseScanAllDbRules(db, kp, dc, agg);

    ScanResult res;
    res.games = agg.Finalize(opts.include_games_without_saves);
    res.total_save_bytes = 0;
    for (const auto& g : res.games) res.total_save_bytes += g.total_save_size;
    res.elapsed_ms = (uint32_t)(GetTickCount64() - t0);
    res.db_game_count = (uint32_t)db.games.size();
    return res;
}

void OpenSaveLocationInExplorer(const SaveLocation& loc) {
    if (loc.path.empty()) return;
    if (loc.is_file) {
        std::wstring args = L"/select,\"" + loc.path + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    } else {
        std::wstring args = L"\"" + loc.path + L"\"";
        ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    }
}

void OpenFolderInExplorer(const std::wstring& dirPath) {
    if (dirPath.empty()) return;
    std::wstring args = L"\"" + dirPath + L"\"";
    ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
}
