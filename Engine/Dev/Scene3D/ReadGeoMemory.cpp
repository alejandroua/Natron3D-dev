/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

// Available-memory probe used to gate the single-mesh flatten of huge
// instanced USD scenes (see ReadGeo::loadSceneGeo). Kept in its own
// translation unit so <windows.h> cannot pollute the Qt/Python-heavy
// ReadGeo.cpp.

#if defined(_WIN32)
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#  ifndef WIN32_LEAN_AND_MEAN
#    define WIN32_LEAN_AND_MEAN
#  endif
#  include <windows.h>
#elif defined(__unix__) || defined(__APPLE__)
#  include <unistd.h>
#endif

#include "ReadGeoImport.h"

#include <cstddef>

NATRON_NAMESPACE_ENTER

std::size_t
geoAvailableMemoryBytes()
{
#if defined(_WIN32)
    MEMORYSTATUSEX ms;
    ms.dwLength = sizeof(ms);
    if (GlobalMemoryStatusEx(&ms)) {
        return (std::size_t)ms.ullAvailPhys;
    }
#elif defined(_SC_AVPHYS_PAGES) && defined(_SC_PAGESIZE)
    const long pages = sysconf(_SC_AVPHYS_PAGES);
    const long page = sysconf(_SC_PAGESIZE);
    if (pages > 0 && page > 0) {
        return (std::size_t)pages * (std::size_t)page;
    }
#endif
    return 0;
}

NATRON_NAMESPACE_EXIT
