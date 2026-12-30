/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_MCP_MCPTOOLCATALOG_H
#define NATRON_GUI_MCP_MCPTOOLCATALOG_H

#include "Global/Macros.h"

#include <QJsonObject>
#include <QMap>
#include <QString>
#include <QStringList>
#include <QVector>

NATRON_NAMESPACE_ENTER

/// One MCP tool ("instrument") exposed by Natron's built-in MCP server.
struct McpToolInfo
{
    QString name;          //< MCP tool name, e.g. "node_create"
    QString group;         //< instrument group id, e.g. "graph"
    bool readOnly;         //< allowed when the server runs in read-only mode
    bool defaultEnabled;   //< default state for the instrument toggle
    QString description;   //< MCP tool description (nullable in the protocol)
    QJsonObject inputSchema; //< JSON schema for the tools/call arguments
};

/// The full built-in tool catalog (static, survives without any host running).
const QVector<McpToolInfo>& mcpToolCatalog();

/// Tool groups in display order.
QStringList mcpInstrumentGroups();

/// Human readable label of a group id.
QString mcpInstrumentGroupLabel(const QString& group);

/// Lookup a tool by MCP name; returns null when unknown.
const McpToolInfo* findMcpTool(const QString& name);

/**
 * @brief Persistent enable/disable state of instrument groups and tools.
 *
 * Only explicit overrides are stored, so new tools added in a later version
 * default to enabled and unknown/stale entries are ignored. The canonical
 * form removes redundant entries (a disabled group drops its tool overrides,
 * a re-enabled group restores its tools to their defaults).
 **/
struct McpInstrumentState
{
    QMap<QString, bool> groups;
    QMap<QString, bool> tools;

    bool groupEnabled(const QString& group) const;
    bool toolEnabled(const QString& name) const;
    bool effectiveEnabled(const McpToolInfo& info) const;

    /// Set a whole group (enabling resets its tools to default).
    void setGroup(const QString& group, bool on);
    /// Set a single tool; turning one tool on in a disabled group enables the
    /// group and turns the group's other tools off.
    void setTool(const QString& name, bool on);

    void reset();

    QString toJson() const;
    static McpInstrumentState fromJson(const QString& json);
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MCP_MCPTOOLCATALOG_H
