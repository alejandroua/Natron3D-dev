/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_MCP_MCPPREFERENCESWIDGET_H
#define NATRON_GUI_MCP_MCPPREFERENCESWIDGET_H

#include <QWidget>

#include "Global/Macros.h"

class QLabel;
class QLineEdit;
class QPushButton;
class QTreeWidget;
class QTreeWidgetItem;

NATRON_NAMESPACE_ENTER

class KnobI;

/**
 * @brief Custom part of the Preferences > MCP Server page: live server
 * status, endpoint / token display, and the instruments tree (groups and
 * per-tool enable checkboxes), persisted through the mcpInstrumentState knob.
 **/
class McpPreferencesWidget
    : public QWidget
{
    Q_OBJECT

public:

    explicit McpPreferencesWidget(QWidget* parent = 0);
    virtual ~McpPreferencesWidget();

public Q_SLOTS:

    void onSettingChanged(KnobI* knob);
    void refreshStatus();

private Q_SLOTS:

    void onItemChanged(QTreeWidgetItem* item, int column);
    void onEnableAll();
    void onDisableAll();
    void onRestoreDefaults();
    void onRestartServer();
    void onCopyToken();

private:

    void buildUi();
    void syncFromSettings();
    void applyState(const QString& json);
    QString currentStateJson() const;

    QLabel* _statusLabel;
    QLineEdit* _urlEdit;
    QLineEdit* _tokenEdit;
    QTreeWidget* _tree;
    QPushButton* _enableAllButton;
    QPushButton* _disableAllButton;
    QPushButton* _restoreDefaultsButton;
    QPushButton* _restartButton;
    QPushButton* _copyTokenButton;
    bool _updating;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_MCP_MCPPREFERENCESWIDGET_H
