/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "McpToolCatalog.h"

#include <QJsonDocument>
#include <QJsonValue>

NATRON_NAMESPACE_ENTER

namespace {

struct RawTool
{
    const char* name;
    const char* group;
    bool readOnly;
    bool defaultEnabled;
    const char* description;
    const char* schemaJson;
};

const RawTool kRawTools[] = {
#include "McpToolCatalogData.inc"
};

QVector<McpToolInfo> buildCatalog()
{
    QVector<McpToolInfo> out;
    const int n = (int)( sizeof(kRawTools) / sizeof(kRawTools[0]) );
    out.reserve(n);
    for (int i = 0; i < n; ++i) {
        const RawTool& r = kRawTools[i];
        McpToolInfo t;
        t.name = QString::fromUtf8(r.name);
        t.group = QString::fromUtf8(r.group);
        t.readOnly = r.readOnly;
        t.defaultEnabled = r.defaultEnabled;
        t.description = QString::fromUtf8(r.description);
        QJsonDocument doc = QJsonDocument::fromJson(QByteArray(r.schemaJson));
        if (doc.isObject()) {
            t.inputSchema = doc.object();
        } else {
            t.inputSchema = QJsonObject();
        }
        out.push_back(t);
    }
    return out;
}

} // anonymous namespace

const QVector<McpToolInfo>&
mcpToolCatalog()
{
    static const QVector<McpToolInfo> catalog = buildCatalog();
    return catalog;
}

QStringList
mcpInstrumentGroups()
{
    return QStringList()
        << QString::fromUtf8("session")
        << QString::fromUtf8("project")
        << QString::fromUtf8("graph")
        << QString::fromUtf8("params")
        << QString::fromUtf8("plugins")
        << QString::fromUtf8("python")
        << QString::fromUtf8("render");
}

QString
mcpInstrumentGroupLabel(const QString& group)
{
    if (group == QLatin1String("session")) {
        return QString::fromUtf8("Session & Modals");
    } else if (group == QLatin1String("project")) {
        return QString::fromUtf8("Project");
    } else if (group == QLatin1String("graph")) {
        return QString::fromUtf8("Node Graph");
    } else if (group == QLatin1String("params")) {
        return QString::fromUtf8("Parameters");
    } else if (group == QLatin1String("plugins")) {
        return QString::fromUtf8("Plugins & Layers");
    } else if (group == QLatin1String("python")) {
        return QString::fromUtf8("Python");
    } else if (group == QLatin1String("render")) {
        return QString::fromUtf8("Render & Tasks");
    }
    return group;
}

const McpToolInfo*
findMcpTool(const QString& name)
{
    const QVector<McpToolInfo>& catalog = mcpToolCatalog();
    for (int i = 0; i < catalog.size(); ++i) {
        if (catalog[i].name == name) {
            return &catalog[i];
        }
    }
    return 0;
}

bool
McpInstrumentState::groupEnabled(const QString& group) const
{
    QMap<QString, bool>::const_iterator it = groups.find(group);
    if ( it == groups.end() ) {
        return true;
    }
    return it.value();
}

bool
McpInstrumentState::toolEnabled(const QString& name) const
{
    QMap<QString, bool>::const_iterator it = tools.find(name);
    if ( it == tools.end() ) {
        // A tool with defaultEnabled == false is only enabled when explicitly set
        const McpToolInfo* info = findMcpTool(name);
        if (info && !info->defaultEnabled) {
            return false;
        }
        return true;
    }
    return it.value();
}

bool
McpInstrumentState::effectiveEnabled(const McpToolInfo& info) const
{
    return groupEnabled(info.group) && toolEnabled(info.name);
}

void
McpInstrumentState::setGroup(const QString& group, bool on)
{
    const QVector<McpToolInfo>& catalog = mcpToolCatalog();
    for (int i = 0; i < catalog.size(); ++i) {
        if (catalog[i].group == group) {
            tools.remove(catalog[i].name);
        }
    }
    if (on) {
        groups.remove(group);
    } else {
        groups.insert(group, false);
    }
}

void
McpInstrumentState::setTool(const QString& name, bool on)
{
    const McpToolInfo* info = findMcpTool(name);
    if (!info) {
        return;
    }
    const QString& group = info->group;
    const bool groupOn = groupEnabled(group);

    if (on) {
        if (!groupOn) {
            // The group was disabled: enable only this tool, keep siblings off.
            const QVector<McpToolInfo>& catalog = mcpToolCatalog();
            groups.remove(group);
            for (int i = 0; i < catalog.size(); ++i) {
                if (catalog[i].group == group && catalog[i].name != name) {
                    tools.insert(catalog[i].name, false);
                }
            }
        }
        tools.remove(name);
        if (!info->defaultEnabled) {
            tools.insert(name, true);
        }
    } else {
        if (info->defaultEnabled) {
            tools.insert(name, false);
        } else {
            tools.remove(name);
        }
        // Canonicalize: if every tool of the group is now off, turn the group off.
        const QVector<McpToolInfo>& catalog = mcpToolCatalog();
        bool anyOn = false;
        for (int i = 0; i < catalog.size(); ++i) {
            if (catalog[i].group == group && toolEnabled(catalog[i].name)) {
                anyOn = true;
                break;
            }
        }
        if (!anyOn) {
            setGroup(group, false);
        }
    }
}

void
McpInstrumentState::reset()
{
    groups.clear();
    tools.clear();
}

QString
McpInstrumentState::toJson() const
{
    QJsonObject root;
    if (!groups.isEmpty()) {
        QJsonObject g;
        for (QMap<QString, bool>::const_iterator it = groups.begin(); it != groups.end(); ++it) {
            g.insert(it.key(), it.value());
        }
        root.insert(QString::fromUtf8("groups"), g);
    }
    if (!tools.isEmpty()) {
        QJsonObject t;
        for (QMap<QString, bool>::const_iterator it = tools.begin(); it != tools.end(); ++it) {
            t.insert(it.key(), it.value());
        }
        root.insert(QString::fromUtf8("tools"), t);
    }
    if ( root.isEmpty() ) {
        return QString::fromUtf8("{}");
    }
    return QString::fromUtf8( QJsonDocument(root).toJson(QJsonDocument::Compact) );
}

McpInstrumentState
McpInstrumentState::fromJson(const QString& json)
{
    McpInstrumentState s;
    const QString trimmed = json.trimmed();
    if ( trimmed.isEmpty() ) {
        return s;
    }
    QJsonParseError err;
    QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject()) {
        return s;
    }
    const QJsonObject root = doc.object();
    const QJsonObject g = root.value(QString::fromUtf8("groups")).toObject();
    for (QJsonObject::const_iterator it = g.begin(); it != g.end(); ++it) {
        if ( it.value().isBool() ) {
            if ( !it.value().toBool() ) {
                s.groups.insert(it.key(), false);
            }
        }
    }
    const QJsonObject t = root.value(QString::fromUtf8("tools")).toObject();
    for (QJsonObject::const_iterator it = t.begin(); it != t.end(); ++it) {
        if ( it.value().isBool() ) {
            const McpToolInfo* info = findMcpTool(it.key());
            const bool v = it.value().toBool();
            if (info && v == info->defaultEnabled) {
                continue;
            }
            s.tools.insert(it.key(), v);
        }
    }
    return s;
}

NATRON_NAMESPACE_EXIT
