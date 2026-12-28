/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// OpenUSD out-of-process helper bridge + neutral-archive reader. See
// Engine/Dev/OPENUSD-SCOPE.md and tools/usdhelper/NEUTRAL-ARCHIVE.md.

#include "ReadGeoImport.h"

#include "../../../libs/nlohmann_json/nlohmann/json.hpp"

#include <algorithm>
#include <atomic>
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <memory>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#  include <sys/stat.h>
#  include <windows.h>
#  define NATRON_POPEN _popen
#  define NATRON_PCLOSE _pclose
#else
#  include <fcntl.h>
#  include <sys/mman.h>
#  include <sys/stat.h>
#  include <sys/wait.h>
#  include <unistd.h>
#  ifdef __APPLE__
#    include <mach-o/dyld.h>
#  endif
#  define NATRON_POPEN popen
#  define NATRON_PCLOSE pclose
#endif

NATRON_NAMESPACE_ENTER

namespace {

using nlohmann::json;
using MaterialTextureGraph = ::MaterialProvider::MaterialTextureGraph;
using MaterialTextureGraphNode = ::MaterialProvider::MaterialTextureGraphNode;

bool
envTruthy(const char* name)
{
    const char* v = std::getenv(name);
    if (!v || !*v) return false;
    return !(std::strcmp(v, "0") == 0 || std::strcmp(v, "false") == 0 ||
             std::strcmp(v, "FALSE") == 0 || std::strcmp(v, "no") == 0);
}

std::string
envOrEmpty(const char* name)
{
    const char* v = std::getenv(name);
    return (v && *v) ? std::string(v) : std::string();
}

std::string
tempDir()
{
#ifdef _WIN32
    std::string t = envOrEmpty("TEMP");
    if (t.empty()) t = envOrEmpty("TMP");
    if (t.empty()) t = "C:/Windows/Temp";
    return t;
#else
    std::string t = envOrEmpty("TMPDIR");
    return t.empty() ? std::string("/tmp") : t;
#endif
}

bool
fileExists(const std::string& p)
{
    struct stat st;
    return stat(p.c_str(), &st) == 0;
}

// Directory holding the helper's pxr plugInfo (PXR_PLUGINPATH_NAME). Windows
// stages the embeddable Python tree under <helper>/python/Lib/site-packages/pxr;
// Linux/macOS stage the wheel's pluginfo directly at <helper>/pluginfo.
std::string
usdHelperPluginPath(const std::string& native)
{
    const std::size_t slash = native.find_last_of("/\\");
    if (slash == std::string::npos) return std::string();
    const std::string dir = native.substr(0, slash);
    const std::string flat = dir + "/pluginfo";
    if (fileExists(flat + "/plugInfo.json")) return flat;
    return dir + "/python/Lib/site-packages/pxr/pluginfo";
}

// FNV-1a over the source path + mtime + size: stable per file version.
unsigned long long
fnv1a(const std::string& s)
{
    unsigned long long h = 1469598103934665603ULL;
    for (std::size_t i = 0; i < s.size(); ++i) {
        h ^= (unsigned char)s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

std::string
normalizeCachePath(std::string p)
{
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '\\') p[i] = '/';
    }
#ifdef _WIN32
    for (std::size_t i = 0; i < p.size(); ++i) {
        p[i] = (char)std::tolower((unsigned char)p[i]);
    }
#endif
    return p;
}

std::string
absoluteCachePath(const std::string& p)
{
#ifdef _WIN32
    char buf[4096];
    const DWORD n = GetFullPathNameA(p.c_str(), (DWORD)sizeof(buf), buf, NULL);
    if (n > 0 && n < (DWORD)sizeof(buf)) return std::string(buf, n);
#endif
    return p;
}

unsigned long long
fileContentHash(const std::string& p)
{
    std::ifstream in(p.c_str(), std::ios::binary);
    if (!in) return 0;
    char buf[65536];
    unsigned long long h = 1469598103934665603ULL;
    while (in) {
        in.read(buf, (std::streamsize)sizeof(buf));
        const std::streamsize n = in.gcount();
        for (std::streamsize i = 0; i < n; ++i) {
            h ^= (unsigned char)buf[i];
            h *= 1099511628211ULL;
        }
    }
    return h;
}

std::string
cacheKey(const std::string& path, const std::string& helperScript = std::string(),
         const std::string& nativeHelper = std::string())
{
    const std::string source = absoluteCachePath(path);
    std::string key = normalizeCachePath(source);
    struct stat st;
    if (stat(source.c_str(), &st) == 0) {
        key += "|" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string((long long)st.st_mtime);
    }
    // The archive encodes the helper's interpretation (materials, lights,
    // animation). Hash the helper CONTENT (not its mtime): copying an identical
    // helper during install must not invalidate every large scene's cache.
    if (!helperScript.empty() && stat(helperScript.c_str(), &st) == 0) {
        key += "|h" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string(fileContentHash(helperScript));
    }
    if (!nativeHelper.empty() && stat(nativeHelper.c_str(), &st) == 0) {
        key += "|n" + std::to_string((long long)st.st_size);
        key += "|" + std::to_string(fileContentHash(nativeHelper));
    }
    return std::to_string(fnv1a(key));
}

// Keep the USD archive cache bounded. A 10M-vertex scene archive is ~880 MB,
// and a helper edit used to leave every old version behind. Keep at most
// ~4 GB of natron_usd_*.usdarc in %TEMP% (never the file just used).
void
cleanupArchiveCache(const std::string& keepPath)
{
#ifdef _WIN32
    const std::string spec = tempDir() + "/natron_usd_*.usdarc";
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA(spec.c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    struct Ent {
        std::string path;
        unsigned long long size;
        FILETIME time;
    };
    std::vector<Ent> ents;
    const std::string keep = normalizeCachePath(keepPath);
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        Ent e;
        e.path = tempDir() + "/" + fd.cFileName;
        e.size = ((unsigned long long)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        e.time = fd.ftLastWriteTime;
        const std::string tmpName(fd.cFileName);
        if (tmpName.find(".part.usdarc") != std::string::npos ||
            tmpName.find(".prefetch.usdarc") != std::string::npos) {
            // An abandoned background cache write (process exited mid-write).
            // Remove it once it is safely stale.
            FILETIME nowFt;
            GetSystemTimeAsFileTime(&nowFt);
            const unsigned long long now100 =
                ((unsigned long long)nowFt.dwHighDateTime << 32) |
                nowFt.dwLowDateTime;
            const unsigned long long file100 =
                ((unsigned long long)e.time.dwHighDateTime << 32) |
                e.time.dwLowDateTime;
            if (now100 > file100 + 6000000000ULL) {  // 10 minutes
                std::remove(e.path.c_str());
                continue;
            }
        }
        if (normalizeCachePath(e.path) == keep) continue;
        ents.push_back(e);
    } while (FindNextFileA(h, &fd));
    FindClose(h);

    struct OlderFirst {
        bool operator()(const Ent& a, const Ent& b) const {
            return CompareFileTime(&a.time, &b.time) < 0;
        }
    };
    std::sort(ents.begin(), ents.end(), OlderFirst());
    unsigned long long total = 0;
    for (std::size_t i = 0; i < ents.size(); ++i) total += ents[i].size;
    const unsigned long long cap = 4ULL * 1024ULL * 1024ULL * 1024ULL;
    for (std::size_t i = 0; i < ents.size() && total > cap; ++i) {
        if (std::remove(ents[i].path.c_str()) == 0) {
            std::remove((ents[i].path + ".log").c_str());
            total -= ents[i].size;
        }
    }
#else
    (void)keepPath;
#endif
}

std::string
quote(const std::string& s)
{
    return std::string("\"") + s + "\"";
}

// Launch the helper, capturing stdout/stderr to `logPath`. Returns the exit
// code (or -1 when the process could not start).
int
runHelper(const std::string& py, const std::string& script,
          const std::string& src, const std::string& out,
          const std::string& logPath,
          const std::function<bool(double)>* progress = nullptr)
{
#ifdef _WIN32
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE hlog = CreateFileA(logPath.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hlog == INVALID_HANDLE_VALUE) return -1;
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = hlog;
    si.hStdError = hlog;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::string cmdLine = quote(py) + " " + quote(script) +
                          " --input " + quote(src) + " --out " + quote(out);
    std::vector<char> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back('\0');

    // Clear Natron's embedded-Python env for the child (updates the process
    // environment block CreateProcess inherits).
    const char* oh = std::getenv("PYTHONHOME");
    const char* op = std::getenv("PYTHONPATH");
    const std::string savedHome = oh ? oh : "";
    const std::string savedPath = op ? op : "";
    _putenv_s("PYTHONHOME", "");
    _putenv_s("PYTHONPATH", "");

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const BOOL ok = CreateProcessA(py.c_str(), cmd.data(), NULL, NULL, TRUE,
                                   CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    int rc = -1;
    if (ok) {
        // Poll instead of waiting forever: the progress callback releases the
        // node mutex, pumps the GUI event loop (so the UI stays responsive
        // while the helper composes/serializes a large scene) and reports
        // cancellation. The helper is an independent process, so it can be
        // terminated safely.
        bool cancelled = false;
        for (;;) {
            const DWORD w = WaitForSingleObject(pi.hProcess, 100);
            if (w == WAIT_OBJECT_0) break;
            if (w != WAIT_TIMEOUT) break;
            if (progress && !(*progress)(0.05)) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = cancelled ? -2 : (int)code;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    _putenv_s("PYTHONHOME", savedHome.c_str());
    _putenv_s("PYTHONPATH", savedPath.c_str());
    CloseHandle(hlog);
    return rc;
#else
    const std::string cmd = quote(py) + " " + quote(script) +
                            " --input " + quote(src) + " --out " + quote(out) +
                            " > " + quote(logPath) + " 2>&1";
    return std::system(cmd.c_str());
#endif
}

int
runNativeHelper(const std::string& native,
                const std::string& src, const std::string& out,
                const std::string& logPath,
                const std::function<bool(double)>* progress = nullptr)
{
#ifdef _WIN32
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE hlog = CreateFileA(logPath.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hlog == INVALID_HANDLE_VALUE) return -1;
    si.dwFlags |= STARTF_USESTDHANDLES;
    si.hStdOutput = hlog;
    si.hStdError = hlog;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::string cmdLine = quote(native) +
                          " --input " + quote(src) + " --out " + quote(out);
    std::vector<char> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back('\0');

    const char* oldPluginPath = std::getenv("PXR_PLUGINPATH_NAME");
    const std::string savedPluginPath = oldPluginPath ? oldPluginPath : "";
    const std::string plug = usdHelperPluginPath(native);
    if (!plug.empty()) _putenv_s("PXR_PLUGINPATH_NAME", plug.c_str());

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const BOOL ok = CreateProcessA(native.c_str(), cmd.data(), NULL, NULL, TRUE,
                                   CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!plug.empty()) _putenv_s("PXR_PLUGINPATH_NAME", savedPluginPath.c_str());
    int rc = -1;
    if (ok) {
        bool cancelled = false;
        for (;;) {
            const DWORD w = WaitForSingleObject(pi.hProcess, 100);
            if (w == WAIT_OBJECT_0) break;
            if (w != WAIT_TIMEOUT) break;
            if (progress && !(*progress)(0.05)) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                WaitForSingleObject(pi.hProcess, 2000);
                break;
            }
        }
        DWORD code = 1;
        GetExitCodeProcess(pi.hProcess, &code);
        rc = cancelled ? -2 : (int)code;
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(hlog);
    return rc;
#else
    const char* oldPluginPath = std::getenv("PXR_PLUGINPATH_NAME");
    const std::string savedPluginPath = oldPluginPath ? oldPluginPath : "";
    const std::string plug = usdHelperPluginPath(native);
    if (!plug.empty()) setenv("PXR_PLUGINPATH_NAME", plug.c_str(), 1);
    const std::string cmd = quote(native) +
                            " --input " + quote(src) + " --out " + quote(out) +
                            " > " + quote(logPath) + " 2>&1";
    const int rc = std::system(cmd.c_str());
    if (!plug.empty()) {
        if (oldPluginPath) setenv("PXR_PLUGINPATH_NAME", savedPluginPath.c_str(), 1);
        else unsetenv("PXR_PLUGINPATH_NAME");
    }
    return rc;
#endif
}


// Like runNativeHelper, but the helper writes the neutral archive to stdout
// (`--stdout`); the bytes are captured in memory so no intermediate .usdarc is
// written on the cold path. Cancellation terminates the child. The stream
// starts as soon as the helper begins converting (magic header first), so the
// header wait is only for start-up responsiveness; the body bytes arrive while
// the helper walks the stage.
int
runNativeHelperStream(const std::string& native,
                      const std::string& src,
                      std::vector<unsigned char>& out,
                      const std::string& logPath,
                      const std::function<bool(double)>* progress = nullptr)
{
#ifdef _WIN32
    SECURITY_ATTRIBUTES sa;
    sa.nLength = sizeof(sa);
    sa.lpSecurityDescriptor = NULL;
    sa.bInheritHandle = TRUE;
    HANDLE rd = INVALID_HANDLE_VALUE, wr = INVALID_HANDLE_VALUE;
    if (!CreatePipe(&rd, &wr, &sa, 0)) return -1;
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    HANDLE hlog = CreateFileA(logPath.c_str(), GENERIC_WRITE,
                              FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                              CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hlog == INVALID_HANDLE_VALUE) {
        CloseHandle(rd);
        CloseHandle(wr);
        return -1;
    }
    STARTUPINFOA si;
    ZeroMemory(&si, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = hlog;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);

    std::string cmdLine = quote(native) + " --input " + quote(src) +
                          " --stdout";
    std::vector<char> cmd(cmdLine.begin(), cmdLine.end());
    cmd.push_back('\0');

    const char* oldPluginPath = std::getenv("PXR_PLUGINPATH_NAME");
    const std::string savedPluginPath = oldPluginPath ? oldPluginPath : "";
    const std::string plug = usdHelperPluginPath(native);
    if (!plug.empty()) _putenv_s("PXR_PLUGINPATH_NAME", plug.c_str());

    PROCESS_INFORMATION pi;
    ZeroMemory(&pi, sizeof(pi));
    const BOOL ok = CreateProcessA(native.c_str(), cmd.data(), NULL, NULL, TRUE,
                                   CREATE_NO_WINDOW, NULL, NULL, &si, &pi);
    if (!plug.empty()) _putenv_s("PXR_PLUGINPATH_NAME", savedPluginPath.c_str());
    CloseHandle(wr);
    int rc = -1;
    if (ok) {
        bool cancelled = false;
        DWORD exitCode = 1;
        // Blocking reads on a reader thread: polling PeekNamedPipe + Sleep
        // is throttled by the OS timer tick (~15.6 ms per wakeup -> one
        // 1 MiB chunk each, ~20-40 s for a 1.3 GB stream). The main thread
        // still polls the process for cancellation/progress; on abnormal
        // exit the write handles close and ReadFile returns 0.
        std::thread reader([&rd, &out]() {
            std::vector<unsigned char> chunk(1u << 20);
            DWORD got = 0;
            while (ReadFile(rd, chunk.data(), (DWORD)chunk.size(), &got, NULL) &&
                   got > 0) {
                out.insert(out.end(), chunk.data(), chunk.data() + got);
            }
        });
        while (!cancelled) {
            if (WaitForSingleObject(pi.hProcess, 100) == WAIT_OBJECT_0) break;
            if (progress && !(*progress)(0.05)) {
                cancelled = true;
                TerminateProcess(pi.hProcess, 1);
                break;
            }
        }
        WaitForSingleObject(pi.hProcess, cancelled ? 2000 : INFINITE);
        GetExitCodeProcess(pi.hProcess, &exitCode);
        rc = cancelled ? -2 : (int)exitCode;
        reader.join();
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    }
    CloseHandle(rd);
    CloseHandle(hlog);
    return rc;
#else
    const char* oldPluginPath = std::getenv("PXR_PLUGINPATH_NAME");
    const std::string savedPluginPath = oldPluginPath ? oldPluginPath : "";
    const std::string plug = usdHelperPluginPath(native);
    if (!plug.empty()) setenv("PXR_PLUGINPATH_NAME", plug.c_str(), 1);
    const std::string cmd = quote(native) + " --input " + quote(src) +
                            " --stdout 2> " + quote(logPath);
    FILE* p = popen(cmd.c_str(), "r");
    if (!plug.empty()) {
        if (oldPluginPath) setenv("PXR_PLUGINPATH_NAME", savedPluginPath.c_str(), 1);
        else unsetenv("PXR_PLUGINPATH_NAME");
    }
    if (!p) return -1;
    unsigned char chunk[1 << 20];
    bool cancelled = false;
    for (;;) {
        const std::size_t got = std::fread(chunk, 1, sizeof(chunk), p);
        if (got) out.insert(out.end(), chunk, chunk + got);
        if (got == 0) break;
        if (progress && !(*progress)(0.05)) {
            cancelled = true;
            break;
        }
    }
    const int st = NATRON_PCLOSE(p);
    if (cancelled) return -2;
    return st;
#endif
}

// Progressive helper stream framing (`--stdout`):
//   [8] stream magic | [body bytes ...] | [manifest JSON] | [8] stream magic |
//   [8] manifest byte length (little-endian)
// The body (exact USDARC1 buffer blob bytes, in offset order) is emitted as the
// helper converts; the manifest follows once all nodes/meshes are known.
static const char kUsdStreamMagic[8] = {'U','S','D','S','T','R','M','1'};
static const char kUsdArcMagic[8] = {'U','S','D','A','R','C','1','\n'};

struct UsdStreamParts
{
    const unsigned char* manifest = nullptr;
    std::size_t manifestLen = 0;
    const unsigned char* body = nullptr;
    std::size_t bodyLen = 0;
    bool ok = false;
};

UsdStreamParts
splitUsdStream(const unsigned char* data, std::size_t size)
{
    UsdStreamParts p;
    if (!data || size < 24 || std::memcmp(data, kUsdStreamMagic, 8) != 0)
        return p;
    if (std::memcmp(data + size - 16, kUsdStreamMagic, 8) != 0) return p;
    std::uint64_t jsonLen = 0;
    std::memcpy(&jsonLen, data + size - 8, sizeof(jsonLen));
    if (jsonLen > size - 24) return p;
    const std::size_t mStart = size - 16 - (std::size_t)jsonLen;
    if (mStart < 8) return p;
    p.manifest = data + mStart;
    p.manifestLen = (std::size_t)jsonLen;
    p.body = data + 8;
    p.bodyLen = mStart - 8;
    p.ok = true;
    return p;
}

// Convert either a progressive stream buffer or a normal USDARC1 archive into
// the USDARC1 layout cached on disk.
bool
writeUsdarcForCache(FILE* f, const unsigned char* data, std::size_t size)
{
    if (!f || !data || size == 0) return false;
    if (size >= 8 && std::memcmp(data, kUsdStreamMagic, 8) == 0) {
        const UsdStreamParts p = splitUsdStream(data, size);
        if (!p.ok) return false;
        const std::uint64_t jsonLen = (std::uint64_t)p.manifestLen;
        if (std::fwrite(kUsdArcMagic, 1, 8, f) != 8) return false;
        if (std::fwrite(&jsonLen, 1, sizeof(jsonLen), f) != sizeof(jsonLen))
            return false;
        if (p.manifestLen &&
            std::fwrite(p.manifest, 1, p.manifestLen, f) != p.manifestLen)
            return false;
        if (p.bodyLen &&
            std::fwrite(p.body, 1, p.bodyLen, f) != p.bodyLen)
            return false;
        return true;
    }
    return std::fwrite(data, 1, size, f) == size;
}

// Persist a streamed archive for later (warm) loads without blocking the
// current load: write a temp file, then atomically replace the cache path.
void
scheduleArchiveCacheWrite(const std::string& path,
                          std::shared_ptr<std::vector<unsigned char> > buf)
{
    if (!buf || buf->empty()) return;
    struct stat st;
    if (stat(path.c_str(), &st) == 0) return;
    static std::atomic<unsigned> seq(0);
    std::string tmp = path;
    const std::size_t dot = tmp.find_last_of('.');
    if (dot != std::string::npos) tmp.insert(dot, "." + std::to_string(++seq) + ".part");
    else tmp += ".part";
    try {
        std::thread([path, tmp, buf]() {
            FILE* f = std::fopen(tmp.c_str(), "wb");
            if (!f) return;
            const bool wrote = writeUsdarcForCache(f, buf->data(), buf->size());
            std::fclose(f);
            if (!wrote) {
                std::remove(tmp.c_str());
                return;
            }
#ifdef _WIN32
            MoveFileExA(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
#else
            std::rename(tmp.c_str(), path.c_str());
#endif
        }).detach();
    } catch (...) {
    }
}

std::size_t
bufOffset(const json& d)
{
    return d.is_object() ? (std::size_t)d.value("offset", 0) : 0;
}

std::size_t
bufCount(const json& d)
{
    return d.is_object() ? (std::size_t)d.value("count", 0) : 0;
}

// Read-only byte view over the archive's binary blob. Points either into a
// read-only file mapping (the normal path, zero copy) or into a heap buffer
// (mapping fallback).
struct BufferView
{
    const unsigned char* data = nullptr;
    std::size_t size = 0;
};

#ifdef _WIN32
// Read-only memory mapping of the neutral archive. Decoding then copies the
// mesh arrays straight out of the OS page cache instead of first reading the
// whole archive (~1 GB on MooreLane) into a heap vector.
class MappedFile
{
public:
    ~MappedFile() { close(); }

    bool open(const std::string& path)
    {
        close();
        _handle = CreateFileA(path.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL,
                              OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        if (_handle == INVALID_HANDLE_VALUE) return false;
        LARGE_INTEGER sz;
        if (!GetFileSizeEx(_handle, &sz) || sz.QuadPart <= 0) {
            close();
            return false;
        }
        _map = CreateFileMappingA(_handle, NULL, PAGE_READONLY, 0, 0, NULL);
        if (!_map) {
            close();
            return false;
        }
        _data = static_cast<const unsigned char*>(
            MapViewOfFile(_map, FILE_MAP_READ, 0, 0, 0));
        if (!_data) {
            close();
            return false;
        }
        _size = (std::size_t)sz.QuadPart;
        return true;
    }

    const unsigned char* data() const { return _data; }
    std::size_t size() const { return _size; }

private:
    void close()
    {
        if (_data) { UnmapViewOfFile(_data); _data = nullptr; }
        if (_map) { CloseHandle(_map); _map = NULL; }
        if (_handle != INVALID_HANDLE_VALUE) {
            CloseHandle(_handle);
            _handle = INVALID_HANDLE_VALUE;
        }
        _size = 0;
    }

    HANDLE _handle = INVALID_HANDLE_VALUE;
    HANDLE _map = NULL;
    const unsigned char* _data = nullptr;
    std::size_t _size = 0;
};
#else
class MappedFile
{
public:
    ~MappedFile() { close(); }
    bool open(const std::string& path)
    {
        close();
        _fd = ::open(path.c_str(), O_RDONLY);
        if (_fd < 0) return false;
        struct stat st;
        if (::fstat(_fd, &st) != 0 || st.st_size <= 0) { close(); return false; }
        void* p = ::mmap(nullptr, (std::size_t)st.st_size, PROT_READ,
                         MAP_PRIVATE, _fd, 0);
        if (p == MAP_FAILED) { close(); return false; }
        _data = static_cast<const unsigned char*>(p);
        _size = (std::size_t)st.st_size;
        return true;
    }
    const unsigned char* data() const { return _data; }
    std::size_t size() const { return _size; }
private:
    void close()
    {
        if (_data) { ::munmap((void*)_data, _size); _data = nullptr; }
        if (_fd >= 0) { ::close(_fd); _fd = -1; }
        _size = 0;
    }
    int _fd = -1;
    const unsigned char* _data = nullptr;
    std::size_t _size = 0;
};
#endif

std::vector<float>
getF32(const json& obj, const char* key, const BufferView& bin)
{
    std::vector<float> out;
    if (!obj.contains(key) || obj[key].is_null()) return out;
    const json& d = obj[key];
    const std::size_t off = bufOffset(d), cnt = bufCount(d);
    if (!bin.data || off + cnt * sizeof(float) > bin.size) return out;
    out.resize(cnt);
    if (cnt) std::memcpy(out.data(), bin.data + off, cnt * sizeof(float));
    return out;
}

std::vector<int>
getI32(const json& obj, const char* key, const BufferView& bin)
{
    std::vector<int> out;
    if (!obj.contains(key) || obj[key].is_null()) return out;
    const json& d = obj[key];
    const std::size_t off = bufOffset(d), cnt = bufCount(d);
    if (!bin.data || off + cnt * sizeof(int) > bin.size) return out;
    out.resize(cnt);
    if (cnt) std::memcpy(out.data(), bin.data + off, cnt * sizeof(int));
    return out;
}

double
jnum(const json& o, const char* k, double def)
{
    return (o.contains(k) && o[k].is_number()) ? o[k].get<double>() : def;
}

void
fillTimes(const json& o, std::vector<double>& out)
{
    out.clear();
    if (!o.contains("times") || !o["times"].is_array()) return;
    const json& arr = o["times"];
    out.reserve(arr.size());
    for (const json& t : arr) {
        if (t.is_number()) out.push_back(t.get<double>());
    }
}

bool
jbool(const json& o, const char* k, bool def)
{
    return (o.contains(k) && o[k].is_boolean()) ? o[k].get<bool>() : def;
}

std::string
jstr(const json& o, const char* k, const std::string& def = std::string())
{
    return (o.contains(k) && o[k].is_string()) ? o[k].get<std::string>() : def;
}

void
fillFloat3(const json& o, const char* k, double out[3])
{
    if (!o.contains(k) || !o[k].is_array() || o[k].size() < 3) return;
    for (int i = 0; i < 3; ++i) {
        if (o[k][i].is_number()) out[i] = o[k][i].get<double>();
    }
}

void
fillFloat3f(const json& o, const char* k, float out[3])
{
    if (!o.contains(k) || !o[k].is_array() || o[k].size() < 3) return;
    for (int i = 0; i < 3; ++i) {
        if (o[k][i].is_number()) out[i] = o[k][i].get<float>();
    }
}

// Directory of the running executable (forward slashes). Used to discover the
// bundled helper at <install>/bin/usdhelper (App/Natron.exe and
// Renderer/NatronRenderer.exe both sit one level under <install>; on macOS
// Contents/MacOS/Natron finds Contents/MacOS/usdhelper).
std::string
executableDir()
{
#ifdef _WIN32
    char buf[4096];
    DWORD n = GetModuleFileNameA(NULL, buf, (DWORD)sizeof(buf));
    if (n == 0 || n >= (DWORD)sizeof(buf)) return std::string();
    std::string p(buf, n);
    for (std::size_t i = 0; i < p.size(); ++i) {
        if (p[i] == '\\') p[i] = '/';
    }
    const std::size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? std::string() : p.substr(0, slash);
#elif defined(__APPLE__)
    char buf[4096];
    uint32_t sz = (uint32_t)sizeof(buf);
    if (_NSGetExecutablePath(buf, &sz) != 0) return std::string();
    char resolved[4096];
    const char* real = realpath(buf, resolved);
    std::string p(real ? resolved : buf);
    const std::size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? std::string() : p.substr(0, slash);
#else
    char buf[4096];
    const ssize_t n = readlink("/proc/self/exe", buf, sizeof(buf) - 1);
    if (n <= 0) return std::string();
    buf[n] = '\0';
    std::string p(buf);
    const std::size_t slash = p.find_last_of('/');
    return slash == std::string::npos ? std::string() : p.substr(0, slash);
#endif
}

// Resolve the helper interpreter + script. Explicit env vars win; otherwise
// fall back to the staged bundle (<exe dir>/../bin/usdhelper). Leaves both
// empty when neither is available.
void
resolveHelperPaths(std::string& py, std::string& script)
{
    py = envOrEmpty("NATRON_USD_HELPER_PY");
    script = envOrEmpty("NATRON_USD_HELPER_SCRIPT");
    if (!py.empty() && !script.empty()) return;

    const std::string exeDir = executableDir();
    if (exeDir.empty()) return;
    const std::size_t slash = exeDir.find_last_of('/');
    const std::string parent = (slash == std::string::npos)
        ? exeDir : exeDir.substr(0, slash);
    const std::string base = parent + "/bin/usdhelper";

    if (script.empty()) {
        const std::string s = base + "/usdhelper.py";
        if (fileExists(s)) script = s;
    }
    if (py.empty()) {
#ifdef _WIN32
        const std::string p = base + "/python/python.exe";
#else
        const std::string p = base + "/python/bin/python3";
#endif
        if (fileExists(p)) py = p;
    }
}

// Resolve the native (MSVC/OpenUSD) helper. It is optional: when present it
// handles static mesh scenes; anything it does not support exits with code 3
// and the caller falls back to the Python helper.
void
resolveNativeHelper(std::string& native)
{
    native = envOrEmpty("NATRON_USD_HELPER_NATIVE");
    if (!native.empty() && fileExists(native)) return;
    native.clear();

    const std::string exeDir = executableDir();
    if (exeDir.empty()) return;
    const std::size_t slash = exeDir.find_last_of('/');
    const std::string parent = (slash == std::string::npos)
        ? exeDir : exeDir.substr(0, slash);
#ifdef _WIN32
    const char* kNativeName = "usdhelper_native.exe";
#else
    const char* kNativeName = "usdhelper_native";
#endif
    const std::string p = parent + "/bin/usdhelper/" + kNativeName;
    if (fileExists(p)) native = p;
#ifndef _WIN32
    // Linux also matches <exe dir>/usdhelper = usr/bin/usdhelper.
    const std::string p2 = exeDir + "/usdhelper/" + kNativeName;
    if (native.empty() && fileExists(p2)) native = p2;
#  ifdef __APPLE__
    // macOS bundle: Contents/Resources/usdhelper (Resources are sealed as
    // data by codesign instead of being treated as nested code under MacOS).
    const std::string p3 = parent + "/Resources/usdhelper/" + kNativeName;
    if (native.empty() && fileExists(p3)) native = p3;
#  endif
#endif
}

} // anonymous namespace

bool
usdOpenUsdHelperEnabled()
{
    // Explicit NATRON_USD_OPENUSD wins (1/0). Otherwise the path is enabled
    // when the native helper is staged/configured (there is no fallback).
    const char* v = std::getenv("NATRON_USD_OPENUSD");
    if (v && *v) return envTruthy("NATRON_USD_OPENUSD");
    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    return !native.empty();
}

GeoArchiveResult
parseUsdNeutralArchiveParts(const unsigned char* jsonData,
                            std::size_t jsonLen,
                            const unsigned char* bodyData,
                            std::size_t bodyLen,
                            const std::string& label, std::string& err,
                            const std::function<bool(double)>* progress)
{
    GeoArchiveResult result;
    err.clear();
    (void)label;

    auto report = [progress](double t) -> bool {
        return !progress || (*progress)(t);
    };

    const bool dbg = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    const std::chrono::steady_clock::time_point tStart =
        std::chrono::steady_clock::now();
    auto stamp = [dbg, tStart](const char* what) {
        if (!dbg) return;
        const std::chrono::duration<double> d =
            std::chrono::steady_clock::now() - tStart;
        std::fprintf(stderr, "[GEOIO] neutral %-12s %.3fs\n", what, d.count());
    };
    stamp("begin");

    if (!jsonData || jsonLen == 0) {
        err = "truncated neutral archive JSON";
        return result;
    }
    BufferView bin;
    bin.data = bodyData;
    bin.size = bodyLen;

    stamp("read");
    json m;
    try {
        m = json::parse(jsonData, jsonData + jsonLen);
    } catch (const std::exception& e) {
        err = std::string("neutral archive JSON parse failed: ") + e.what();
        return result;
    }
    if (!m.is_object() || jstr(m, "format") != "natron-geoarchive") {
        err = "not a natron-geoarchive manifest";
        return result;
    }

    if (m.contains("rootMatrix") && m["rootMatrix"].is_array() && m["rootMatrix"].size() == 16) {
        result.rootMatrix.resize(16);
        for (int i = 0; i < 16; ++i) {
            result.rootMatrix[i] = m["rootMatrix"][i].is_number()
                ? m["rootMatrix"][i].get<float>() : 0.0f;
        }
    }
    result.animTimeBegin = jnum(m, "animTimeBegin", 0.0);
    result.animTimeEnd = jnum(m, "animTimeEnd", 0.0);
    result.reverseWinding = jbool(m, "reverseWinding", false);

    stamp("json");
    // materials
    if (m.contains("materials") && m["materials"].is_array()) {
        for (const json& jm : m["materials"]) {
            GeoImportMaterial mat;
            mat.present = jbool(jm, "present", true);
            mat.name = jstr(jm, "name");
            fillFloat3(jm, "baseColor", mat.baseColor);
            mat.roughness = jnum(jm, "roughness", mat.roughness);
            mat.metallic = jnum(jm, "metallic", mat.metallic);
            mat.specular = jnum(jm, "specular", mat.specular);
            fillFloat3f(jm, "specularTint", mat.specularTint);
            fillFloat3(jm, "emission", mat.emission);
            mat.emissionStrength = jnum(jm, "emissionStrength", mat.emissionStrength);
            mat.transmission = jnum(jm, "transmission", mat.transmission);
            mat.ior = jnum(jm, "ior", mat.ior);
            mat.diffuseMapPath = jstr(jm, "diffuseMapPath");
            mat.opacityMapPath = jstr(jm, "opacityMapPath");
            mat.opacity = jnum(jm, "opacity", mat.opacity);
            mat.textureUsesAlpha = jbool(jm, "textureUsesAlpha", false);
            mat.metallicRoughnessMapPath = jstr(jm, "metallicRoughnessMapPath");
            mat.roughnessMapChannel = (int)jnum(jm, "roughnessMapChannel", mat.roughnessMapChannel);
            mat.metallicMapChannel = (int)jnum(jm, "metallicMapChannel", mat.metallicMapChannel);
            mat.normalMapPath = jstr(jm, "normalMapPath");
            mat.emissiveMapPath = jstr(jm, "emissiveMapPath");
            mat.specularTintMapPath = jstr(jm, "specularTintMapPath");
            mat.displacementMapPath = jstr(jm, "displacementMapPath");
            mat.displacementScale = jnum(jm, "displacementScale", mat.displacementScale);
            mat.displacementMidlevel = jnum(jm, "displacementMidlevel", mat.displacementMidlevel);
            mat.displacementMethod = (int)jnum(jm, "displacementMethod", mat.displacementMethod);
            mat.diffuseUVLayer = jstr(jm, "diffuseUVLayer");
            mat.metallicRoughnessUVLayer = jstr(jm, "metallicRoughnessUVLayer");
            mat.opacityUVLayer = jstr(jm, "opacityUVLayer");
            mat.emissiveUVLayer = jstr(jm, "emissiveUVLayer");
            mat.normalUVLayer = jstr(jm, "normalUVLayer");
            mat.specularTintUVLayer = jstr(jm, "specularTintUVLayer");
            mat.displacementUVLayer = jstr(jm, "displacementUVLayer");
            {
                auto readFx = [&](const char* prefix, GeoImportTextureFx& fx) {
                    const std::string p(prefix);
                    const std::string scaleKey = p + "Scale";
                    const std::string biasKey = p + "Bias";
                    if (jm.contains(scaleKey) && jm[scaleKey].is_array() &&
                        jm[scaleKey].size() == 4) {
                        for (int i = 0; i < 4; ++i)
                            if (jm[scaleKey][(std::size_t)i].is_number())
                                fx.scale[i] = jm[scaleKey][(std::size_t)i].get<float>();
                    }
                    if (jm.contains(biasKey) && jm[biasKey].is_array() &&
                        jm[biasKey].size() == 4) {
                        for (int i = 0; i < 4; ++i)
                            if (jm[biasKey][(std::size_t)i].is_number())
                                fx.bias[i] = jm[biasKey][(std::size_t)i].get<float>();
                    }
                    const std::string wrapSKey = p + "WrapS";
                    const std::string wrapTKey = p + "WrapT";
                    if (jm.contains(wrapSKey) && jm[wrapSKey].is_string())
                        fx.wrapS = jm[wrapSKey].get<std::string>();
                    if (jm.contains(wrapTKey) && jm[wrapTKey].is_string())
                        fx.wrapT = jm[wrapTKey].get<std::string>();
                };
                readFx("diffuse", mat.diffuseFx);
                readFx("roughness", mat.roughnessFx);
                readFx("metallic", mat.metallicFx);
                readFx("opacity", mat.opacityFx);
                readFx("emissive", mat.emissiveFx);
                readFx("normal", mat.normalFx);
                readFx("specularTint", mat.specularTintFx);
                if (jm.contains("displacementWrapS") &&
                    jm["displacementWrapS"].is_string())
                    mat.displacementFx.wrapS = jm["displacementWrapS"].get<std::string>();
                if (jm.contains("displacementWrapT") &&
                    jm["displacementWrapT"].is_string())
                    mat.displacementFx.wrapT = jm["displacementWrapT"].get<std::string>();
            }
            {
                auto readGraph = [&](const char* key, MaterialTextureGraph& g) {
                    if (!jm.contains(key) || !jm[key].is_object()) return;
                    const json& jg = jm[key];
                    if (!jg.contains("nodes") || !jg["nodes"].is_array()) return;
                    g.nodes.clear();
                    for (const json& jn : jg["nodes"]) {
                        MaterialTextureGraphNode n;
                        if (!jn.is_object()) {
                            g.nodes.push_back(n);
                            continue;
                        }
                        const std::string type = jstr(jn, "type");
                        const bool isFloat = jstr(jn, "kind") == "float";
                        n.kind = isFloat ? MaterialTextureGraphNode::eValueFloat
                                         : MaterialTextureGraphNode::eValueColor;
                        if (type == "tex") {
                            n.type = MaterialTextureGraphNode::eNodeTex;
                            n.path = jstr(jn, "path");
                            n.uvLayer = jstr(jn, "uvLayer");
                            if (jn.contains("fx") && jn["fx"].is_object()) {
                                const json& jf = jn["fx"];
                                if (jf.contains("scale") && jf["scale"].is_array() &&
                                    jf["scale"].size() == 4) {
                                    for (int i = 0; i < 4; ++i)
                                        if (jf["scale"][(std::size_t)i].is_number())
                                            n.scale[i] = jf["scale"][(std::size_t)i].get<float>();
                                }
                                if (jf.contains("bias") && jf["bias"].is_array() &&
                                    jf["bias"].size() == 4) {
                                    for (int i = 0; i < 4; ++i)
                                        if (jf["bias"][(std::size_t)i].is_number())
                                            n.bias[i] = jf["bias"][(std::size_t)i].get<float>();
                                }
                                n.wrapS = jstr(jf, "wrapS");
                                n.wrapT = jstr(jf, "wrapT");
                            }
                        } else if (type == "primvar") {
                            n.type = MaterialTextureGraphNode::eNodePrimvar;
                            n.name = jstr(jn, "name");
                        } else if (type == "proc") {
                            n.type = MaterialTextureGraphNode::eNodeProc;
                            n.proc = jstr(jn, "proc");
                            n.procOut = jstr(jn, "procOut");
                            n.dims = (int)jnum(jn, "dims", 2);
                            n.coord = jstr(jn, "coord");
                            n.uvLayer = jstr(jn, "uvLayer");
                            if (jn.contains("coordScale") &&
                                jn["coordScale"].is_array() &&
                                jn["coordScale"].size() == 3) {
                                for (int i = 0; i < 3; ++i)
                                    if (jn["coordScale"][(std::size_t)i].is_number())
                                        n.coordScale[i] =
                                            jn["coordScale"][(std::size_t)i].get<float>();
                            }
                            if (jn.contains("coordOffset") &&
                                jn["coordOffset"].is_array() &&
                                jn["coordOffset"].size() == 3) {
                                for (int i = 0; i < 3; ++i)
                                    if (jn["coordOffset"][(std::size_t)i].is_number())
                                        n.coordOffset[i] =
                                            jn["coordOffset"][(std::size_t)i].get<float>();
                            }
                            if (jn.contains("params") && jn["params"].is_object()) {
                                for (auto it = jn["params"].begin();
                                     it != jn["params"].end(); ++it) {
                                    if (it.value().is_number())
                                        n.params[it.key()] = it.value().get<float>();
                                }
                            }
                            if (jn.contains("vparams") && jn["vparams"].is_object()) {
                                for (auto it = jn["vparams"].begin();
                                     it != jn["vparams"].end(); ++it) {
                                    if (!it.value().is_array()) continue;
                                    std::array<float, 3> v = {0.f, 0.f, 0.f};
                                    for (std::size_t i = 0;
                                         i < it.value().size() && i < 3; ++i)
                                        if (it.value()[i].is_number())
                                            v[i] = it.value()[i].get<float>();
                                    n.vparams[it.key()] = v;
                                }
                            }
                            if (jn.contains("inputs") && jn["inputs"].is_array()) {
                                for (const json& ji : jn["inputs"])
                                    if (ji.is_number())
                                        n.inputs.push_back(ji.get<int>());
                            }
                        } else if (type == "const") {
                            n.type = MaterialTextureGraphNode::eNodeConst;
                            if (jn.contains("value") && jn["value"].is_array()) {
                                for (std::size_t i = 0;
                                     i < jn["value"].size() && i < 4; ++i) {
                                    if (jn["value"][i].is_number())
                                        n.value[i] = jn["value"][i].get<float>();
                                }
                            } else if (jn.contains("value") &&
                                       jn["value"].is_number()) {
                                const float v = jn["value"].get<float>();
                                for (int i = 0; i < 4; ++i) n.value[i] = v;
                            }
                        } else if (type == "channel") {
                            n.type = MaterialTextureGraphNode::eNodeChannel;
                            n.inputs.push_back((int)jnum(jn, "input", -1));
                            n.channel = (int)jnum(jn, "channel", 0);
                        } else if (type == "combine") {
                            n.type = MaterialTextureGraphNode::eNodeCombine;
                            if (jn.contains("inputs") && jn["inputs"].is_array()) {
                                for (const json& ji : jn["inputs"])
                                    if (ji.is_number())
                                        n.inputs.push_back(ji.get<int>());
                            }
                        } else if (type == "op") {
                            n.type = MaterialTextureGraphNode::eNodeOp;
                            n.op = jstr(jn, "op");
                            if (jn.contains("inputs") && jn["inputs"].is_array()) {
                                for (const json& ji : jn["inputs"])
                                    if (ji.is_number())
                                        n.inputs.push_back(ji.get<int>());
                            }
                        }
                        g.nodes.push_back(n);
                    }
                    g.root = (int)jnum(jg, "root", -1);
                    g.valid = g.root >= 0 &&
                              g.root < (int)g.nodes.size();
                };
                readGraph("diffuseGraph", mat.diffuseGraph);
                readGraph("roughnessGraph", mat.roughnessGraph);
                readGraph("metallicGraph", mat.metallicGraph);
                readGraph("opacityGraph", mat.opacityGraph);
                readGraph("emissiveGraph", mat.emissiveGraph);
                readGraph("normalGraph", mat.normalGraph);
                readGraph("specularTintGraph", mat.specularTintGraph);
                readGraph("displacementGraph", mat.displacementGraph);
            }
            mat.baseColorFromVertexColor = jbool(jm, "baseColorFromVertexColor", false);
            mat.ormMetallicEnabled = jbool(jm, "ormMetallicEnabled", true);
            result.materials.push_back(mat);
        }
    }

    if (!report(0.05)) {
        err = "cancelled";
        return result;
    }

    // meshes
    if (m.contains("meshes") && m["meshes"].is_array()) {
        const json& jmeshes = m["meshes"];
        const std::size_t meshCount = jmeshes.size();
        // Decode one mesh from the (const) JSON manifest + shared binary blob.
        // Safe to run concurrently: every call reads the same immutable data
        // and writes only its own result element.
        auto decodeMesh = [&bin](const json& jmesh, GeoArchiveMeshData& md) {
            md.materialIndex = (int)jnum(jmesh, "material", -1);
            md.skinIndex = (int)jnum(jmesh, "skin", -1);
            MeshDataPtr mesh(new MeshData());
            mesh->vertices = getF32(jmesh, "vertices", bin);
            mesh->faceIndices = getI32(jmesh, "faceIndices", bin);
            mesh->faceCounts = getI32(jmesh, "faceCounts", bin);
            mesh->uvs = getF32(jmesh, "uvs", bin);
            if (jmesh.contains("uvLayers") && jmesh["uvLayers"].is_array()) {
                for (const json& jl : jmesh["uvLayers"]) {
                    if (!jl.is_object()) continue;
                    MeshUvLayer layer;
                    layer.name = jstr(jl, "name");
                    layer.uvs = getF32(jl, "uvs", bin);
                    if (!layer.name.empty() && !layer.uvs.empty())
                        mesh->uvLayers.push_back(std::move(layer));
                }
            }
            if (jmesh.contains("primvars") && jmesh["primvars"].is_array()) {
                for (const json& jp : jmesh["primvars"]) {
                    if (!jp.is_object()) continue;
                    MeshPrimvar pv;
                    pv.name = jstr(jp, "name");
                    pv.comps = (int)jnum(jp, "comps", 1);
                    if (pv.comps != 1 && pv.comps != 3) continue;
                    pv.values = getF32(jp, "values", bin);
                    if (pv.name.empty() ||
                        pv.values.size() != mesh->faceIndices.size() *
                                                 (std::size_t)pv.comps)
                        continue;
                    mesh->primvars.push_back(std::move(pv));
                }
            }
            mesh->vertexColors = getF32(jmesh, "vertexColors", bin);
            mesh->normals = getF32(jmesh, "normals", bin);
            mesh->hasUVs = jbool(jmesh, "hasUVs", !mesh->uvs.empty());
            mesh->texCoordComponents = (int)jnum(jmesh, "texCoordComponents",
                                                 mesh->hasUVs ? 2 : 0);
            mesh->hasVertexColors = jbool(jmesh, "hasVertexColors",
                                          !mesh->vertexColors.empty());
            mesh->vertexColorsAreMaterial = jbool(jmesh, "vertexColorsAreMaterial", false);
            mesh->hasNormals = jbool(jmesh, "hasNormals", false);
            mesh->numVertices = mesh->vertices.size() / 3;
            if (!mesh->hasNormals ||
                mesh->normals.size() != mesh->faceIndices.size() * 3) {
                mesh->normals.clear();
                mesh->hasNormals = false;
            }
            mesh->numFaces = mesh->faceCounts.size();
            mesh->transform[0] = 1.f; mesh->transform[1] = 0.f; mesh->transform[2] = 0.f; mesh->transform[3] = 0.f;
            mesh->transform[4] = 0.f; mesh->transform[5] = 1.f; mesh->transform[6] = 0.f; mesh->transform[7] = 0.f;
            mesh->transform[8] = 0.f; mesh->transform[9] = 0.f; mesh->transform[10] = 1.f; mesh->transform[11] = 0.f;
            mesh->transform[12] = 0.f; mesh->transform[13] = 0.f; mesh->transform[14] = 0.f; mesh->transform[15] = 1.f;
            // Edge indices are built lazily by the 3D viewport (wireframe
            // only); building them for every mesh here doubled the open time
            // of multi-million-face USD assemblies.
            if (jmesh.contains("anim") && jmesh["anim"].is_object()) {
                const json& ja = jmesh["anim"];
                fillTimes(ja, md.animTimes);
                md.animPoints = getF32(ja, "points", bin);
                md.animNormals = getF32(ja, "normals", bin);
            }
            md.mesh = mesh;
        };

        // Small files stay serial (thread startup costs more than the decode).
        const unsigned hw = std::thread::hardware_concurrency();
        std::size_t nthreads = (std::size_t)(hw ? hw : 4u);
        if (nthreads > 8) nthreads = 8;
        if (meshCount < 16 || bin.size < (16ull << 20)) nthreads = 1;

        if (nthreads <= 1) {
            for (std::size_t i = 0; i < meshCount; ++i) {
                if ((i & 31) == 0) {
                    const double t = 0.05 + 0.90 *
                        ((double)i / (double)(meshCount ? meshCount : 1));
                    if (!report(t)) {
                        err = "cancelled";
                        return result;
                    }
                }
                GeoArchiveMeshData md;
                decodeMesh(jmeshes[i], md);
                result.meshes.push_back(md);
            }
        } else {
            result.meshes.resize(meshCount);
            std::atomic<std::size_t> nextIdx(0);
            std::atomic<std::size_t> doneCount(0);
            std::atomic<bool> cancelFlag(false);
            std::vector<std::thread> workers;
            workers.reserve(nthreads);
            for (std::size_t t = 0; t < nthreads; ++t) {
                workers.emplace_back([&]() {
                    for (;;) {
                        if (cancelFlag.load(std::memory_order_relaxed)) return;
                        const std::size_t i =
                            nextIdx.fetch_add(1, std::memory_order_relaxed);
                        if (i >= meshCount) return;
                        decodeMesh(jmeshes[i], result.meshes[i]);
                        doneCount.fetch_add(1, std::memory_order_relaxed);
                    }
                });
            }
            // Pump the (GUI-thread) progress callback from this thread while
            // the workers decode; cancellation stops new work.
            if (progress) {
                while (doneCount.load(std::memory_order_relaxed) < meshCount) {
                    const double t = 0.05 + 0.90 *
                        ((double)doneCount.load(std::memory_order_relaxed) /
                         (double)meshCount);
                    if (!report(t)) {
                        cancelFlag.store(true);
                        break;
                    }
                    std::this_thread::sleep_for(std::chrono::milliseconds(20));
                }
            }
            for (std::size_t t = 0; t < workers.size(); ++t) {
                workers[t].join();
            }
            if (cancelFlag.load()) {
                err = "cancelled";
                return result;
            }
        }
    }

    stamp("meshes");
    // nodes
    if (m.contains("nodes") && m["nodes"].is_array()) {
        for (const json& jn : m["nodes"]) {
            GeoArchiveNodeData nd;
            nd.fullPath = jstr(jn, "path");
            nd.name = jstr(jn, "name");
            nd.parentIndex = (int)jnum(jn, "parent", -1);
            nd.isMesh = jbool(jn, "isMesh", false);
            nd.meshIndex = (int)jnum(jn, "meshIndex", -1);
            nd.isInstancer = jbool(jn, "isInstancer", false);
            nd.instancerIndex = (int)jnum(jn, "instancerIndex", -1);
            nd.isInstancerPrototype = (jstr(jn, "role") == "prototype");
            nd.hasTrs = jbool(jn, "hasTrs", false);
            nd.chanTr = (int)jnum(jn, "chanTr", -1);
            nd.chanRot = (int)jnum(jn, "chanRot", -1);
            nd.chanSc = (int)jnum(jn, "chanSc", -1);
            nd.chanWeights = (int)jnum(jn, "chanWeights", -1);
            geoArchiveMatIdentity(nd.localMatrix);
            if (jn.contains("matrix") && jn["matrix"].is_array() && jn["matrix"].size() == 16) {
                for (int i = 0; i < 16; ++i) {
                    nd.localMatrix[i] = jn["matrix"][i].is_number()
                        ? jn["matrix"][i].get<float>() : 0.0f;
                }
            }
            if (jn.contains("anim") && jn["anim"].is_object()) {
                const json& ja = jn["anim"];
                fillTimes(ja, nd.animTimes);
                nd.animMatrices = getF32(ja, "matrices", bin);
            }
            result.nodes.push_back(nd);
        }
    }

    // instancers
    if (m.contains("instancers") && m["instancers"].is_array()) {
        for (const json& ji : m["instancers"]) {
            GeoArchiveInstancerData inst;
            inst.name = jstr(ji, "name");
            inst.fullPath = jstr(ji, "path");
            if (ji.contains("prototypes") && ji["prototypes"].is_array()) {
                for (const json& jp : ji["prototypes"]) {
                    GeoArchiveInstancerPrototype proto;
                    proto.fullPath = jstr(jp, "path");
                    proto.name = jstr(jp, "name");
                    proto.instanceCount = (int)jnum(jp, "instanceCount", 0);
                    if (jp.contains("meshIndices") && jp["meshIndices"].is_array()) {
                        for (const json& mi : jp["meshIndices"]) {
                            if (mi.is_number()) proto.meshIndices.push_back(mi.get<int>());
                        }
                    }
                    if (jp.contains("meshPaths") && jp["meshPaths"].is_array()) {
                        for (const json& mp : jp["meshPaths"]) {
                            proto.meshPaths.push_back(mp.is_string() ? mp.get<std::string>() : std::string());
                        }
                    }
                    if (jp.contains("meshNames") && jp["meshNames"].is_array()) {
                        for (const json& mn : jp["meshNames"]) {
                            proto.meshNames.push_back(mn.is_string() ? mn.get<std::string>() : std::string());
                        }
                    }
                    proto.restTransforms = getF32(jp, "transforms", bin);
                    if (jp.contains("anim") && jp["anim"].is_object()) {
                        const json& ja = jp["anim"];
                        fillTimes(ja, proto.animTimes);
                        proto.animTransforms = getF32(ja, "transforms", bin);
                        if (ja.contains("counts") && ja["counts"].is_array()) {
                            for (const json& c : ja["counts"]) {
                                if (c.is_number())
                                    proto.animCounts.push_back(c.get<int>());
                            }
                        }
                    }
                    inst.prototypes.push_back(proto);
                }
            }
            result.instancers.push_back(inst);
        }
    }
    if (dbg) {
        for (std::size_t ii = 0; ii < result.instancers.size(); ++ii) {
            const GeoArchiveInstancerData& inst = result.instancers[ii];
            int total = 0;
            for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
                const GeoArchiveInstancerPrototype& p = inst.prototypes[pi];
                total += (p.instanceCount > 0) ? p.instanceCount
                                               : (int)(p.restTransforms.size() / 16);
            }
            std::fprintf(stderr, "[GEOIO] instancer %zu '%s' prototypes=%zu instances=%d",
                         ii, inst.fullPath.c_str(), inst.prototypes.size(), total);
            if (!inst.prototypes.empty()) {
                std::fprintf(stderr, " first='%s' meshes=%zu",
                             inst.prototypes[0].fullPath.c_str(),
                             inst.prototypes[0].meshIndices.size());
            }
            std::fprintf(stderr, "\n");
        }
    }

    stamp("nodes+inst");
    // scene objects
    if (m.contains("sceneObjects") && m["sceneObjects"].is_array()) {
        for (const json& jo : m["sceneObjects"]) {
            GeoArchiveSceneObject so;
            so.path = jstr(jo, "path");
            so.name = jstr(jo, "name");
            so.type = jstr(jo, "type");
            result.sceneObjects.push_back(so);
        }
    }

    if (result.nodes.empty()) {
        err = "neutral archive contains no nodes";
        return result;
    }
    if (!report(0.99)) {
        err = "cancelled";
        return result;
    }
    result.ok = true;
    report(1.0);
    return result;
}

GeoArchiveResult
parseUsdNeutralArchive(const unsigned char* fileData, std::size_t fileSize,
                       const std::string& label, std::string& err,
                       const std::function<bool(double)>* progress)
{
    GeoArchiveResult result;
    err.clear();
    if (fileSize < 16 || std::memcmp(fileData, kUsdArcMagic, 8) != 0) {
        err = "bad neutral archive magic";
        return result;
    }
    unsigned long long jsonLen = 0;
    std::memcpy(&jsonLen, fileData + 8, sizeof(jsonLen));
    if (jsonLen > fileSize - 16) {
        err = "truncated neutral archive JSON";
        return result;
    }
    return parseUsdNeutralArchiveParts(
        fileData + 16, (std::size_t)jsonLen,
        fileData + 16 + (std::size_t)jsonLen,
        fileSize - 16 - (std::size_t)jsonLen,
        label, err, progress);
}

namespace {

bool
readNeutralManifest(const std::string& neutralPath, json& m, std::string& err)
{
    err.clear();
    std::ifstream in(neutralPath.c_str(), std::ios::binary);
    if (!in) {
        err = "cannot open neutral archive " + neutralPath;
        return false;
    }
    char magic[8];
    in.read(magic, 8);
    if (!in || std::memcmp(magic, "USDARC1\n", 8) != 0) {
        err = "bad neutral archive magic";
        return false;
    }
    unsigned long long jsonLen = 0;
    in.read(reinterpret_cast<char*>(&jsonLen), sizeof(jsonLen));
    if (!in) {
        err = "truncated neutral archive header";
        return false;
    }
    std::vector<char> jsonBytes((std::size_t)jsonLen);
    if (jsonLen && !in.read(jsonBytes.data(), (std::streamsize)jsonLen)) {
        err = "truncated neutral archive JSON";
        return false;
    }
    try {
        m = json::parse(jsonBytes.begin(), jsonBytes.end());
    } catch (const std::exception& e) {
        err = std::string("neutral archive JSON parse failed: ") + e.what();
        return false;
    }
    if (!m.is_object() || jstr(m, "format") != "natron-geoarchive") {
        err = "not a natron-geoarchive manifest";
        return false;
    }
    return true;
}

void
fillFloatArray(const json& o, const char* k, float* out, int n)
{
    if (!o.contains(k) || !o[k].is_array() || (int)o[k].size() < n) return;
    for (int i = 0; i < n; ++i) {
        if (o[k][i].is_number()) out[i] = o[k][i].get<float>();
    }
}

} // namespace


GeoArchiveResult
loadUsdNeutralArchive(const std::string& neutralPath, std::string& err,
                      const std::function<bool(double)>* progress)
{
    MappedFile mapping;
    if (!envTruthy("NATRON_USD_NO_MMAP") && mapping.open(neutralPath)) {
        return parseUsdNeutralArchive(mapping.data(), mapping.size(),
                                      neutralPath, err, progress);
    }
    std::ifstream in(neutralPath.c_str(), std::ios::binary);
    GeoArchiveResult failed;
    if (!in) {
        err = "cannot open neutral archive " + neutralPath;
        return failed;
    }
    in.seekg(0, std::ios::end);
    const std::streamoff endPos = in.tellg();
    if (endPos <= 16) {
        err = "truncated neutral archive header";
        return failed;
    }
    in.seekg(0, std::ios::beg);
    std::vector<unsigned char> buf((std::size_t)endPos);
    in.read(reinterpret_cast<char*>(buf.data()), (std::streamsize)buf.size());
    if (!in) {
        err = "cannot read neutral archive " + neutralPath;
        return failed;
    }
    return parseUsdNeutralArchive(buf.data(), buf.size(), neutralPath, err,
                                  progress);
}

GeoArchiveResult
loadUsdNeutralArchiveFromMemory(const unsigned char* data, std::size_t size,
                                std::string& err,
                                const std::function<bool(double)>* progress)
{
    if (size >= 8 && std::memcmp(data, kUsdStreamMagic, 8) == 0) {
        const UsdStreamParts p = splitUsdStream(data, size);
        if (!p.ok) {
            err = "truncated streamed neutral archive";
            return GeoArchiveResult();
        }
        return parseUsdNeutralArchiveParts(
            p.manifest, p.manifestLen, p.body, p.bodyLen, "<stream>", err,
            progress);
    }
    return parseUsdNeutralArchive(data, size, "<stream>", err, progress);
}

bool
listUsdSceneObjectsViaHelper(const std::string& sourcePath,
                             std::vector<GeoArchiveCameraData>* cameras,
                             std::vector<GeoArchiveLightData>* lights,
                             std::string& err)
{
    err.clear();
    if (cameras) cameras->clear();
    if (lights) lights->clear();

    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    if (native.empty()) {
        err = "native OpenUSD helper not found (stage bin/usdhelper or set "
              "NATRON_USD_HELPER_NATIVE)";
        return false;
    }

    // Reuse the archive the geometry load already produced for this file
    // version; only spawn the helper when it is absent.
    const std::string outPath = tempDir() + "/natron_usd_" +
        cacheKey(sourcePath, script, native) + ".usdarc";
    struct stat st;
    if (stat(outPath.c_str(), &st) != 0) {
        const std::string logPath = outPath + ".log";
        int rc = -1;
        if (!native.empty()) {
            rc = runNativeHelper(native, sourcePath, outPath, logPath);
            if (rc != 0) std::remove(outPath.c_str());
        }
        if (rc != 0) {
            err = "OpenUSD helper failed (exit " + std::to_string(rc) + ")";
            return false;
        }
    }

    json m;
    if (!readNeutralManifest(outPath, m, err)) {
        return false;
    }

    if (cameras && m.contains("cameras") && m["cameras"].is_array()) {
        for (const json& jc : m["cameras"]) {
            GeoArchiveCameraData c;
            c.path = jstr(jc, "path");
            c.name = jstr(jc, "name");
            fillFloatArray(jc, "world", c.world, 16);
            c.focalLength = jnum(jc, "focalLength", c.focalLength);
            c.hAperture = jnum(jc, "hAperture", c.hAperture);
            c.vAperture = jnum(jc, "vAperture", c.vAperture);
            c.nearClip = jnum(jc, "nearClip", c.nearClip);
            c.farClip = jnum(jc, "farClip", c.farClip);
            c.orthographic = jbool(jc, "orthographic", c.orthographic);
            c.shiftX = jnum(jc, "shiftX", c.shiftX);
            c.shiftY = jnum(jc, "shiftY", c.shiftY);
            c.sensorFit = (int)jnum(jc, "sensorFit", c.sensorFit);
            c.fStop = jnum(jc, "fStop", c.fStop);
            c.focusDistance = jnum(jc, "focusDistance", c.focusDistance);
            // Panoramic (VR) camera (custom cycles:* attributes; panoType < 0 = none)
            c.panoType = (int)jnum(jc, "panoType", -1.0);
            c.fisheyeFov = jnum(jc, "fisheyeFov", c.fisheyeFov);
            c.fisheyeLens = jnum(jc, "fisheyeLens", c.fisheyeLens);
            c.latitudeMin = jnum(jc, "latitudeMin", c.latitudeMin);
            c.latitudeMax = jnum(jc, "latitudeMax", c.latitudeMax);
            c.longitudeMin = jnum(jc, "longitudeMin", c.longitudeMin);
            c.longitudeMax = jnum(jc, "longitudeMax", c.longitudeMax);
            c.fisheyePolyK[0] = jnum(jc, "fisheyeK0", 0.0);
            c.fisheyePolyK[1] = jnum(jc, "fisheyeK1", 0.0);
            c.fisheyePolyK[2] = jnum(jc, "fisheyeK2", 0.0);
            c.fisheyePolyK[3] = jnum(jc, "fisheyeK3", 0.0);
            c.fisheyePolyK[4] = jnum(jc, "fisheyeK4", 0.0);
            c.cylUMin = jnum(jc, "cylUMin", c.cylUMin);
            c.cylUMax = jnum(jc, "cylUMax", c.cylUMax);
            c.cylVMin = jnum(jc, "cylVMin", c.cylVMin);
            c.cylVMax = jnum(jc, "cylVMax", c.cylVMax);
            c.cylRadius = jnum(jc, "cylRadius", c.cylRadius);
            c.interocular = jnum(jc, "interocular", c.interocular);
            c.convergence = jnum(jc, "convergence", c.convergence);
            c.convergenceMode = (int)jnum(jc, "convergenceMode", c.convergenceMode);
            c.poleMerge = jbool(jc, "poleMerge", c.poleMerge);
            c.poleMergeFrom = jnum(jc, "poleMergeFrom", c.poleMergeFrom);
            c.poleMergeTo = jnum(jc, "poleMergeTo", c.poleMergeTo);
            cameras->push_back(c);
        }
    }
    if (lights && m.contains("lights") && m["lights"].is_array()) {
        for (const json& jl : m["lights"]) {
            GeoArchiveLightData l;
            l.path = jstr(jl, "path");
            l.name = jstr(jl, "name");
            fillFloatArray(jl, "world", l.world, 16);
            l.kind = (int)jnum(jl, "kind", l.kind);
            fillFloat3(jl, "color", l.color);
            l.intensity = jnum(jl, "intensity", l.intensity);
            l.exposure = jnum(jl, "exposure", l.exposure);
            l.radius = jnum(jl, "radius", l.radius);
            l.width = jnum(jl, "width", l.width);
            l.height = jnum(jl, "height", l.height);
            l.length = jnum(jl, "length", l.length);
            l.angle = jnum(jl, "angle", l.angle);
            l.textureFile = jstr(jl, "textureFile");
            l.iesFile = jstr(jl, "iesFile");
            l.iesAngleScale = jnum(jl, "iesAngleScale", 0.0);
            l.iesNormalize = jbool(jl, "iesNormalize", false);
            lights->push_back(l);
        }
    }

    if (std::getenv("NATRON_DEBUG_GEOIO")) {
        std::fprintf(stderr,
                     "[GEOIO] helper scene objects '%s': cameras=%d lights=%d\n",
                     sourcePath.c_str(), cameras ? (int)cameras->size() : 0,
                     lights ? (int)lights->size() : 0);
    }
    return true;
}

GeoArchiveResult
loadUsdArchiveViaOpenUsdHelper(const std::string& sourcePath, std::string& err,
                               const std::function<bool(double)>* progress)
{
    GeoArchiveResult result;
    err.clear();

    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    if (native.empty()) {
        err = "native OpenUSD helper not found (stage bin/usdhelper or set "
              "NATRON_USD_HELPER_NATIVE)";
        return result;
    }

    const std::string outPath = tempDir() + "/natron_usd_" +
        cacheKey(sourcePath, script, native) + ".usdarc";
    const std::string logPath = outPath + ".log";

    const bool dbgUsd = (std::getenv("NATRON_DEBUG_GEOIO") != NULL);
    auto dumpHelperLog = [&]() {
        if (!dbgUsd) return;
        std::ifstream lf(logPath.c_str(), std::ios::binary);
        if (!lf) return;
        std::string log((std::istreambuf_iterator<char>(lf)),
                        std::istreambuf_iterator<char>());
        if (!log.empty())
            std::fprintf(stderr, "[GEOIO] OpenUSD helper: %s\n", log.c_str());
    };

    struct stat st;
    const bool haveArchive = (stat(outPath.c_str(), &st) == 0);
    if (haveArchive) {
        const std::chrono::steady_clock::time_point tParse =
            std::chrono::steady_clock::now();
        result = loadUsdNeutralArchive(outPath, err, progress);
        if (dbgUsd) {
            const std::chrono::duration<double> dp =
                std::chrono::steady_clock::now() - tParse;
            std::fprintf(stderr,
                         "[GEOIO] usd parse-total %.3fs (cached=1)\n",
                         dp.count());
        }
        if (result.ok) return result;
        if (err == "cancelled") return result;
        // Corrupt/stale cache: drop it and stream a fresh archive below.
        std::remove(outPath.c_str());
    }

    // Cold path: stream the archive over a pipe instead of writing a temp
    // file, so the helper's 922 MB write is off the load path. The buffer is
    // persisted in the background for later (warm) loads.
    std::shared_ptr<std::vector<unsigned char> > buffer =
        std::make_shared<std::vector<unsigned char> >();
    const std::chrono::steady_clock::time_point tHelper =
        std::chrono::steady_clock::now();
    const int rc = runNativeHelperStream(native, sourcePath, *buffer, logPath,
                                         progress);
    if (dbgUsd) {
        const std::chrono::duration<double> dh =
            std::chrono::steady_clock::now() - tHelper;
        std::fprintf(stderr, "[GEOIO] usd helper-run %.3fs\n", dh.count());
    }
    if (rc != 0) {
        if (rc == -2) {
            err = "cancelled";
            return result;
        }
        err = "OpenUSD helper failed (exit " + std::to_string(rc) + ")";
        std::ifstream lf(logPath.c_str(), std::ios::binary);
        if (lf) {
            std::string log((std::istreambuf_iterator<char>(lf)),
                            std::istreambuf_iterator<char>());
            std::size_t nl = log.find_last_not_of(" \t\r\n");
            if (nl != std::string::npos) err += ": " + log.substr(0, nl + 1);
        }
        return result;
    }
    dumpHelperLog();

    const std::chrono::steady_clock::time_point tParse =
        std::chrono::steady_clock::now();
    result = loadUsdNeutralArchiveFromMemory(buffer->data(), buffer->size(),
                                             err, progress);
    if (dbgUsd) {
        const std::chrono::duration<double> dp =
            std::chrono::steady_clock::now() - tParse;
        std::fprintf(stderr, "[GEOIO] usd parse-total %.3fs (cached=0, "
                             "streamed=%zu MB)\n",
                     dp.count(), buffer->size() >> 20);
    }
    if (result.ok) {
        scheduleArchiveCacheWrite(outPath, buffer);
        cleanupArchiveCache(outPath);
    } else if (err.empty()) {
        err = "OpenUSD helper produced no archive";
    }
    return result;
}

namespace {

// Linear sample of a track (nComp floats per time) at absolute time `t`.
// Out-of-range times clamp to the first/last sample.
void
sampleTrack(const std::vector<double>& times, const std::vector<float>& values,
            int nComp, double t, float* out)
{
    const std::size_t n = times.size();
    if (n == 0 || nComp <= 0 ||
        values.size() < n * (std::size_t)nComp) {
        return;
    }
    const std::size_t stride = (std::size_t)nComp;
    if (t <= times.front()) {
        std::memcpy(out, &values[0], sizeof(float) * stride);
        return;
    }
    if (t >= times.back()) {
        std::memcpy(out, &values[(n - 1) * stride], sizeof(float) * stride);
        return;
    }
    std::size_t hi = 1;
    while (hi < n && times[hi] < t) ++hi;
    if (hi >= n) {
        std::memcpy(out, &values[(n - 1) * stride], sizeof(float) * stride);
        return;
    }
    const std::size_t lo = hi - 1;
    const double span = times[hi] - times[lo];
    const float a = (span > 1e-12) ? (float)((t - times[lo]) / span) : 0.0f;
    const float* v0 = &values[lo * stride];
    const float* v1 = &values[hi * stride];
    for (int c = 0; c < nComp; ++c) {
        out[c] = v0[c] + (v1[c] - v0[c]) * a;
    }
}

bool
instancerProtoAnimValid(const GeoArchiveInstancerPrototype& proto)
{
    if (proto.animTimes.empty()) return false;
    if (!proto.animCounts.empty()) {
        if (proto.animCounts.size() != proto.animTimes.size()) return false;
        std::size_t sum = 0;
        for (int c : proto.animCounts) {
            if (c < 0) return false;
            sum += (std::size_t)c * 16;
        }
        return sum == proto.animTransforms.size();
    }
    return !proto.restTransforms.empty() &&
           proto.animTransforms.size() ==
               proto.animTimes.size() * proto.restTransforms.size();
}

void
sampleInstancerProto(const GeoArchiveInstancerPrototype& proto, double target,
                     std::vector<float>& out, int& outCount)
{
    out.clear();
    outCount = 0;
    if (proto.animTimes.empty()) {
        out = proto.restTransforms;
        outCount = (int)(out.size() / 16);
        return;
    }
    const std::size_t n = proto.animTimes.size();
    const bool variable = !proto.animCounts.empty();
    auto countAt = [&](std::size_t i) -> int {
        if (variable)
            return (i < proto.animCounts.size()) ? proto.animCounts[i] : 0;
        return (int)(proto.restTransforms.size() / 16);
    };
    auto offsetAt = [&](std::size_t i) -> std::size_t {
        if (!variable) return i * proto.restTransforms.size();
        std::size_t off = 0;
        for (std::size_t k = 0; k < i && k < proto.animCounts.size(); ++k)
            off += (std::size_t)proto.animCounts[k] * 16;
        return off;
    };
    auto copyFrame = [&](std::size_t idx) {
        const int c = countAt(idx);
        const std::size_t off = offsetAt(idx);
        const std::size_t len = (std::size_t)c * 16;
        if (off + len <= proto.animTransforms.size()) {
            out.assign(proto.animTransforms.begin() + (std::ptrdiff_t)off,
                       proto.animTransforms.begin() +
                           (std::ptrdiff_t)(off + len));
        } else {
            out.clear();
        }
        outCount = (int)(out.size() / 16);
    };

    if (target <= proto.animTimes.front()) { copyFrame(0); return; }
    if (target >= proto.animTimes.back()) { copyFrame(n - 1); return; }
    std::size_t hi = 1;
    while (hi < n && proto.animTimes[hi] < target) ++hi;
    if (hi >= n) { copyFrame(n - 1); return; }
    const std::size_t lo = hi - 1;
    const int cLo = countAt(lo);
    const int cHi = countAt(hi);
    if (cLo == cHi) {
        const std::size_t offLo = offsetAt(lo);
        const std::size_t offHi = offsetAt(hi);
        const std::size_t len = (std::size_t)cLo * 16;
        if (offLo + len > proto.animTransforms.size() ||
            offHi + len > proto.animTransforms.size()) {
            return;
        }
        const double span = proto.animTimes[hi] - proto.animTimes[lo];
        const float a = (span > 1e-12)
            ? (float)((target - proto.animTimes[lo]) / span) : 0.0f;
        out.resize(len);
        for (std::size_t i = 0; i < len; ++i) {
            out[i] = proto.animTransforms[offLo + i] * (1.0f - a) +
                     proto.animTransforms[offHi + i] * a;
        }
        outCount = cLo;
    } else {
        const bool chooseHi = (target - proto.animTimes[lo]) >=
                              (proto.animTimes[hi] - target);
        copyFrame(chooseHi ? hi : lo);
    }
}

} // namespace

bool
evaluateUsdNeutralArchiveFrame(const GeoArchiveResult& data, double srcTime,
                               GeoArchiveFrameEval& out, std::string& /*err*/,
                               const GeoArchiveMorphOverride* /*morphOverride*/)
{
    const double target = data.animTimeBegin + srcTime;

    out.nodeLocals.assign(data.nodes.size() * 16, 0.0f);
    for (std::size_t i = 0; i < data.nodes.size(); ++i) {
        const GeoArchiveNodeData& nd = data.nodes[i];
        float* local = &out.nodeLocals[i * 16];
        const bool animated = !nd.animTimes.empty() &&
            nd.animMatrices.size() == nd.animTimes.size() * 16;
        if (animated) {
            sampleTrack(nd.animTimes, nd.animMatrices, 16, target, local);
        } else {
            std::memcpy(local, nd.localMatrix, 16 * sizeof(float));
        }
    }

    out.deformed.resize(data.meshes.size());
    for (std::size_t m = 0; m < data.meshes.size(); ++m) {
        const GeoArchiveMeshData& md = data.meshes[m];
        if (!md.mesh) {
            out.deformed[m] = MeshDataPtr();
            continue;
        }
        const std::size_t nv = md.mesh->numVertices;
        const bool animated = !md.animTimes.empty() && nv > 0 &&
            md.animPoints.size() == md.animTimes.size() * nv * 3;
        if (!animated) {
            out.deformed[m] = md.mesh;
            continue;
        }
        // Fast path: copy the rest mesh and replace only the vertices -
        // topology, per-corner UVs, vertex colors and edge indices stay valid.
        MeshDataPtr dm(new MeshData(*md.mesh));
        dm->vertices.resize(nv * 3);
        sampleTrack(md.animTimes, md.animPoints, (int)(nv * 3), target,
                    dm->vertices.data());
        // Per-frame authored normals (helper 0.13.0): sample the corner track
        // and renormalise (linear interpolation of unit normals is fine after
        // renormalising).
        const std::size_t corners = md.mesh->faceIndices.size();
        const bool animNormals = corners > 0 &&
            md.animNormals.size() == md.animTimes.size() * corners * 3;
        if (animNormals) {
            dm->normals.resize(corners * 3);
            sampleTrack(md.animTimes, md.animNormals, (int)(corners * 3),
                        target, dm->normals.data());
            for (std::size_t i = 0; i + 2 < dm->normals.size(); i += 3) {
                const double x = dm->normals[i];
                const double y = dm->normals[i + 1];
                const double z = dm->normals[i + 2];
                const double len = std::sqrt(x * x + y * y + z * z);
                if (len > 1e-12) {
                    dm->normals[i]     = (float)(x / len);
                    dm->normals[i + 1] = (float)(y / len);
                    dm->normals[i + 2] = (float)(z / len);
                }
            }
            dm->hasNormals = true;
        }
        bumpMeshVersion(*dm);
        out.deformed[m] = dm;
    }

    // Animated PointInstancer transforms: per prototype, its N instance
    // matrices are stored as per-time blocks (N*16 floats each). Concatenate
    // prototypes in order so consumers can replace each prototype's
    // restTransforms from the same slice offsets.
    out.instancerTransforms.assign(data.instancers.size(),
                                   std::vector<float>());
    out.instancerCounts.assign(data.instancers.size(), std::vector<int>());
    for (std::size_t ii = 0; ii < data.instancers.size(); ++ii) {
        const GeoArchiveInstancerData& inst = data.instancers[ii];
        bool anyAnim = false;
        for (const GeoArchiveInstancerPrototype& proto : inst.prototypes) {
            if (instancerProtoAnimValid(proto)) { anyAnim = true; break; }
        }
        if (!anyAnim) continue;
        std::vector<float>& full = out.instancerTransforms[ii];
        std::vector<int>& counts = out.instancerCounts[ii];
        counts.resize(inst.prototypes.size(), 0);
        for (std::size_t pi = 0; pi < inst.prototypes.size(); ++pi) {
            const GeoArchiveInstancerPrototype& proto = inst.prototypes[pi];
            std::vector<float> block;
            int count = 0;
            if (instancerProtoAnimValid(proto)) {
                sampleInstancerProto(proto, target, block, count);
            } else {
                block = proto.restTransforms;
                count = (int)(block.size() / 16);
            }
            counts[pi] = count;
            full.insert(full.end(), block.begin(), block.end());
        }
    }
    return true;
}

namespace {

struct UsdPrefetchState
{
    bool done = false;
    bool failed = false;
    std::string err;
};

std::mutex g_usdPrefetchMutex;
std::map<std::string, UsdPrefetchState> g_usdPrefetch;

} // namespace

bool
usdArchiveCacheExists(const std::string& sourcePath)
{
    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    if (native.empty()) return false;
    const std::string outPath = tempDir() + "/natron_usd_" +
        cacheKey(sourcePath, script, native) + ".usdarc";
    struct stat st;
    return stat(outPath.c_str(), &st) == 0;
}

void
usdPrefetchArchive(const std::string& sourcePath)
{
    std::string py, script, native;
    resolveHelperPaths(py, script);
    resolveNativeHelper(native);
    if (native.empty()) return;
    const std::string outPath = tempDir() + "/natron_usd_" +
        cacheKey(sourcePath, script, native) + ".usdarc";
    struct stat st;
    if (stat(outPath.c_str(), &st) == 0) {
        std::lock_guard<std::mutex> lk(g_usdPrefetchMutex);
        UsdPrefetchState s;
        s.done = true;
        g_usdPrefetch[sourcePath] = s;
        return;
    }
    {
        std::lock_guard<std::mutex> lk(g_usdPrefetchMutex);
        std::map<std::string, UsdPrefetchState>::iterator it =
            g_usdPrefetch.find(sourcePath);
        if (it != g_usdPrefetch.end() && !it->second.done &&
            !it->second.failed) {
            return;
        }
        g_usdPrefetch[sourcePath] = UsdPrefetchState();
    }
    try {
        std::thread([sourcePath, outPath, native]() {
            UsdPrefetchState s;
            std::vector<unsigned char> buf;
            const std::string logPath = outPath + ".log";
            const int rc = runNativeHelperStream(native, sourcePath, buf,
                                                 logPath, nullptr);
            if (rc == 0 && !buf.empty()) {
                const std::string tmpPath = outPath + ".prefetch.usdarc";
                FILE* f = std::fopen(tmpPath.c_str(), "wb");
                bool wrote = false;
                if (f) {
                    wrote = writeUsdarcForCache(f, buf.data(), buf.size());
                    std::fclose(f);
                }
                if (wrote) {
#ifdef _WIN32
                    MoveFileExA(tmpPath.c_str(), outPath.c_str(),
                                MOVEFILE_REPLACE_EXISTING);
#else
                    std::rename(tmpPath.c_str(), outPath.c_str());
#endif
                    cleanupArchiveCache(outPath);
                    s.done = true;
                } else {
                    std::remove(tmpPath.c_str());
                    s.failed = true;
                    s.err = "cannot write OpenUSD archive cache";
                }
            } else {
                s.failed = true;
                s.err = "OpenUSD helper failed (exit " +
                        std::to_string(rc) + ")";
            }
            std::lock_guard<std::mutex> lk(g_usdPrefetchMutex);
            g_usdPrefetch[sourcePath] = s;
        }).detach();
    } catch (...) {
        std::lock_guard<std::mutex> lk(g_usdPrefetchMutex);
        UsdPrefetchState s;
        s.failed = true;
        s.err = "cannot start OpenUSD prefetch";
        g_usdPrefetch[sourcePath] = s;
    }
}

bool
usdPrefetchStatus(const std::string& sourcePath, bool& done, bool& failed,
                  std::string& err)
{
    {
        std::lock_guard<std::mutex> lk(g_usdPrefetchMutex);
        std::map<std::string, UsdPrefetchState>::const_iterator it =
            g_usdPrefetch.find(sourcePath);
        if (it != g_usdPrefetch.end()) {
            done = it->second.done;
            failed = it->second.failed;
            err = it->second.err;
        } else {
            done = failed = false;
            err.clear();
        }
    }
    if (!done && !failed && usdArchiveCacheExists(sourcePath)) done = true;
    return true;
}

NATRON_NAMESPACE_EXIT


