/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>,
 * (C) 2018-2023 The Natron developers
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

#include "ViewerPlusTab.h"
#include "ViewerTabPrivate.h"
#include "ViewerPlusGL.h"

#include <cstdlib>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QWidget>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Utils.h" // convertFromPlainText

#include "Gui/Button.h"
#include "Gui/ComboBox.h"
#include "Gui/SpinBox.h"

NATRON_NAMESPACE_ENTER

ViewerPlusTab::ViewerPlusTab(const std::list<NodeGuiPtr> & existingNodesContext,
                             const std::list<NodeGuiPtr>& activePluginsContext,
                             Gui* gui,
                             ViewerInstance* node,
                             QWidget* parent)
    : ViewerTab(existingNodesContext, activePluginsContext, gui, node, parent)
    , _plusViewer(nullptr)
    , _plusRow(nullptr)
    , _vrControls(nullptr)
    , _vrModeCombo(nullptr)
    , _vrLayoutCombo(nullptr)
    , _vrEyeCombo(nullptr)
    , _vrFovBox(nullptr)
    , _vrResetButton(nullptr)
    , _syncingFov(false)
{
    _plusViewer = dynamic_cast<ViewerPlusGL*>( getViewer() );
    if (!_plusViewer) {
        return;
    }

    // Dedicated ViewerPlus row (mode selector + VR controls). A separate row
    // keeps the 2D toolbar untouched and guarantees the mode switch stays
    // visible even in a narrow pane.
    _plusRow = new QWidget(this);
    QHBoxLayout* plusRowLayout = new QHBoxLayout(_plusRow);
    plusRowLayout->setContentsMargins(0, 0, 0, 0);
    plusRowLayout->setSpacing(4);

    // Mode selector: always visible.
    _vrModeCombo = new ComboBox(_plusRow);
    _vrModeCombo->addItem( QString::fromUtf8("2D") );
    _vrModeCombo->addItem( QString::fromUtf8("VR") );
    _vrModeCombo->setCurrentIndex_no_emit(0);
    _vrModeCombo->setFocusPolicy(Qt::NoFocus);
    _vrModeCombo->setFixedWidth(52);
    _vrModeCombo->setToolTip( QString::fromUtf8("<p><b>") + tr("ViewerPlus mode:") + QString::fromUtf8("</b></p><p>")
                             + tr("2D is the standard viewer; VR is the equirectangular / 360 viewer. "
                                  "Press Tab in the viewer to toggle.") + QString::fromUtf8("</p>") );
    plusRowLayout->addWidget(_vrModeCombo);

    // VR-only controls.
    _vrControls = new QWidget(_plusRow);
    QHBoxLayout* vrLayout = new QHBoxLayout(_vrControls);
    vrLayout->setContentsMargins(0, 0, 0, 0);
    vrLayout->setSpacing(2);

    _vrLayoutCombo = new ComboBox(_vrControls);
    _vrLayoutCombo->addItem( QString::fromUtf8("Mono") );
    _vrLayoutCombo->addItem( QString::fromUtf8("Over-Under") );
    _vrLayoutCombo->addItem( QString::fromUtf8("Side-By-Side") );
    _vrLayoutCombo->setCurrentIndex_no_emit(0);
    _vrLayoutCombo->setFocusPolicy(Qt::NoFocus);
    _vrLayoutCombo->setFixedWidth(98);
    _vrLayoutCombo->setToolTip( tr("VR stereo packing layout: Mono, Over-Under or Side-By-Side.") );
    vrLayout->addWidget(_vrLayoutCombo);

    _vrEyeCombo = new ComboBox(_vrControls);
    _vrEyeCombo->addItem( QString::fromUtf8("Left") );
    _vrEyeCombo->addItem( QString::fromUtf8("Right") );
    _vrEyeCombo->setCurrentIndex_no_emit(0);
    _vrEyeCombo->setFocusPolicy(Qt::NoFocus);
    _vrEyeCombo->setFixedWidth(58);
    _vrEyeCombo->setToolTip( tr("VR eye to display in a stereo packing layout.") );
    vrLayout->addWidget(_vrEyeCombo);

    _vrFovBox = new SpinBox(_vrControls, SpinBox::eSpinBoxTypeDouble);
    _vrFovBox->setMinimum(10.);
    _vrFovBox->setMaximum(130.);
    _vrFovBox->decimals(1);
    _vrFovBox->setIncrement(1.);
    _vrFovBox->setValue(70.);
    _vrFovBox->setFixedWidth(64);
    _vrFovBox->setToolTip( tr("VR vertical field of view in degrees (10 - 130).") );
    vrLayout->addWidget(_vrFovBox);

    _vrResetButton = new Button( QString::fromUtf8("Reset"), _vrControls );
    _vrResetButton->setFocusPolicy(Qt::NoFocus);
    _vrResetButton->setFixedWidth(54);
    _vrResetButton->setToolTip( tr("Reset the VR look direction (yaw/pitch) and FOV.") );
    vrLayout->addWidget(_vrResetButton);

    _vrControls->setVisible(false);
    plusRowLayout->addWidget(_vrControls);
    plusRowLayout->addStretch();

    _imp->mainLayout->insertWidget(0, _plusRow);

    QObject::connect( _vrModeCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onVrModeSelected(int)) );
    QObject::connect( _vrLayoutCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onVrLayoutSelected(int)) );
    QObject::connect( _vrEyeCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onVrEyeSelected(int)) );
    QObject::connect( _vrFovBox, SIGNAL(valueChanged(double)), this, SLOT(onVrFovSpin(double)) );
    QObject::connect( _vrResetButton, SIGNAL(clicked()), this, SLOT(onVrResetView()) );
    QObject::connect( _plusViewer, SIGNAL(modeChanged(int)), this, SLOT(onVrModeChanged(int)) );
    QObject::connect( _plusViewer, SIGNAL(fovChanged(double)), this, SLOT(onVrFovFromViewer(double)) );

    // Catch the Tab key on the canvas before Qt's focus traversal consumes it.
    _plusViewer->installEventFilter(this);

    // Automated QA hooks: start the pane in VR mode / full-frame processing.
    if (std::getenv("NATRON_VIEWERPLUS_START_VR") != NULL) {
        _plusViewer->setMode(ViewerPlusGL::eModeVR);
    }
    if (std::getenv("NATRON_VIEWERPLUS_FULLFRAME") != NULL) {
        setFullFrameProcessing(true);
        _imp->fullFrameProcessingButton->setChecked(true);
    }
}

ViewerPlusTab::~ViewerPlusTab()
{
}

ViewerPlusGL*
ViewerPlusTab::getPlusViewer() const
{
    return _plusViewer;
}

void
ViewerPlusTab::keyPressEvent(QKeyEvent* e)
{
    if ( _plusViewer && (e->key() == Qt::Key_Tab) && (e->modifiers() == Qt::NoModifier) ) {
        _plusViewer->toggleMode();
        e->accept();
        return;
    }
    ViewerTab::keyPressEvent(e);
}

bool
ViewerPlusTab::eventFilter(QObject* target, QEvent* e)
{
    if ( _plusViewer && (e->type() == QEvent::KeyPress) && (target == _plusViewer) ) {
        QKeyEvent* ke = static_cast<QKeyEvent*>(e);
        if ( (ke->key() == Qt::Key_Tab) && (ke->modifiers() == Qt::NoModifier) ) {
            _plusViewer->toggleMode();
            return true;
        }
    }
    return ViewerTab::eventFilter(target, e);
}

void
ViewerPlusTab::onVrModeSelected(int index)
{
    if (!_plusViewer) {
        return;
    }
    _plusViewer->setMode( (index == 1) ? ViewerPlusGL::eModeVR : ViewerPlusGL::eMode2D );
    _plusViewer->setFocus();
}

void
ViewerPlusTab::onVrModeChanged(int mode)
{
    if (_vrModeCombo) {
        const bool wasBlocked = _vrModeCombo->blockSignals(true);
        _vrModeCombo->setCurrentIndex_no_emit(mode);
        _vrModeCombo->blockSignals(wasBlocked);
    }
    if (_vrControls) {
        _vrControls->setVisible(mode == (int)ViewerPlusGL::eModeVR);
    }
}

void
ViewerPlusTab::onVrFovSpin(double fov)
{
    if ( _syncingFov || !_plusViewer ) {
        return;
    }
    _plusViewer->setFovDeg(fov);
}

void
ViewerPlusTab::onVrFovFromViewer(double fov)
{
    if (!_vrFovBox) {
        return;
    }
    _syncingFov = true;
    _vrFovBox->setValue(fov);
    _syncingFov = false;
}

void
ViewerPlusTab::onVrLayoutSelected(int index)
{
    if (!_plusViewer) {
        return;
    }
    _plusViewer->setLayoutMode( (ViewerPlusGL::VRLayout)index );
}

void
ViewerPlusTab::onVrEyeSelected(int index)
{
    if (!_plusViewer) {
        return;
    }
    _plusViewer->setEye(index);
}

void
ViewerPlusTab::onVrResetView()
{
    if (!_plusViewer) {
        return;
    }
    _plusViewer->resetLook();
    _plusViewer->update();
}

NATRON_NAMESPACE_EXIT
