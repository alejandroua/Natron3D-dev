/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "Engine/Mcp/McpPreferences.h"

#include <QCoreApplication>
#include <QUuid>

#include "Engine/AppManager.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Settings.h"

NATRON_NAMESPACE_ENTER

void
installMcpPreferenceKnobs(KnobHolder* holder)
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>( holder, QCoreApplication::translate("Settings", "MCP Server") );
    page->setName(MCP_PREF_PAGE_NAME);
    page->setHintToolTip( QCoreApplication::translate("Settings", "Built-in Model Context Protocol (MCP) server for AI agent automation. "
                                                              "The server listens on 127.0.0.1 only; changes apply when preferences are saved.").toStdString() );

    KnobBoolPtr enabled = AppManager::createKnob<KnobBool>( holder, QCoreApplication::translate("Settings", "Enable MCP server") );
    enabled->setName(MCP_PREF_KNOB_ENABLED);
    enabled->setDefaultValue(true);
    enabled->setHintToolTip( QCoreApplication::translate("Settings", "Start the built-in MCP server with Natron. "
                                                                   "Tools are only reachable from this machine (loopback interface).").toStdString() );
    page->addKnob(enabled);

    KnobIntPtr port = AppManager::createKnob<KnobInt>( holder, QCoreApplication::translate("Settings", "Default port") );
    port->setName(MCP_PREF_KNOB_PORT);
    port->disableSlider();
    port->setMinimum(1024);
    port->setMaximum(65535);
    port->setDisplayMinimum(1024);
    port->setDisplayMaximum(65535);
    port->setDefaultValue(MCP_PREF_DEFAULT_PORT);
    port->setHintToolTip( QCoreApplication::translate("Settings", "Preferred TCP port on 127.0.0.1. If the port is already in use, "
                                                                 "the next free port is selected automatically; the active port is "
                                                                 "shown below the preferences.").toStdString() );
    page->addKnob(port);

    KnobBoolPtr readOnly = AppManager::createKnob<KnobBool>( holder, QCoreApplication::translate("Settings", "Read-only mode") );
    readOnly->setName(MCP_PREF_KNOB_READONLY);
    readOnly->setDefaultValue(false);
    readOnly->setHintToolTip( QCoreApplication::translate("Settings", "Reject every MCP tool call that would modify the project or UI. "
                                                                     "Read-only instruments stay available.").toStdString() );
    page->addKnob(readOnly);

    // Hidden persistent state: serialized instrument toggles (edited by the
    // custom instruments tree in the Preferences panel).
    KnobStringPtr instruments = AppManager::createKnob<KnobString>( holder, QCoreApplication::translate("Settings", "MCP instrument state") );
    instruments->setName(MCP_PREF_KNOB_INSTRUMENTS);
    instruments->setDefaultValue(std::string("{}"));
    instruments->setSecretByDefault(true);
    page->addKnob(instruments);

    // Hidden persistent per-user auth token (generated on first server start).
    KnobStringPtr token = AppManager::createKnob<KnobString>( holder, QCoreApplication::translate("Settings", "MCP auth token") );
    token->setName(MCP_PREF_KNOB_TOKEN);
    token->setDefaultValue(std::string(""));
    token->setSecretByDefault(true);
    page->addKnob(token);
}

McpPrefs
readMcpPrefs(const SettingsPtr& settings)
{
    McpPrefs p;
    if (!settings) {
        return p;
    }

    KnobBoolPtr enabled = std::dynamic_pointer_cast<KnobBool>( settings->getKnobByName(MCP_PREF_KNOB_ENABLED) );
    if (enabled) {
        p.enabled = enabled->getValue();
    }
    KnobIntPtr port = std::dynamic_pointer_cast<KnobInt>( settings->getKnobByName(MCP_PREF_KNOB_PORT) );
    if (port) {
        p.port = port->getValue();
    }
    KnobBoolPtr readOnly = std::dynamic_pointer_cast<KnobBool>( settings->getKnobByName(MCP_PREF_KNOB_READONLY) );
    if (readOnly) {
        p.readOnly = readOnly->getValue();
    }
    KnobStringPtr state = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_INSTRUMENTS) );
    if (state) {
        p.instrumentState = QString::fromStdString( state->getValue() );
    }
    KnobStringPtr token = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_TOKEN) );
    if (token) {
        p.authToken = QString::fromStdString( token->getValue() );
    }
    return p;
}

QString
ensureMcpAuthToken(const SettingsPtr& settings)
{
    if (!settings) {
        return QString();
    }
    KnobStringPtr token = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_TOKEN) );
    if (!token) {
        return QString();
    }
    QString value = QString::fromStdString( token->getValue() );
    if ( value.isEmpty() ) {
        value = QString::fromLatin1( QUuid::createUuid().toRfc4122().toHex() );
        token->setValue(value.toStdString());
        settings->saveSetting(token.get());
    }
    return value;
}

NATRON_NAMESPACE_EXIT
