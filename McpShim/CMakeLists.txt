# ***** BEGIN LICENSE BLOCK *****
# This file is part of Natron <https://natrongithub.github.io/>,
# (C) 2018-2023 The Natron developers
#
# Natron is free software: you can redistribute it and/or modify
# it under the terms of the GNU General Public License as published by
# the Free Software Foundation; either version 2 of the License, or
# (at your option) any later version.
# ***** END LICENSE BLOCK *****

# natron-mcp: optional standalone stdio <-> HTTP shim for MCP clients that can
# only launch a subprocess speaking MCP over stdin/stdout. It contains no tool
# logic and does not link against NatronEngine; it forwards to the built-in
# HTTP server of a running Natron GUI instance.

if(CMAKE_SOURCE_DIR STREQUAL CMAKE_CURRENT_SOURCE_DIR)
    # Allow configuring this directory standalone (cross-platform build/CI smoke).
    cmake_minimum_required(VERSION 3.16)
    project(natron-mcp LANGUAGES CXX)
    set(CMAKE_CXX_STANDARD 17)
    set(CMAKE_CXX_STANDARD_REQUIRED ON)
endif()

if(NOT TARGET Qt::Core)
    find_package(Qt6 REQUIRED COMPONENTS Core Network)
endif()

add_executable(natron-mcp natron-mcp.cpp)

target_link_libraries(natron-mcp PRIVATE
    Qt::Core
    Qt::Network
)

if(WIN32)
    target_link_libraries(natron-mcp PRIVATE user32)
    # The top-level build adds -mwindows/-municode; this tool is a console
    # executable (stdin/stdout are the MCP transport).
    target_link_options(natron-mcp PRIVATE -mconsole)
elseif(APPLE)
    # OS-level modal scanning/dismissal via Accessibility (AXUIElement) with a
    # CGWindowList fallback when Accessibility permission is not granted.
    target_link_libraries(natron-mcp PRIVATE
        "-framework ApplicationServices"
        "-framework CoreGraphics"
    )
elseif(UNIX)
    # OS-level modal scanning/dismissal on X11 desktops (Wayland reports
    # unsupported, like the old Windows-only fallback did elsewhere).
    find_package(X11 QUIET)
    if(X11_FOUND)
        target_compile_definitions(natron-mcp PRIVATE NATRON_MCP_HAVE_X11=1)
        target_include_directories(natron-mcp PRIVATE ${X11_INCLUDE_DIR})
        target_link_libraries(natron-mcp PRIVATE ${X11_LIBRARIES})
    endif()
endif()

# Keep it next to the dev-build GUI executable (App/Natron.exe etc.).
set_target_properties(natron-mcp PROPERTIES
    RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/App"
)

if(DEFINED CMAKE_INSTALL_BINDIR)
    install(TARGETS natron-mcp RUNTIME DESTINATION "${CMAKE_INSTALL_BINDIR}")
else()
    install(TARGETS natron-mcp RUNTIME DESTINATION bin)
endif()
