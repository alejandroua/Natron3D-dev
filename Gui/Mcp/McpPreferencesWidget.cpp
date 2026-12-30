/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 * ***** END LICENSE BLOCK ***** */

#include "McpPreferencesWidget.h"

#include <QApplication>
#include <QClipboard>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QHeaderView>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTreeWidget>
#include <QTreeWidgetItem>
#include <QVBoxLayout>

#include "Global/Macros.h"

#include "Engine/AppManager.h"
#include "Engine/Knob.h"
#include "Engine/KnobTypes.h"
#include "Engine/Mcp/McpPreferences.h"
#include "Engine/Settings.h"

#include "McpPreferencesWidget.h"
#include "McpService.h"
#include "McpToolCatalog.h"

NATRON_NAMESPACE_ENTER

namespace {

enum ItemKind {
    eItemKindGroup = 0,
    eItemKindTool = 1
};

const int kColInstrument = 0;
const int kColAccess = 1;
const int kColDescription = 2;

const int kRoleName = Qt::UserRole;
const int kRoleKind = Qt::UserRole + 1;

QString
accessLabel(const McpToolInfo& info)
{
    if (info.group == QLatin1String("python")) {
        return QString::fromUtf8("exec");
    }
    return info.readOnly ? QString::fromUtf8("read") : QString::fromUtf8("write");
}

QString
firstLine(const QString& text)
{
    QString s = text.trimmed();
    const int nl = s.indexOf(QLatin1Char('\n'));
    if (nl >= 0) {
        s.truncate(nl);
    }
    if (s.size() > 140) {
        s = s.left(137) + QString::fromUtf8("...");
    }
    return s;
}

} // anonymous namespace

McpPreferencesWidget::McpPreferencesWidget(QWidget* parent)
    : QWidget(parent)
    , _statusLabel(0)
    , _urlEdit(0)
    , _tokenEdit(0)
    , _tree(0)
    , _enableAllButton(0)
    , _disableAllButton(0)
    , _restoreDefaultsButton(0)
    , _restartButton(0)
    , _copyTokenButton(0)
    , _updating(false)
{
    buildUi();

    SettingsPtr settings = appPTR->getCurrentSettings();
    if (settings) {
        QObject::connect(settings.get(), SIGNAL(settingChanged(KnobI*)), this, SLOT(onSettingChanged(KnobI*)));
    }
    McpService* service = McpService::instance();
    if (service) {
        QObject::connect(service, &McpService::statusChanged, this, &McpPreferencesWidget::refreshStatus);
    }
    syncFromSettings();
    refreshStatus();
}

McpPreferencesWidget::~McpPreferencesWidget()
{
}

void
McpPreferencesWidget::buildUi()
{
    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(0, 8, 0, 0);

    _statusLabel = new QLabel(this);
    QFont statusFont = _statusLabel->font();
    statusFont.setBold(true);
    _statusLabel->setFont(statusFont);
    mainLayout->addWidget(_statusLabel);

    QHBoxLayout* urlRow = new QHBoxLayout();
    urlRow->addWidget(new QLabel(QString::fromUtf8("Endpoint:"), this));
    _urlEdit = new QLineEdit(this);
    _urlEdit->setReadOnly(true);
    _urlEdit->setPlaceholderText(QString::fromUtf8("(server not running)"));
    urlRow->addWidget(_urlEdit, 1);
    _restartButton = new QPushButton(QString::fromUtf8("Restart server"), this);
    urlRow->addWidget(_restartButton);
    mainLayout->addLayout(urlRow);

    QHBoxLayout* tokenRow = new QHBoxLayout();
    tokenRow->addWidget(new QLabel(QString::fromUtf8("Auth token:"), this));
    _tokenEdit = new QLineEdit(this);
    _tokenEdit->setReadOnly(true);
    tokenRow->addWidget(_tokenEdit, 1);
    _copyTokenButton = new QPushButton(QString::fromUtf8("Copy"), this);
    tokenRow->addWidget(_copyTokenButton);
    mainLayout->addLayout(tokenRow);

    QLabel* instrumentsLabel = new QLabel(QString::fromUtf8("Available instruments"), this);
    QFont instrFont = instrumentsLabel->font();
    instrFont.setBold(true);
    instrumentsLabel->setFont(instrFont);
    mainLayout->addWidget(instrumentsLabel);

    _tree = new QTreeWidget(this);
    _tree->setHeaderLabels(QStringList()
                           << QString::fromUtf8("Instrument")
                           << QString::fromUtf8("Access")
                           << QString::fromUtf8("Description"));
    _tree->setRootIsDecorated(true);
    _tree->setAlternatingRowColors(false);
    _tree->setUniformRowHeights(true);
    _tree->setSelectionMode(QAbstractItemView::NoSelection);
    _tree->header()->setSectionResizeMode(kColInstrument, QHeaderView::ResizeToContents);
    _tree->header()->setSectionResizeMode(kColAccess, QHeaderView::ResizeToContents);
    _tree->header()->setSectionResizeMode(kColDescription, QHeaderView::Stretch);
    mainLayout->addWidget(_tree, 1);

    const QStringList groups = mcpInstrumentGroups();
    const QVector<McpToolInfo>& catalog = mcpToolCatalog();
    for (int g = 0; g < groups.size(); ++g) {
        const QString& group = groups[g];
        QTreeWidgetItem* groupItem = new QTreeWidgetItem(_tree);
        groupItem->setText(kColInstrument, mcpInstrumentGroupLabel(group));
        groupItem->setText(kColAccess, QString());
        groupItem->setText(kColDescription, QString());
        groupItem->setFlags(groupItem->flags() | Qt::ItemIsUserCheckable);
        groupItem->setCheckState(kColInstrument, Qt::Checked);
        groupItem->setData(kColInstrument, kRoleName, group);
        groupItem->setData(kColInstrument, kRoleKind, (int)eItemKindGroup);

        for (int i = 0; i < catalog.size(); ++i) {
            if (catalog[i].group != group) {
                continue;
            }
            QTreeWidgetItem* toolItem = new QTreeWidgetItem(groupItem);
            toolItem->setText(kColInstrument, catalog[i].name);
            toolItem->setText(kColAccess, accessLabel(catalog[i]));
            toolItem->setText(kColDescription, firstLine(catalog[i].description));
            toolItem->setToolTip(kColInstrument, catalog[i].description);
            toolItem->setToolTip(kColDescription, catalog[i].description);
            toolItem->setFlags(toolItem->flags() | Qt::ItemIsUserCheckable);
            toolItem->setCheckState(kColInstrument, Qt::Checked);
            toolItem->setData(kColInstrument, kRoleName, catalog[i].name);
            toolItem->setData(kColInstrument, kRoleKind, (int)eItemKindTool);
        }
    }
    _tree->expandAll();

    QHBoxLayout* buttonRow = new QHBoxLayout();
    _enableAllButton = new QPushButton(QString::fromUtf8("Enable all"), this);
    _disableAllButton = new QPushButton(QString::fromUtf8("Disable all"), this);
    _restoreDefaultsButton = new QPushButton(QString::fromUtf8("Restore defaults"), this);
    buttonRow->addWidget(_enableAllButton);
    buttonRow->addWidget(_disableAllButton);
    buttonRow->addWidget(_restoreDefaultsButton);
    buttonRow->addStretch(1);
    mainLayout->addLayout(buttonRow);

    QObject::connect(_tree, &QTreeWidget::itemChanged, this, &McpPreferencesWidget::onItemChanged);
    QObject::connect(_enableAllButton, &QPushButton::clicked, this, &McpPreferencesWidget::onEnableAll);
    QObject::connect(_disableAllButton, &QPushButton::clicked, this, &McpPreferencesWidget::onDisableAll);
    QObject::connect(_restoreDefaultsButton, &QPushButton::clicked, this, &McpPreferencesWidget::onRestoreDefaults);
    QObject::connect(_restartButton, &QPushButton::clicked, this, &McpPreferencesWidget::onRestartServer);
    QObject::connect(_copyTokenButton, &QPushButton::clicked, this, &McpPreferencesWidget::onCopyToken);
}

void
McpPreferencesWidget::syncFromSettings()
{
    if (!_tree) {
        return;
    }
    SettingsPtr settings = appPTR->getCurrentSettings();
    McpInstrumentState state;
    if (settings) {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_INSTRUMENTS) );
        if (knob) {
            state = McpInstrumentState::fromJson( QString::fromStdString( knob->getValue() ) );
        }
    }

    const QSignalBlocker blocker(_tree);
    const QVector<McpToolInfo>& catalog = mcpToolCatalog();
    for (int g = 0; g < _tree->topLevelItemCount(); ++g) {
        QTreeWidgetItem* groupItem = _tree->topLevelItem(g);
        int enabledCount = 0;
        int total = 0;
        for (int c = 0; c < groupItem->childCount(); ++c) {
            QTreeWidgetItem* toolItem = groupItem->child(c);
            const QString name = toolItem->data(kColInstrument, kRoleName).toString();
            const McpToolInfo* info = findMcpTool(name);
            bool on = true;
            if (info) {
                on = state.effectiveEnabled(*info);
            }
            toolItem->setCheckState(kColInstrument, on ? Qt::Checked : Qt::Unchecked);
            ++total;
            if (on) {
                ++enabledCount;
            }
        }
        Qt::CheckState groupState = Qt::Unchecked;
        if (total > 0 && enabledCount == total) {
            groupState = Qt::Checked;
        } else if (enabledCount > 0) {
            groupState = Qt::PartiallyChecked;
        }
        groupItem->setCheckState(kColInstrument, groupState);
    }
    Q_UNUSED(catalog);
}

QString
McpPreferencesWidget::currentStateJson() const
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    if (!settings) {
        return QString::fromUtf8("{}");
    }
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_INSTRUMENTS) );
    if (!knob) {
        return QString::fromUtf8("{}");
    }
    return QString::fromStdString( knob->getValue() );
}

void
McpPreferencesWidget::applyState(const QString& json)
{
    SettingsPtr settings = appPTR->getCurrentSettings();
    if (!settings) {
        return;
    }
    KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_INSTRUMENTS) );
    if (!knob) {
        return;
    }
    knob->setValue( json.toStdString() );
    syncFromSettings();
}

void
McpPreferencesWidget::onItemChanged(QTreeWidgetItem* item, int column)
{
    if (_updating || !item || column != kColInstrument) {
        return;
    }
    const QString name = item->data(kColInstrument, kRoleName).toString();
    const int kind = item->data(kColInstrument, kRoleKind).toInt();
    if (name.isEmpty()) {
        return;
    }
    McpInstrumentState state = McpInstrumentState::fromJson( currentStateJson() );
    const Qt::CheckState cs = item->checkState(kColInstrument);
    const bool on = (cs == Qt::Checked);
    if (kind == (int)eItemKindGroup) {
        state.setGroup(name, on);
    } else {
        state.setTool(name, on);
    }
    applyState( state.toJson() );
}

void
McpPreferencesWidget::onEnableAll()
{
    McpInstrumentState state;
    applyState( state.toJson() );
}

void
McpPreferencesWidget::onDisableAll()
{
    McpInstrumentState state;
    const QStringList groups = mcpInstrumentGroups();
    for (int i = 0; i < groups.size(); ++i) {
        state.setGroup(groups[i], false);
    }
    applyState( state.toJson() );
}

void
McpPreferencesWidget::onRestoreDefaults()
{
    onEnableAll();
}

void
McpPreferencesWidget::onRestartServer()
{
    McpService* service = McpService::instance();
    if (service) {
        service->restart();
    }
    refreshStatus();
}

void
McpPreferencesWidget::onCopyToken()
{
    if ( QApplication::clipboard() ) {
        QApplication::clipboard()->setText( _tokenEdit->text() );
    }
}

void
McpPreferencesWidget::onSettingChanged(KnobI* knob)
{
    if (!knob) {
        return;
    }
    const QString name = QString::fromStdString( knob->getName() );
    if (name == QLatin1String(MCP_PREF_KNOB_INSTRUMENTS)) {
        syncFromSettings();
    } else if ( name == QLatin1String(MCP_PREF_KNOB_ENABLED)
                || name == QLatin1String(MCP_PREF_KNOB_PORT)
                || name == QLatin1String(MCP_PREF_KNOB_READONLY)
                || name == QLatin1String(MCP_PREF_KNOB_TOKEN) ) {
        refreshStatus();
    }
}

void
McpPreferencesWidget::refreshStatus()
{
    McpService* service = McpService::instance();
    if (service) {
        const QString status = service->statusText();
        _statusLabel->setText(QString::fromUtf8("Status: %1").arg(status));
        const QString url = service->url();
        _urlEdit->setText(url);
        _restartButton->setEnabled(true);
    }
    QString token;
    SettingsPtr settings = appPTR->getCurrentSettings();
    if (settings) {
        KnobStringPtr knob = std::dynamic_pointer_cast<KnobString>( settings->getKnobByName(MCP_PREF_KNOB_TOKEN) );
        if (knob) {
            token = QString::fromStdString( knob->getValue() );
        }
    }
    if ( token.isEmpty() && service ) {
        token = service->authToken();
    }
    _tokenEdit->setText(token);
}

NATRON_NAMESPACE_EXIT
