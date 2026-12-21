/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
 * (C) 2013-2018 INRIA and Alexandre Gauthier-Foichat
 *
 * Natron is free software: you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * Natron is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with Natron.  If not, see <http://www.gnu.org/licenses/gpl-2.0.html>
 * ***** END LICENSE BLOCK ***** */

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "GeometrySheetPane.h"

#include <vector>

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QComboBox>
#include <QHBoxLayout>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QTimer>
#include <QVBoxLayout>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Engine/EffectInstance.h"
#include "Engine/KnobTypes.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/Dev/Scene3D/ArchiveProvider.h"

#include "Gui/ArchiveTreeWidget.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiDefines.h"

NATRON_NAMESPACE_ENTER

namespace {

struct ArchiveEntry
{
    QString fullName;
    QString displayName;
    EffectInstancePtr effect;
};

std::vector<ArchiveEntry>
collectArchiveEntries(Gui* gui)
{
    std::vector<ArchiveEntry> entries;
    if (!gui || !gui->getApp()) {
        return entries;
    }
    ProjectPtr project = gui->getApp()->getProject();
    if (!project) {
        return entries;
    }

    NodesList nodes;
    project->getActiveNodesExpandGroups(&nodes);
    for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
        const NodePtr& node = *it;
        if (!node) {
            continue;
        }
        EffectInstancePtr effect = node->getEffectInstance();
        if (!effect || !dynamic_cast<ArchiveProvider*>(effect.get())) {
            continue;
        }
        ArchiveEntry e;
        e.fullName = QString::fromStdString(node->getFullyQualifiedName());
        QString label = QString::fromStdString(node->getLabel());
        QString script = QString::fromStdString(node->getScriptName());
        if (label.isEmpty()) {
            label = script;
        }
        e.displayName = label == script ? label : (label + QString::fromUtf8("  (") + script + QString::fromUtf8(")"));
        e.effect = effect;
        entries.push_back(e);
    }
    return entries;
}

std::string
archiveInfoString(const EffectInstancePtr& effect)
{
    if (!effect) return std::string();
    KnobIPtr k = effect->getKnobByName("info");
    if (KnobString* s = dynamic_cast<KnobString*>(k.get())) {
        return s->getValue();
    }
    return std::string();
}

} // namespace

struct GeometrySheetPane::GeometrySheetPanePrivate
{
    QComboBox* nodeSelector;
    QPushButton* refreshButton;
    QWidget* treeContainer;
    QVBoxLayout* treeLayout;
    QLabel* placeholder;
    QTimer* syncTimer;
    ArchiveTreeWidget* tree;
    QStringList lastKeys;
    std::weak_ptr<EffectInstance> boundArchive;
    std::string lastArchiveInfo;
    bool updatingSelector;

    GeometrySheetPanePrivate()
        : nodeSelector(nullptr)
        , refreshButton(nullptr)
        , treeContainer(nullptr)
        , treeLayout(nullptr)
        , placeholder(nullptr)
        , syncTimer(nullptr)
        , tree(nullptr)
        , lastKeys()
        , boundArchive()
        , lastArchiveInfo()
        , updatingSelector(false)
    {
    }
};

GeometrySheetPane::GeometrySheetPane(Gui* gui)
    : QWidget(gui)
    , PanelWidget(this, gui)
    , _imp(new GeometrySheetPanePrivate())
{
    QVBoxLayout* mainLayout = new QVBoxLayout(this);
    mainLayout->setContentsMargins(4, 4, 4, 4);
    mainLayout->setSpacing(4);

    QHBoxLayout* topLayout = new QHBoxLayout();
    topLayout->setContentsMargins(0, 0, 0, 0);
    topLayout->setSpacing(4);

    QLabel* selectorLabel = new QLabel(tr("Archive node:"), this);
    _imp->nodeSelector = new QComboBox(this);
    _imp->nodeSelector->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    _imp->nodeSelector->setMinimumContentsLength(12);
    _imp->nodeSelector->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    _imp->nodeSelector->setToolTip(tr("Select an archive-capable node in this project."));
    selectorLabel->setBuddy(_imp->nodeSelector);

    _imp->refreshButton = new QPushButton(tr("Refresh"), this);
    _imp->refreshButton->setToolTip(tr("Rescan the project for archive nodes and rebuild the list."));

    topLayout->addWidget(selectorLabel);
    topLayout->addWidget(_imp->nodeSelector, 1);
    topLayout->addWidget(_imp->refreshButton);
    mainLayout->addLayout(topLayout);

    _imp->treeContainer = new QWidget(this);
    _imp->treeLayout = new QVBoxLayout(_imp->treeContainer);
    _imp->treeLayout->setContentsMargins(0, 0, 0, 0);
    _imp->treeLayout->setSpacing(0);
    mainLayout->addWidget(_imp->treeContainer, 1);

    _imp->placeholder = new QLabel(tr("No archive-capable nodes in this project."), _imp->treeContainer);
    _imp->placeholder->setAlignment(Qt::AlignCenter);
    _imp->placeholder->setWordWrap(true);
    _imp->placeholder->setEnabled(false);
    _imp->treeLayout->addWidget(_imp->placeholder, 1);
    _imp->placeholder->show();

    QObject::connect(_imp->nodeSelector,
                     QOverload<int>::of(&QComboBox::currentIndexChanged),
                     this, &GeometrySheetPane::onSelectionChanged);
    QObject::connect(_imp->refreshButton, &QPushButton::clicked,
                     this, &GeometrySheetPane::onRefreshClicked);

    _imp->syncTimer = new QTimer(this);
    _imp->syncTimer->setInterval(1500);
    QObject::connect(_imp->syncTimer, &QTimer::timeout,
                     this, &GeometrySheetPane::onSyncTimeout);
    _imp->syncTimer->start();

    refreshNodeList(true);
}

GeometrySheetPane::~GeometrySheetPane()
{
    delete _imp;
    _imp = nullptr;
}

void
GeometrySheetPane::onPanelMadeCurrent()
{
    refreshNodeList(false);
    syncBoundTree();
}

void
GeometrySheetPane::onSyncTimeout()
{
    if (!isVisible()) {
        return;
    }
    refreshNodeList(false);
    syncBoundTree();
}

void
GeometrySheetPane::syncBoundTree()
{
    if (!_imp->tree) return;
    EffectInstancePtr effect = _imp->boundArchive.lock();
    if (!effect) return;

    const std::string info = archiveInfoString(effect);
    if (info != _imp->lastArchiveInfo) {
        _imp->lastArchiveInfo = info;
        _imp->tree->refresh();
        return;
    }
    if (_imp->tree->isEmpty()) {
        if (ArchiveProvider* provider = dynamic_cast<ArchiveProvider*>(effect.get())) {
            if (!provider->getEntryTree().empty()) {
                _imp->tree->refresh();
            }
        }
    }
}

void
GeometrySheetPane::onSelectionChanged(int /*index*/)
{
    if (_imp->updatingSelector) {
        return;
    }
    rebuildTreeForCurrent();
}

void
GeometrySheetPane::onRefreshClicked()
{
    refreshNodeList(true);
}

void
GeometrySheetPane::clearTree()
{
    if (_imp->tree) {
        _imp->tree->hide();
        _imp->treeLayout->removeWidget(_imp->tree);
        _imp->tree->deleteLater();
        _imp->tree = nullptr;
    }
    _imp->boundArchive.reset();
    _imp->lastArchiveInfo.clear();
}

void
GeometrySheetPane::rebuildTreeForCurrent()
{
    clearTree();

    const std::vector<ArchiveEntry> entries = collectArchiveEntries(getGui());
    const QString selected = _imp->nodeSelector->currentData().toString();
    const ArchiveEntry* chosen = nullptr;
    for (size_t i = 0; i < entries.size(); ++i) {
        if (entries[i].fullName == selected) {
            chosen = &entries[i];
            break;
        }
    }

    if (!chosen || !chosen->effect ||
        !dynamic_cast<ArchiveProvider*>(chosen->effect.get())) {
        _imp->placeholder->show();
        return;
    }

    ArchiveTreeWidget* tree = new ArchiveTreeWidget(chosen->effect.get(), _imp->treeContainer, false);
    tree->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
    _imp->treeLayout->addWidget(tree);
    _imp->tree = tree;
    _imp->boundArchive = chosen->effect;
    _imp->lastArchiveInfo = archiveInfoString(chosen->effect);
    _imp->placeholder->hide();
    tree->show();
}

void
GeometrySheetPane::refreshNodeList(bool force)
{
    if (!_imp) {
        return;
    }
    const std::vector<ArchiveEntry> entries = collectArchiveEntries(getGui());
    QStringList keys;
    QStringList names;
    for (size_t i = 0; i < entries.size(); ++i) {
        keys << entries[i].fullName + QChar(0x1f) + entries[i].displayName;
        names << entries[i].displayName;
    }

    bool changed = keys != _imp->lastKeys;
    if (!changed) {
        const QString current = _imp->nodeSelector ? _imp->nodeSelector->currentData().toString() : QString();
        const ArchiveEntry* chosen = nullptr;
        for (size_t i = 0; i < entries.size(); ++i) {
            if (entries[i].fullName == current) {
                chosen = &entries[i];
                break;
            }
        }
        if ((chosen && _imp->boundArchive.lock() != chosen->effect) ||
            (!chosen && !_imp->boundArchive.expired())) {
            changed = true;
        }
    }

    if (!force && !changed) {
        return;
    }

    const QString previous = _imp->nodeSelector->currentData().toString();
    _imp->updatingSelector = true;
    {
        const QSignalBlocker blocker(_imp->nodeSelector);
        _imp->nodeSelector->clear();
        for (size_t i = 0; i < entries.size(); ++i) {
            _imp->nodeSelector->addItem(names.at((int)i), entries[i].fullName);
        }
        int index = _imp->nodeSelector->findData(previous);
        if (index < 0 && _imp->nodeSelector->count() > 0) {
            index = 0;
        }
        _imp->nodeSelector->setCurrentIndex(index);
    }
    _imp->updatingSelector = false;
    _imp->lastKeys = keys;

    rebuildTreeForCurrent();
}

NATRON_NAMESPACE_EXIT
