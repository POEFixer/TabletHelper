// FileUtil.h - small, exception-free helpers around one settings file, as in Auto My
// Aim and Pick My Loot.
//
// - Paths are std::filesystem::path, so a Unicode user folder works.
// - ReadTextFileChecked tells a missing file from one that exists but cannot be read
//   (locked by a backup or sync tool, too large).
// - WriteTextFileAtomic writes "<name>.tmp" next to the target and swaps it in: a
//   crash mid-write leaves the previous file intact.
// - SaveGuard keeps a file that could not be read or parsed from being replaced by the
//   defaults.
#pragma once

#include <Windows.h>

#include <cstdio>
#include <filesystem>
#include <string>
#include <system_error>

namespace PfIo {

enum class ReadStatus { Ok, Missing, Unreadable };

// Ok: `out` holds the whole file. Missing: there is no file (or folder) at the path.
// Unreadable: something is there but could not be read in full - opened exclusively
// by another program, a folder, a read error or larger than any config can be. A
// caller must not treat Unreadable as "no settings yet".
inline ReadStatus ReadTextFileChecked(const std::filesystem::path& path, std::string& out) {
    out.clear();
    FILE* f = nullptr;
    if (_wfopen_s(&f, path.c_str(), L"rb") != 0 || !f) {
        if (::GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
            const DWORD err = ::GetLastError();
            if (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND) return ReadStatus::Missing;
        }
        return ReadStatus::Unreadable;
    }
    char buf[16384];
    size_t n = 0;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) {
        out.append(buf, n);
        if (out.size() > (64u << 20)) {  // a config is never this large: refuse garbage
            std::fclose(f);
            out.clear();
            return ReadStatus::Unreadable;
        }
    }
    const bool failed = std::ferror(f) != 0;
    std::fclose(f);
    if (failed) {
        out.clear();
        return ReadStatus::Unreadable;
    }
    return ReadStatus::Ok;
}

// Copies the file to "<name><suffix>" next to it (an older copy is replaced), so the
// user can recover it by hand.
inline bool KeepCopy(const std::filesystem::path& path, const wchar_t* suffix) {
    std::filesystem::path copy = path;
    copy += suffix;
    return ::CopyFileW(path.c_str(), copy.c_str(), FALSE) != FALSE;
}

inline bool WriteTextFileAtomic(const std::filesystem::path& path, const std::string& text) {
    std::error_code ec;
    if (path.has_parent_path()) std::filesystem::create_directories(path.parent_path(), ec);
    std::filesystem::path tmp = path;
    tmp += L".tmp";
    FILE* f = nullptr;
    if (_wfopen_s(&f, tmp.c_str(), L"wb") != 0 || !f) return false;
    const bool written = std::fwrite(text.data(), 1, text.size(), f) == text.size();
    const bool flushed = std::fflush(f) == 0;
    std::fclose(f);
    if (!written || !flushed ||
        !::MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        ::DeleteFileW(tmp.c_str());
        return false;
    }
    return true;
}

// How loading a settings file went.
enum class LoadStatus {
    Missing,     // no file yet: the defaults are used and may be written
    Loaded,      // read and parsed (a single bad field falls back on its own)
    Unreadable,  // the file exists but could not be read: kept untouched
    Corrupt,     // read but not valid JSON: copied to .corrupt, kept untouched
};

// Write gate for a settings file. After an Unreadable or Corrupt load the plugin runs
// on the defaults. They are not written until the user changes a setting, an
// Unreadable file is meanwhile read again (ShouldRetryLoad), and the first write
// copies the file aside: ".unreadable" or ".corrupt".
class SaveGuard {
public:
    void OnLoad(LoadStatus s) {
        m_reason = s;
        m_hold = m_copyDue = s == LoadStatus::Unreadable || s == LoadStatus::Corrupt;
    }
    void OnUserChange() { m_hold = false; }
    bool Holding() const { return m_hold; }
    LoadStatus Reason() const { return m_reason; }
    bool ShouldRetryLoad() const { return m_hold && m_reason == LoadStatus::Unreadable; }

    // Right before a write. False: the file may not be replaced now (nothing was
    // changed yet, or it cannot be copied aside: try again later).
    bool PrepareWrite(const std::filesystem::path& path) {
        if (m_hold) return false;
        if (!m_copyDue) return true;
        if (!KeepCopy(path, m_reason == LoadStatus::Unreadable ? L".unreadable" : L".corrupt")) {
            const DWORD err = ::GetLastError();
            if (err != ERROR_FILE_NOT_FOUND && err != ERROR_PATH_NOT_FOUND) return false;
        }
        m_copyDue = false;
        return true;
    }

private:
    LoadStatus m_reason = LoadStatus::Missing;
    bool m_hold = false;
    bool m_copyDue = false;
};

}  // namespace PfIo
