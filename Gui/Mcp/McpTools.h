/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_MCP_MCPTOOLS_H
#define NATRON_GUI_MCP_MCPTOOLS_H

#include <QJsonObject>
#include <QJsonValue>
#include <QString>

#include <stdexcept>

#include "Global/Macros.h"

NATRON_NAMESPACE_ENTER

/// Thrown by native tool handlers; converted to an MCP tool error by the service.
class McpToolError
    : public std::runtime_error
{
public:

    explicit McpToolError(const QString& message)
        : std::runtime_error( message.toStdString() )
        , _message(message)
    {}

    const QString& message() const { return _message; }

private:

    QString _message;
};

namespace McpTools {

/// Native implementation of the project / graph / parameter / plugin / python /
/// render / modal tools. Session-lifecycle tools (sessions_*, events_poll) are
/// implemented by McpService itself.
QJsonValue call(const QString& tool,
                const QJsonObject& args,
                const QString& sessionId);

/// meta.instance_info
QJsonObject instanceInfo(const QString& sessionId);

/// session.modal_status / session.modal_dismiss. Must run on the main thread.
QJsonObject modalStatus();
QJsonObject modalDismiss(const QString& action);

/// Forgets queued render task records (called when the server stops).
void clearTasks();

} // namespace McpTools

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MCP_MCPTOOLS_H
