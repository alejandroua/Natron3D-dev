/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_ENGINE_MCP_MCPPYTHONEXEC_H
#define NATRON_ENGINE_MCP_MCPPYTHONEXEC_H

#include "Global/Macros.h"

#include <QJsonObject>
#include <QString>

NATRON_NAMESPACE_ENTER

/**
 * @brief Executes the built-in exec_python tool: runs Python code on the
 * current thread through Natron's embedded interpreter, protected by the AST
 * safety gate, and returns the JSON-safe result object
 * {status, result, stdout, stderr[, violations]}.
 *
 * Must be called on the Qt main thread (the camera/engine API is not thread
 * safe). The GIL is acquired internally.
 **/
QJsonObject mcpExecPython(const QString& code, bool useGate);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_MCP_MCPPYTHONEXEC_H
