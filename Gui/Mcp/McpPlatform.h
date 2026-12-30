/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_MCP_MCPPLATFORM_H
#define NATRON_GUI_MCP_MCPPLATFORM_H

#include <QString>
#include <QStringList>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/// Small cross-platform (Windows / Linux / macOS) process helpers used by the
/// session lifecycle tools.
namespace McpPlatform {

bool isProcessAlive(qint64 pid);

/// Terminates a process (graceful first, then forced). Returns true when the
/// process is no longer alive (or the pid is invalid).
bool terminateProcess(qint64 pid, int timeoutMs = 5000);

/// Starts a detached process. Returns its pid, or -1 on failure.
qint64 spawnDetached(const QString& program, const QStringList& args, const QString& workingDir);

} // namespace McpPlatform

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MCP_MCPPLATFORM_H
