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

#include "LiveLinkIPC.h"

#ifndef _WIN32

#include <cerrno>
#include <cstring>
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

NATRON_NAMESPACE_ENTER

namespace NatronLiveLink {

static const std::uint64_t kMaxMapBytes = 3840ull * 2160ull * 16ull + kHeaderSize + (1ull << 20);

// POSIX shm names must not contain '/': strip any Windows-style namespace prefix.
static std::string
shmLeaf(const std::string& name)
{
    std::size_t p = name.find_last_of("/\\");
    return p == std::string::npos ? name : name.substr(p + 1);
}

bool
ShmRing::attach(const std::string& name)
{
    detach();
    std::string leaf = shmLeaf(name);
    int fd = ::shm_open(leaf.c_str(), O_RDWR | O_CREAT, 0666);
    if (fd < 0) {
        return false;
    }
    struct stat st;
    if (::fstat(fd, &st) != 0) {
        ::close(fd);
        return false;
    }
    if (st.st_size == 0) {
        // we created it: reserve the full budget (sparse file in /dev/shm)
        if (::ftruncate(fd, static_cast<off_t>(kMaxMapBytes)) != 0) {
            ::close(fd);
            return false;
        }
    }
    void* view = ::mmap(nullptr, kMaxMapBytes, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (view == MAP_FAILED) {
        ::close(fd);
        return false;
    }
    fd_ = fd;
    base_ = static_cast<unsigned char*>(view);
    mapSize_ = kMaxMapBytes;
    name_ = name;
    return true;
}

void
ShmRing::detach()
{
    if (base_) {
        ::munmap(base_, mapSize_);
        base_ = nullptr;
    }
    if (fd_ >= 0) {
        ::close(fd_);
        fd_ = -1;
    }
    name_.clear();
    mapSize_ = 0;
}

} // namespace NatronLiveLink

NATRON_NAMESPACE_EXIT

#endif // !_WIN32
