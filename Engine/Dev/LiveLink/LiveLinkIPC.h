/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_ENGINE_DEV_LIVELINK_LIVELINKIPC_H
#define NATRON_ENGINE_DEV_LIVELINK_LIVELINKIPC_H

// Cross-process transport for the LiveLink bridge:
//   * ShmRing — attach to the pixel stream's shared-memory ring and pull the
//     latest complete frame (seqlock read, never blocks, never torn).
//   * Session registry helpers — read/write ~/.Natron/livelink/sessions.json
//     (the discovery file shared with the Blender addon).
//
// The control channel (TCP) lives in LiveLinkSource (QtNetwork) — see plan §4.2.

#include "../../../Global/Macros.h"

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "LiveLinkProtocol.h"

NATRON_NAMESPACE_ENTER

namespace NatronLiveLink {

// The protocol constants live in the free namespace ::NatronLiveLink (shared
// shape with the Python side); bring them into scope here.
using namespace ::NatronLiveLink;

struct StreamHeaderInfo
{
    std::uint32_t width = 0;
    std::uint32_t height = 0;
    std::uint32_t format = 0;
    std::uint32_t bytesPerPixel = 0;
    std::uint32_t fpsNum = 0;
    std::uint32_t fpsDen = 0;
    std::uint32_t frameStart = 0;
    std::uint32_t frameEnd = 0;
    std::uint32_t blenderFrame = 0;
    std::uint32_t sceneFlags = 0;
    std::uint32_t scalePct = 100;
    std::string viewTransform;
    std::string colorSpace;
    std::string sessionId;
    std::uint64_t seq = 0;
    std::uint64_t heartbeatMs = 0;  // writer wall clock (UTC ms), per last publish
};

/// A complete frame pulled from the ring.
struct StreamFrame
{
    std::vector<unsigned char> pixels;  // width * height * bytesPerPixel
    StreamHeaderInfo info;
};

// ---- lock-free header access helpers (header memory is plain mapped memory;
// x86_64 8-byte aligned loads are atomic; use GCC/Clang builtins to keep the
// compiler from tearing/reordering them) ----

inline std::uint64_t
loadU64(const volatile std::uint64_t* p)
{
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#else
    return *p;
#endif
}

inline std::uint32_t
loadU32(const volatile std::uint32_t* p)
{
#if defined(__GNUC__) || defined(__clang__)
    return __atomic_load_n(p, __ATOMIC_RELAXED);
#else
    return *p;
#endif
}

inline void
storeU32(volatile std::uint32_t* p, std::uint32_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#else
    *p = v;
#endif
}

inline void
storeU64(volatile std::uint64_t* p, std::uint64_t v)
{
#if defined(__GNUC__) || defined(__clang__)
    __atomic_store_n(p, v, __ATOMIC_RELAXED);
#else
    *p = v;
#endif
}

/**
 * @brief Reader side of the shared-memory ring.
 *
 * Attach is create-or-open on both platforms (first process to attach creates
 * the mapping), so it does not matter whether the Blender addon or Natron came
 * up first. Readers hold write access because they own the slot-state machine
 * (READING/FREE transitions + crash leases).
 */
class ShmRing
{
public:

    ShmRing();
    ~ShmRing();

    /// Attach (create-or-open) a named mapping. Windows names may carry a
    /// "Local\" or "Global\" prefix; on POSIX the name is a file under /dev/shm.
    bool attach(const std::string& name);

    void detach();

    bool isOpen() const
    {
        return base_ != nullptr;
    }

    const std::string& name() const
    {
        return name_;
    }

    /// Read the header without copying pixels. Returns false if not attached.
    bool peekHeader(StreamHeaderInfo* info) const;

    /**
     * @brief Pull the newest complete frame.
     *
     * Returns false when there is nothing newer than *lastSeq (no new frame
     * published) or when the read could not be stabilized within a few
     * retries (extremely hot writer); the caller just polls again.
     */
    bool fetchLatest(std::uint64_t lastSeq,
                     std::vector<unsigned char>* pixels,
                     StreamHeaderInfo* info,
                     std::uint64_t* newSeq) const;

    std::uint64_t seq() const
    {
        return base_ ? loadU64(reinterpret_cast<const volatile std::uint64_t*>(base_ + kOffSeq)) : 0;
    }

private:

    unsigned char* base_ = nullptr;
    std::size_t mapSize_ = 0;
    std::string name_;
#if defined(_WIN32)
    void* handle_ = nullptr;   // HANDLE from CreateFileMappingW
#else
    int fd_ = -1;
#endif
};

// ---- session registry (~/.Natron/livelink/sessions.json) ----

struct SessionInfo
{
    std::string sessionId;
    std::string shmName;
    int controlPort = 0;
    std::string senderApp;
    std::string senderVersion;
    std::string senderScene;
    std::string senderEngine;
    int senderPid = 0;
    std::uint64_t lastHeartbeatMs = 0;  // age in ms at read time
};

/**
 * @brief Read the discovery file. Entries with stale heartbeats (>maxAgeMs, 0 =
 * no filter) are skipped. Returns false when the file does not exist or is not
 * parseable (lastError filled).
 */
bool readSessionRegistry(std::vector<SessionInfo>* sessions, std::uint64_t maxAgeMs, std::string* lastError);

/**
 * @brief Publish the receiver side of a session: set control_port + the
 * receiver object on the entry with the given session_id (read-modify-write,
 * preserving every other field — the sender heartbeats the same file).
 */
bool updateSessionRegistryReceiver(const std::string& sessionId, int controlPort, const std::string& nodeName);

} // namespace NatronLiveLink

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_DEV_LIVELINK_LIVELINKIPC_H
