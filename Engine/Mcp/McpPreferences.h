/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_ENGINE_MCP_MCPPREFERENCES_H
#define NATRON_ENGINE_MCP_MCPPREFERENCES_H

#include "Global/Macros.h"

#include <QString>

#include "Engine/EngineFwd.h"

NATRON_NAMESPACE_ENTER

/// Names of the preference knobs registered on Settings.
#define MCP_PREF_KNOB_ENABLED "mcpEnabled"
#define MCP_PREF_KNOB_PORT "mcpPort"
#define MCP_PREF_KNOB_READONLY "mcpReadOnly"
#define MCP_PREF_KNOB_INSTRUMENTS "mcpInstrumentState"
#define MCP_PREF_KNOB_TOKEN "mcpAuthToken"
#define MCP_PREF_PAGE_NAME "mcpServerPage"

/// Default preferred port for the built-in MCP HTTP endpoint.
#define MCP_PREF_DEFAULT_PORT 8765

struct McpPrefs
{
    bool enabled;
    int port;
    bool readOnly;
    QString instrumentState;
    QString authToken;

    McpPrefs()
        : enabled(true)
        , port(MCP_PREF_DEFAULT_PORT)
        , readOnly(false)
    {
    }
};

/// Registers the "MCP Server" preferences page and its knobs on Settings.
/// Called from Settings::initializeKnobs().
void installMcpPreferenceKnobs(KnobHolder* holder);

/// Reads the current MCP preference values from Settings.
McpPrefs readMcpPrefs(const SettingsPtr& settings);

/// Returns the persisted per-user auth token, generating and saving one on
/// first use. Never returns an empty string.
QString ensureMcpAuthToken(const SettingsPtr& settings);

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_MCP_MCPPREFERENCES_H
