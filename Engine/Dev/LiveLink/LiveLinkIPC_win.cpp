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

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

NATRON_NAMESPACE_ENTER

namespace NatronLiveLink {

// LiveLink default mapping budget: enough for a 4K RGBA32F stream
// (3840*2160*16 bytes ≈ 265 MB). This is an address-space reservation on a
// page-file-backed section: pages are only committed when the writer touches
// them, so the reservation is free until pixels actually arrive.
static const std::uint64_t kMaxMapBytes = 3840ull * 2160ull * 16ull + kHeaderSize + (1ull << 20);

bool
ShmRing::attach(const std::string& name)
{
    detach();
    std::wstring wname(name.begin(), name.end()); // names are ASCII ("Local\natron-livelink-<uuid>")
    HANDLE h = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                  static_cast<DWORD>(kMaxMapBytes >> 32),
                                  static_cast<DWORD>(kMaxMapBytes & 0xffffffffull),
                                  wname.c_str());
    if (!h) {
        return false;
    }
    // Map the whole section (size 0). The section is at least kMaxMapBytes on
    // either side (whoever created it), which bounds every access we make.
    void* view = MapViewOfFile(h, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    if (!view) {
        CloseHandle(h);
        return false;
    }
    MEMORY_BASIC_INFORMATION mbi;
    mapSize_ = 0;
    if (VirtualQuery(view, &mbi, sizeof(mbi))) {
        mapSize_ = mbi.RegionSize;
    }
    handle_ = h;
    base_ = static_cast<unsigned char*>(view);
    name_ = name;
    return true;
}

void
ShmRing::detach()
{
    if (base_) {
        UnmapViewOfFile(base_);
        base_ = nullptr;
    }
    if (handle_) {
        CloseHandle(handle_);
        handle_ = nullptr;
    }
    name_.clear();
    mapSize_ = 0;
}

} // namespace NatronLiveLink

NATRON_NAMESPACE_EXIT

#endif // _WIN32
