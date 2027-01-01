#include "zip_backup.h"
#include <shlobj.h>
#include <shellapi.h>
#include <knownfolders.h>
#include <zlib.h>
#include <cstring>

namespace {

struct ZipEntryMeta {
    std::string name_utf8;
    uint32_t crc32 = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint16_t method = 8; // deflate
    uint16_t mod_time = 0;
    uint16_t mod_date = 0;
    uint32_t local_header_offset = 0;
};

void FileTimeToDos(const FILETIME& ft, uint16_t& dosDate, uint16_t& dosTime) {
    FILETIME localFt{};
    if (FileTimeToLocalFileTime(&ft, &localFt)) {
        WORD d = 0, t = 0;
        if (FileTimeToDosDateTime(&localFt, &d, &t)) {
            dosDate = d;
            dosTime = t;
            return;
        }
    }
    dosDate = (2026 - 1980) << 9 | (1 << 5) | 1;
    dosTime = 0;
}

bool WriteAll(HANDLE h, const void* buf, size_t len) {
    const uint8_t* p = static_cast<const uint8_t*>(buf);
    while (len > 0) {
        DWORD chunk = (len > 64 * 1024 * 1024) ? (64 * 1024 * 1024) : (DWORD)len;
        DWORD written = 0;
        if (!WriteFile(h, p, chunk, &written, nullptr) || written != chunk) return false;
        p += written;
        len -= written;
    }
    return true;
}

template <typename T>
void AppendVal(std::vector<uint8_t>& v, T val) {
    size_t off = v.size();
    v.resize(off + sizeof(T));
    std::memcpy(v.data() + off, &val, sizeof(T));
}

template <typename T>
bool ReadVal(const uint8_t* buf, size_t size, size_t off, T& out) {
    if (off + sizeof(T) > size) return false;
    std::memcpy(&out, buf + off, sizeof(T));
    return true;
}

bool EnsureDirectoryTree(const std::wstring& dirPath) {
    return EnsureDirectoryTreeW(dirPath);
}

std::wstring PathLeafW(const std::wstring& p) {
    size_t sl = p.find_last_of(L"\\/");
    return (sl == std::wstring::npos) ? p : p.substr(sl + 1);
}

std::wstring PathParentW(const std::wstring& p) {
    size_t sl = p.find_last_of(L"\\/");
    if (sl == std::wstring::npos || sl <= 2) return {};
    return p.substr(0, sl);
}

bool AddFileToZip(HANDLE hZip, uint64_t& curOffset, const std::wstring& diskPath,
                  const std::string& zipRelPath, std::vector<ZipEntryMeta>& metas) {
    HANDLE hf = CreateFileW(diskPath.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                            nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hf == INVALID_HANDLE_VALUE) return false;

    LARGE_INTEGER li{};
    FILETIME mtime{};
    GetFileSizeEx(hf, &li);
    GetFileTime(hf, nullptr, nullptr, &mtime);

    if (li.QuadPart < 0 || li.QuadPart > 256LL * 1024 * 1024) {
        CloseHandle(hf);
        return false;
    }

    std::vector<uint8_t> raw((size_t)li.QuadPart);
    if (!raw.empty()) {
        DWORD rd = 0;
        if (!ReadFile(hf, raw.data(), (DWORD)raw.size(), &rd, nullptr) || rd != raw.size()) {
            CloseHandle(hf);
            return false;
        }
    }
    CloseHandle(hf);

    uint32_t crc = (uint32_t)crc32(0L, Z_NULL, 0);
    if (!raw.empty()) {
        crc = (uint32_t)crc32(crc, raw.data(), (uInt)raw.size());
    }

    std::vector<uint8_t> comp;
    uint16_t method = 0;
    if (!raw.empty()) {
        z_stream zs{};
        if (deflateInit2(&zs, Z_DEFAULT_COMPRESSION, Z_DEFLATED, -15, 8, Z_DEFAULT_STRATEGY) == Z_OK) {
            comp.resize(deflateBound(&zs, (uLong)raw.size()) + 16);
            zs.next_in = raw.data();
            zs.avail_in = (uInt)raw.size();
            zs.next_out = comp.data();
            zs.avail_out = (uInt)comp.size();
            int rc = deflate(&zs, Z_FINISH);
            deflateEnd(&zs);
            if (rc == Z_STREAM_END && zs.total_out < raw.size()) {
                comp.resize(zs.total_out);
                method = 8;
            } else {
                comp = raw;
                method = 0;
            }
        } else {
            comp = raw;
            method = 0;
        }
    }

    ZipEntryMeta meta;
    meta.name_utf8 = zipRelPath;
    meta.crc32 = crc;
    meta.uncomp_size = (uint32_t)raw.size();
    meta.comp_size = (uint32_t)comp.size();
    meta.method = method;
    FileTimeToDos(mtime, meta.mod_date, meta.mod_time);
    meta.local_header_offset = (uint32_t)curOffset;

    std::vector<uint8_t> lh;
    AppendVal<uint32_t>(lh, 0x04034b50);
    AppendVal<uint16_t>(lh, 20);
    AppendVal<uint16_t>(lh, 0x0800); // UTF-8 flag
    AppendVal<uint16_t>(lh, meta.method);
    AppendVal<uint16_t>(lh, meta.mod_time);
    AppendVal<uint16_t>(lh, meta.mod_date);
    AppendVal<uint32_t>(lh, meta.crc32);
    AppendVal<uint32_t>(lh, meta.comp_size);
    AppendVal<uint32_t>(lh, meta.uncomp_size);
    AppendVal<uint16_t>(lh, (uint16_t)meta.name_utf8.size());
    AppendVal<uint16_t>(lh, 0);
    lh.insert(lh.end(), meta.name_utf8.begin(), meta.name_utf8.end());

    if (!WriteAll(hZip, lh.data(), lh.size())) return false;
    if (!comp.empty() && !WriteAll(hZip, comp.data(), comp.size())) return false;

    curOffset += lh.size() + comp.size();
    metas.push_back(std::move(meta));
    return true;
}

void CollectDirFiles(const std::wstring& dir, const std::wstring& prefix,
                     std::vector<std::pair<std::wstring, std::string>>& out, int depth = 0) {
    if (depth > 16 || out.size() > 10000) return;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        std::wstring full = dir + L"\\" + fd.cFileName;
        std::wstring rel = prefix.empty() ? std::wstring(fd.cFileName) : (prefix + L"/" + fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                CollectDirFiles(full, rel, out, depth + 1);
            }
        } else {
            out.emplace_back(full, WideToUtf8(rel));
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

struct ParsedZipItem {
    std::wstring rel_path; // Normalized with '/'
    uint16_t method = 0;
    uint32_t comp_size = 0;
    uint32_t uncomp_size = 0;
    uint32_t crc = 0;
    uint32_t local_off = 0;
};

bool IsSafeRelPath(const std::wstring& rel) {
    if (rel.empty()) return false;
    if (rel.front() == L'/' || rel.front() == L'\\' || rel.find(L':') != std::wstring::npos) return false;
    // Reject any ".." segment (Zip Slip protection)
    size_t start = 0;
    while (start < rel.size()) {
        size_t pos = rel.find_first_of(L"/\\", start);
        std::wstring seg = (pos == std::wstring::npos) ? rel.substr(start) : rel.substr(start, pos - start);
        if (seg == L"..") return false;
        if (pos == std::wstring::npos) break;
        start = pos + 1;
    }
    return true;
}

std::wstring AnsiOrUtf8ToWide(const std::string& s, bool isUtf8) {
    if (isUtf8) return Utf8ToWide(s);
    // Try UTF-8 first, fallback to system ANSI codepage (for legacy Windows ZIPs)
    int len = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), nullptr, 0);
    if (len > 0) {
        std::wstring out(len, L'\0');
        MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, s.data(), (int)s.size(), out.data(), len);
        return out;
    }
    len = MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), nullptr, 0);
    if (len <= 0) return {};
    std::wstring out(len, L'\0');
    MultiByteToWideChar(CP_ACP, 0, s.data(), (int)s.size(), out.data(), len);
    return out;
}

} // namespace

std::wstring GetDefaultBackupDir() {
    PWSTR p = nullptr;
    std::wstring docs;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Documents, 0, nullptr, &p)) && p) {
        docs = NormalizePathW(p);
        CoTaskMemFree(p);
    }
    if (docs.empty()) {
        wchar_t prof[MAX_PATH * 2]{};
        if (GetEnvironmentVariableW(L"USERPROFILE", prof, _countof(prof))) {
            docs = NormalizePathW(std::wstring(prof) + L"\\Documents");
        }
    }
    return docs.empty() ? L"SaveFinder Backups" : (docs + L"\\SaveFinder Backups");
}

std::wstring SanitizeFilenameW(const std::wstring& name) {
    std::wstring out;
    out.reserve(name.size());
    for (wchar_t ch : name) {
        if (wcschr(L"\\/:*?\"<>|", ch) == nullptr && ch >= 32) {
            out.push_back(ch);
        }
    }
    while (!out.empty() && (out.back() == L' ' || out.back() == L'.')) out.pop_back();
    return out.empty() ? L"GameSave" : out;
}

bool BackupGameSavesToZip(const GameEntry& game, const std::wstring& zipPath, std::wstring& errorMsg) {
    if (game.saves.empty()) {
        errorMsg = L"该游戏没有检测到可备份的存档路径。";
        return false;
    }

    std::wstring parentDir = PathParentW(zipPath);
    if (!parentDir.empty()) EnsureDirectoryTree(parentDir);

    std::vector<std::pair<std::wstring, std::string>> files;
    for (size_t i = 0; i < game.saves.size(); ++i) {
        const auto& loc = game.saves[i];
        std::wstring folderPrefix;
        if (game.saves.size() > 1) {
            wchar_t buf[32];
            swprintf_s(buf, L"save_%zu", i + 1);
            folderPrefix = buf;
        }
        if (loc.is_file) {
            std::wstring fname = PathLeafW(loc.path);
            std::wstring rel = folderPrefix.empty() ? fname : (folderPrefix + L"/" + fname);
            files.emplace_back(loc.path, WideToUtf8(rel));
        } else {
            std::wstring leaf = PathLeafW(loc.path);
            if (leaf.empty()) leaf = L"saves";
            std::wstring rel = folderPrefix.empty() ? leaf : (folderPrefix + L"/" + leaf);
            CollectDirFiles(loc.path, rel, files);
        }
    }

    if (files.empty()) {
        errorMsg = L"存档目录为空，没有文件需要备份。";
        return false;
    }

    HANDLE hZip = CreateFileW(zipPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hZip == INVALID_HANDLE_VALUE) {
        errorMsg = L"无法创建 ZIP 文件，请检查目标路径权限。";
        return false;
    }

    std::vector<ZipEntryMeta> metas;
    metas.reserve(files.size());
    uint64_t curOffset = 0;
    for (const auto& [diskPath, relPath] : files) {
        AddFileToZip(hZip, curOffset, diskPath, relPath, metas);
    }

    uint32_t cdOffset = (uint32_t)curOffset;
    std::vector<uint8_t> cd;
    for (const auto& m : metas) {
        AppendVal<uint32_t>(cd, 0x02014b50);
        AppendVal<uint16_t>(cd, 20);
        AppendVal<uint16_t>(cd, 20);
        AppendVal<uint16_t>(cd, 0x0800);
        AppendVal<uint16_t>(cd, m.method);
        AppendVal<uint16_t>(cd, m.mod_time);
        AppendVal<uint16_t>(cd, m.mod_date);
        AppendVal<uint32_t>(cd, m.crc32);
        AppendVal<uint32_t>(cd, m.comp_size);
        AppendVal<uint32_t>(cd, m.uncomp_size);
        AppendVal<uint16_t>(cd, (uint16_t)m.name_utf8.size());
        AppendVal<uint16_t>(cd, 0);
        AppendVal<uint16_t>(cd, 0);
        AppendVal<uint16_t>(cd, 0);
        AppendVal<uint16_t>(cd, 0);
        AppendVal<uint32_t>(cd, 0);
        AppendVal<uint32_t>(cd, m.local_header_offset);
        cd.insert(cd.end(), m.name_utf8.begin(), m.name_utf8.end());
    }

    std::vector<uint8_t> eocd;
    AppendVal<uint32_t>(eocd, 0x06054b50);
    AppendVal<uint16_t>(eocd, 0);
    AppendVal<uint16_t>(eocd, 0);
    AppendVal<uint16_t>(eocd, (uint16_t)metas.size());
    AppendVal<uint16_t>(eocd, (uint16_t)metas.size());
    AppendVal<uint32_t>(eocd, (uint32_t)cd.size());
    AppendVal<uint32_t>(eocd, cdOffset);
    AppendVal<uint16_t>(eocd, 0);

    bool ok = WriteAll(hZip, cd.data(), cd.size()) && WriteAll(hZip, eocd.data(), eocd.size());
    CloseHandle(hZip);
    if (!ok) {
        errorMsg = L"写入 ZIP 文件时发生错误。";
        return false;
    }
    return true;
}

bool RestoreGameSavesFromZip(const GameEntry& game, const std::wstring& zipPath,
                             int& outRestoredCount, std::wstring& errorMsg) {
    outRestoredCount = 0;
    const SaveLocation* primary = game.primary_save();
    if (!primary) {
        errorMsg = L"该游戏没有目标存档目录，无法还原。";
        return false;
    }

    HANDLE hZip = CreateFileW(zipPath.c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (hZip == INVALID_HANDLE_VALUE) {
        errorMsg = L"无法打开所选 ZIP 文件。";
        return false;
    }
    LARGE_INTEGER li{};
    if (!GetFileSizeEx(hZip, &li) || li.QuadPart < 22 || li.QuadPart > 512LL * 1024 * 1024) {
        CloseHandle(hZip);
        errorMsg = L"ZIP 文件无效或体积超过限制 (512 MB)。";
        return false;
    }
    std::vector<uint8_t> buf((size_t)li.QuadPart);
    DWORD rd = 0;
    BOOL okRead = ReadFile(hZip, buf.data(), (DWORD)buf.size(), &rd, nullptr);
    CloseHandle(hZip);
    if (!okRead || rd != buf.size()) {
        errorMsg = L"读取 ZIP 文件失败。";
        return false;
    }

    // Locate EOCD signature 0x06054b50 from tail
    size_t eocdPos = std::wstring::npos;
    size_t minSearch = (buf.size() > 65557) ? (buf.size() - 65557) : 0;
    for (size_t i = buf.size() - 22; ; --i) {
        uint32_t sig = 0;
        ReadVal(buf.data(), buf.size(), i, sig);
        if (sig == 0x06054b50) {
            eocdPos = i;
            break;
        }
        if (i == minSearch) break;
    }
    if (eocdPos == std::wstring::npos) {
        errorMsg = L"所选文件不是有效的 ZIP 压缩包。";
        return false;
    }

    uint16_t entryCount = 0;
    uint32_t cdSize = 0, cdOff = 0;
    ReadVal(buf.data(), buf.size(), eocdPos + 10, entryCount);
    ReadVal(buf.data(), buf.size(), eocdPos + 12, cdSize);
    ReadVal(buf.data(), buf.size(), eocdPos + 16, cdOff);

    if ((size_t)cdOff + cdSize > buf.size()) {
        errorMsg = L"ZIP 索引区损坏。";
        return false;
    }

    std::vector<ParsedZipItem> items;
    size_t pos = cdOff;
    for (uint16_t i = 0; i < entryCount && pos + 46 <= buf.size(); ++i) {
        uint32_t sig = 0;
        ReadVal(buf.data(), buf.size(), pos, sig);
        if (sig != 0x02014b50) break;

        uint16_t flags = 0, method = 0, nameLen = 0, extraLen = 0, cmtLen = 0;
        uint32_t crc = 0, compSz = 0, uncompSz = 0, localOff = 0;
        ReadVal(buf.data(), buf.size(), pos + 8, flags);
        ReadVal(buf.data(), buf.size(), pos + 10, method);
        ReadVal(buf.data(), buf.size(), pos + 16, crc);
        ReadVal(buf.data(), buf.size(), pos + 20, compSz);
        ReadVal(buf.data(), buf.size(), pos + 24, uncompSz);
        ReadVal(buf.data(), buf.size(), pos + 28, nameLen);
        ReadVal(buf.data(), buf.size(), pos + 30, extraLen);
        ReadVal(buf.data(), buf.size(), pos + 32, cmtLen);
        ReadVal(buf.data(), buf.size(), pos + 42, localOff);

        if (pos + 46 + nameLen > buf.size()) break;
        std::string rawName(reinterpret_cast<const char*>(buf.data() + pos + 46), nameLen);
        pos += 46 + nameLen + extraLen + cmtLen;

        if (!rawName.empty() && (rawName.back() == '/' || rawName.back() == '\\')) continue; // dir entry

        std::wstring wname = AnsiOrUtf8ToWide(rawName, (flags & 0x0800) != 0);
        for (auto& ch : wname) if (ch == L'\\') ch = L'/';
        if (!IsSafeRelPath(wname)) continue;

        items.push_back({wname, method, compSz, uncompSz, crc, localOff});
    }

    if (items.empty()) {
        errorMsg = L"ZIP 压缩包内没有可还原的文件。";
        return false;
    }

    // Detect if this is a SaveFinder multi-location backup ("save_1/...", "save_2/...")
    bool hasMultiPrefix = false;
    for (const auto& it : items) {
        if (it.rel_path.rfind(L"save_1/", 0) == 0) {
            hasMultiPrefix = true;
            break;
        }
    }

    for (const auto& it : items) {
        if (it.method != 0 && it.method != 8) continue;
        if (it.local_off + 30 > buf.size()) continue;
        uint32_t lsig = 0;
        uint16_t lNameLen = 0, lExtraLen = 0;
        ReadVal(buf.data(), buf.size(), it.local_off, lsig);
        if (lsig != 0x04034b50) continue;
        ReadVal(buf.data(), buf.size(), it.local_off + 26, lNameLen);
        ReadVal(buf.data(), buf.size(), it.local_off + 28, lExtraLen);
        size_t dataOff = (size_t)it.local_off + 30 + lNameLen + lExtraLen;
        if (dataOff + it.comp_size > buf.size()) continue;

        // Decompress payload
        std::vector<uint8_t> outBytes;
        if (it.method == 0) {
            outBytes.assign(buf.data() + dataOff, buf.data() + dataOff + it.comp_size);
        } else {
            outBytes.resize(it.uncomp_size);
            if (it.uncomp_size > 0) {
                z_stream zs{};
                if (inflateInit2(&zs, -15) != Z_OK) continue;
                zs.next_in = const_cast<Bytef*>(buf.data() + dataOff);
                zs.avail_in = it.comp_size;
                zs.next_out = outBytes.data();
                zs.avail_out = it.uncomp_size;
                int rc = inflate(&zs, Z_FINISH);
                inflateEnd(&zs);
                if (rc != Z_STREAM_END && rc != Z_OK) continue;
                outBytes.resize(zs.total_out);
            }
        }

        // Determine target destination path on disk
        const SaveLocation* targetLoc = primary;
        std::wstring subRel = it.rel_path;

        if (hasMultiPrefix && subRel.rfind(L"save_", 0) == 0) {
            size_t sl = subRel.find(L'/');
            if (sl != std::wstring::npos && sl > 5) {
                try {
                    size_t idx = std::stoul(subRel.substr(5, sl - 5));
                    if (idx >= 1 && idx <= game.saves.size()) {
                        targetLoc = &game.saves[idx - 1];
                        subRel = subRel.substr(sl + 1);
                    }
                } catch (...) {}
            }
        }

        std::wstring destFull;
        if (targetLoc->is_file) {
            std::wstring parent = PathParentW(targetLoc->path);
            destFull = parent.empty() ? targetLoc->path : NormalizePathW(parent + L"\\" + PathLeafW(subRel));
        } else {
            // If ZIP entry starts with the target directory's leaf name (SaveFinder's own format), strip it
            std::wstring leaf = PathLeafW(targetLoc->path);
            std::wstring leafPrefix = leaf + L"/";
            if (!leaf.empty() && subRel.size() > leafPrefix.size() &&
                _wcsnicmp(subRel.c_str(), leafPrefix.c_str(), leafPrefix.size()) == 0) {
                subRel = subRel.substr(leafPrefix.size());
            }
            destFull = NormalizePathW(targetLoc->path + L"\\" + subRel);
        }

        std::wstring destParent = PathParentW(destFull);
        if (!destParent.empty()) EnsureDirectoryTree(destParent);

        HANDLE hOut = CreateFileW(destFull.c_str(), GENERIC_WRITE, 0, nullptr,
                                  CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        if (hOut != INVALID_HANDLE_VALUE) {
            bool okW = outBytes.empty() || WriteAll(hOut, outBytes.data(), outBytes.size());
            CloseHandle(hOut);
            if (okW) ++outRestoredCount;
        }
    }

    if (outRestoredCount == 0) {
        errorMsg = L"未能成功还原任何文件（请确认文件未被游戏占用）。";
        return false;
    }
    return true;
}

bool RecycleGameSaves(HWND hwndOwner, const GameEntry& game, std::wstring& errorMsg) {
    if (game.saves.empty()) {
        errorMsg = L"该游戏没有可清理的存档路径。";
        return false;
    }

    // Build double-null-terminated list of existing paths for SHFileOperationW
    std::wstring doubleNull;
    for (const auto& loc : game.saves) {
        if (PathExistsW(loc.path)) {
            doubleNull += NormalizePathW(loc.path);
            doubleNull.push_back(L'\0');
        }
    }
    if (doubleNull.empty()) {
        errorMsg = L"存档路径已不存在，请刷新列表。";
        return false;
    }
    doubleNull.push_back(L'\0');

    SHFILEOPSTRUCTW op{};
    op.hwnd = hwndOwner;
    op.wFunc = FO_DELETE;
    op.pFrom = doubleNull.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;

    int rc = SHFileOperationW(&op);
    if (rc != 0 || op.fAnyOperationsAborted) {
        errorMsg = L"部分或全部存档未能移入回收站（可能正在被游戏占用或权限不足）。";
        return false;
    }
    return true;
}
