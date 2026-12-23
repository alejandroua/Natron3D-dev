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
#include <QApplication>
#include <QCursor>
#include <QEvent>
#include <QHBoxLayout>
#include <QKeyEvent>
#include <QWidget>

#include "Engine/EffectInstance.h"
#include "Engine/Node.h"
#include "Engine/Project.h"
#include "Engine/TimeLine.h"
#include "Engine/Utils.h" // convertFromPlainText
#include "Engine/Dev/ViewerPlus/ViewerPlusNode.h"
#include "Engine/Dev/Scene3D/CameraProvider.h"

#include "Gui/Button.h"
#include "Gui/ComboBox.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/InfoViewerWidget.h"
#include "Gui/SpinBox.h"
#include "Gui/Viewport3D.h"

NATRON_NAMESPACE_ENTER

class ViewerPlusHoverFilter
    : public QObject
{
public:

    explicit ViewerPlusHoverFilter(ViewerPlusTab* tab)
        : QObject(tab)
        , _tab(tab)
    {
    }

    virtual bool eventFilter(QObject* target, QEvent* e) OVERRIDE
    {
        return _tab ? _tab->handleAppHoverTab(target, e) : false;
    }

private:

    ViewerPlusTab* _tab;
};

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
    , _cameraCombo(nullptr)
    , _viewport3D(nullptr)
    , _hoverFilter(nullptr)
    , _activeMode(eTabMode2D)
    , _last2DMode(eTabMode2D)
    , _syncingModeCombo(false)
    , _syncingFov(false)
    , _firstShow3D(true)
{
    _plusViewer = dynamic_cast<ViewerPlusGL*>( getViewer() );
    if (!_plusViewer) {
        return;
    }

    // Dedicated ViewerPlus row (mode selector + VR controls + 3D camera). A
    // separate row keeps the 2D toolbar untouched and guarantees the mode
    // switch stays visible even in a narrow pane.
    _plusRow = new QWidget(this);
    QHBoxLayout* plusRowLayout = new QHBoxLayout(_plusRow);
    plusRowLayout->setContentsMargins(0, 0, 0, 0);
    plusRowLayout->setSpacing(4);

    // Mode selector: 2D / VR / 3D. Unavailable entries are disabled.
    _vrModeCombo = new ComboBox(_plusRow);
    _vrModeCombo->addItem( QString::fromUtf8("2D") );
    _vrModeCombo->addItem( QString::fromUtf8("VR") );
    _vrModeCombo->addItem( QString::fromUtf8("3D") );
    _vrModeCombo->setCurrentIndex_no_emit(0);
    _vrModeCombo->setFocusPolicy(Qt::NoFocus);
    _vrModeCombo->setFixedWidth(52);
    _vrModeCombo->setToolTip( QString::fromUtf8("<p><b>") + tr("ViewerPlus mode:") + QString::fromUtf8("</b></p><p>")
                             + tr("2D is the standard viewer; VR is the equirectangular / 360 sub-mode; "
                                  "3D displays the scene connected to input 3. Press Tab over this pane "
                                  "to toggle 2D and 3D when both inputs are connected.") + QString::fromUtf8("</p>") );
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

    // 3D-only controls: look-through camera selector.
    _cameraCombo = new ComboBox(_plusRow);
    _cameraCombo->addItem( QString::fromUtf8("Default") );
    _cameraCombo->setCurrentIndex_no_emit(0);
    _cameraCombo->setFocusPolicy(Qt::NoFocus);
    _cameraCombo->setFixedWidth(150);
    _cameraCombo->setToolTip( tr("3D view camera: orbit (Default) or look through a camera node in the 3D scene input.") );
    _cameraCombo->setVisible(false);
    plusRowLayout->addWidget(_cameraCombo);

    plusRowLayout->addStretch();

    _imp->mainLayout->insertWidget(0, _plusRow);

    // Embedded 3D viewport, placed between the 2D canvas and the info bars.
    _viewport3D = new Viewport3D(gui);
    _viewport3D->setObjectName("viewerPlus3DViewport");
    _viewport3D->setEmptyWhenNoSceneRoot(true);
    _viewport3D->setLookThroughImageControls(true);
    _viewport3D->hide();
    _imp->viewerSubContainerLayout->insertWidget(1, _viewport3D);
    if (gui) {
        gui->registerEmbeddedViewport3D(_viewport3D);
    }

    QObject::connect( _vrModeCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onModeComboSelected(int)) );
    QObject::connect( _vrLayoutCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onVrLayoutSelected(int)) );
    QObject::connect( _vrEyeCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onVrEyeSelected(int)) );
    QObject::connect( _vrFovBox, SIGNAL(valueChanged(double)), this, SLOT(onVrFovSpin(double)) );
    QObject::connect( _vrResetButton, SIGNAL(clicked()), this, SLOT(onVrResetView()) );
    QObject::connect( _cameraCombo, SIGNAL(currentIndexChanged(int)), this, SLOT(onCameraSelected(int)) );
    _cameraCombo->installEventFilter(this);
    QObject::connect( _plusViewer, SIGNAL(fovChanged(double)), this, SLOT(onVrFovFromViewer(double)) );

    NodePtr wrapperNode = getInternalNode()->getNode();
    QObject::connect( wrapperNode.get(), SIGNAL(inputChanged(int)), this, SLOT(onViewerPlusInputChanged(int)) );
    InspectorNode* inspector = dynamic_cast<InspectorNode*>( wrapperNode.get() );
    if (inspector) {
        QObject::connect( inspector, SIGNAL(activeInputsChanged()), this, SLOT(onViewerPlusActiveInputsChanged()) );
    }

    if (getGui() && getGui()->getApp()) {
        TimeLinePtr timeline = getGui()->getApp()->getTimeLine();
        if (timeline) {
            QObject::connect( timeline.get(), SIGNAL(frameChanged(SequenceTime,int)),
                              this, SLOT(onTimelineFrameChanged(SequenceTime,int)) );
        }
    }

    // App-level filter: Tab toggles 2D <-> 3D only when the cursor is over
    // this pane and both 2D and 3D inputs are connected.
    _hoverFilter = new ViewerPlusHoverFilter(this);
    if (qApp) {
        qApp->installEventFilter(_hoverFilter);
    }

    refresh3DCameraCombo();
    sync3DSceneRoot();
    refreshModeAvailability();

    // Automated QA hooks: start the pane in VR / 3D mode or full-frame processing.
    if (std::getenv("NATRON_VIEWERPLUS_START_VR") != NULL && getPlusNode() && getPlusNode()->has2DInput()) {
        setTabModeInternal(eTabModeVR, false);
    }
    if (std::getenv("NATRON_VIEWERPLUS_START_3D") != NULL) {
        setTabModeInternal(eTabMode3D, false);
    }
    if (std::getenv("NATRON_VIEWERPLUS_FULLFRAME") != NULL) {
        setFullFrameProcessing(true);
        _imp->fullFrameProcessingButton->setChecked(true);
    }
}

ViewerPlusTab::~ViewerPlusTab()
{
    if (_hoverFilter && qApp) {
        qApp->removeEventFilter(_hoverFilter);
    }
    if (_viewport3D) {
        Gui* gui = getGui();
        if (gui) {
            gui->unregisterEmbeddedViewport3D(_viewport3D);
        }
    }
}

ViewerPlusGL*
ViewerPlusTab::getPlusViewer() const
{
    return _plusViewer;
}

ViewerPlusNode*
ViewerPlusTab::getPlusNode() const
{
    return dynamic_cast<ViewerPlusNode*>( getInternalNode() );
}

ViewerPlusTab::TabMode
ViewerPlusTab::getTabMode() const
{
    return _activeMode;
}

void
ViewerPlusTab::setTabMode(TabMode mode)
{
    setTabModeInternal(mode, true);
}

bool
ViewerPlusTab::canToggle2D3D() const
{
    return getPlusNode() != nullptr;
}

bool
ViewerPlusTab::handleAppHoverTab(QObject* /*target*/, QEvent* e)
{
    if (!e || e->type() != QEvent::KeyPress) {
        return false;
    }
    QKeyEvent* ke = static_cast<QKeyEvent*>(e);
    if ( (ke->key() != Qt::Key_Tab) || (ke->modifiers() != Qt::NoModifier) ) {
        return false;
    }
    if (QApplication::activeModalWidget() || QApplication::activePopupWidget()) {
        return false;
    }
    QWidget* underMouse = qApp ? qApp->widgetAt(QCursor::pos()) : nullptr;
    if (!underMouse || !(underMouse == this || isAncestorOf(underMouse))) {
        return false;
    }
    if (!canToggle2D3D()) {
        return false;
    }
    toggle2D3D();
    return true;
}

void
ViewerPlusTab::toggle2D3D()
{
    if (!canToggle2D3D()) {
        return;
    }
    TabMode target = (_activeMode == eTabMode3D) ? _last2DMode : eTabMode3D;
    if (target != eTabMode2D && target != eTabModeVR && target != eTabMode3D) {
        target = eTabMode2D;
    }
    setTabModeInternal(target, true);
}

void
ViewerPlusTab::setTabModeInternal(TabMode mode, bool giveFocus)
{
    if (!_plusViewer) {
        return;
    }
    ViewerPlusNode* node = getPlusNode();
    (void)node;

    if (mode != eTabMode2D && mode != eTabModeVR && mode != eTabMode3D) {
        mode = eTabMode2D;
    }

    const bool was3D = (_activeMode == eTabMode3D);
    _activeMode = mode;
    if (mode == eTabMode2D || mode == eTabModeVR) {
        _last2DMode = mode;
    }
    const bool is3D = (mode == eTabMode3D);

    if (is3D && !was3D) {
        _imp->infoWidget[0]->hide();
        _imp->infoWidget[1]->hide();
    } else if (!is3D && was3D) {
        update2DInfoBars();
    }

    if (_imp->viewer) {
        _imp->viewer->setVisible(!is3D);
    }
    if (_viewport3D) {
        _viewport3D->setVisible(is3D);
    }
    if (_vrControls) {
        _vrControls->setVisible(mode == eTabModeVR);
    }
    if (_cameraCombo) {
        _cameraCombo->setVisible(is3D);
    }
    if (mode == eTabModeVR) {
        _plusViewer->setMode(ViewerPlusGL::eModeVR);
    } else {
        _plusViewer->setMode(ViewerPlusGL::eMode2D);
    }

    if (_vrModeCombo) {
        _syncingModeCombo = true;
        _vrModeCombo->setCurrentIndex_no_emit((int)mode);
        _syncingModeCombo = false;
    }

    if (is3D) {
        sync3DSceneRoot();
        refresh3DCameraCombo();
        if (_viewport3D && _firstShow3D) {
            _viewport3D->frameAll();
            _firstShow3D = false;
        }
    }

    if (giveFocus) {
        if (is3D && _viewport3D) {
            _viewport3D->setFocus();
        } else {
            _plusViewer->setFocus();
        }
    }
}

void
ViewerPlusTab::refreshModeAvailability()
{
    if (!_plusViewer) {
        return;
    }
    ViewerPlusNode* node = getPlusNode();
    const bool has2D = node && node->has2DInput();

    if (_vrModeCombo) {
        // All modes remain selectable even with no inputs: they show an empty
        // viewer / empty 3D scene. Mode changes are strictly user-driven.
        _vrModeCombo->enableItem((int)eTabMode2D);
        _vrModeCombo->enableItem((int)eTabModeVR);
        _vrModeCombo->enableItem((int)eTabMode3D);
        _syncingModeCombo = true;
        _vrModeCombo->setCurrentIndex_no_emit((int)_activeMode);
        _syncingModeCombo = false;
    }
}

void
ViewerPlusTab::sync3DSceneRoot()
{
    if (!_viewport3D) {
        return;
    }
    ViewerPlusNode* node = getPlusNode();
    NodePtr root = node ? node->get3DInputNode() : NodePtr();
    if (_viewport3D->getSceneRootNode() != root) {
        _viewport3D->setSceneRootNode(root);
        _firstShow3D = true;
        refresh3DCameraCombo();
    }
}

void
ViewerPlusTab::refresh3DCameraCombo()
{
    if (!_cameraCombo) {
        return;
    }
    NodePtr previousCamera = _viewport3D ? _viewport3D->getLookThroughCamera() : NodePtr();
    const bool blocked = _cameraCombo->blockSignals(true);
    _cameraCombo->clear();
    _cameraNodes.clear();
    _cameraCombo->addItem( QString::fromUtf8("Default") );

    auto addCamera = [this](const NodePtr& n) {
        if (!n || !n->isActivated() || n->isNodeDisabled()) {
            return;
        }
        EffectInstancePtr eff = n->getEffectInstance();
        if (!eff || !dynamic_cast<CameraProvider*>(eff.get())) {
            return;
        }
        _cameraNodes.push_back(n);
        const std::string label = n->getLabel();
        _cameraCombo->addItem( QString::fromUtf8(label.empty() ? n->getScriptName().c_str() : label.c_str()) );
    };

    ViewerPlusNode* node = getPlusNode();
    NodePtr root = node ? node->get3DInputNode() : NodePtr();
    if (root) {
        NodesList nodes;
        Viewport3D::collectSubtreeNodes(root, nodes);
        for (NodesList::const_iterator it = nodes.begin(); it != nodes.end(); ++it) {
            addCamera(*it);
        }
    }

    // If the 3D input references a scene that carries the camera elsewhere
    // (e.g. a second Scene3D feeding Cycles/Render), still expose every
    // project camera so Look Through remains selectable.
    if (_cameraNodes.empty()) {
        GuiAppInstancePtr app = getGui() ? getGui()->getApp() : GuiAppInstancePtr();
        ProjectPtr project = app ? app->getProject() : ProjectPtr();
        if (project) {
            NodesList allNodes;
            project->getNodes_recursive(allNodes, true);
            for (NodesList::const_iterator it = allNodes.begin(); it != allNodes.end(); ++it) {
                addCamera(*it);
            }
        }
    }

    int selected = 0;
    if (previousCamera) {
        for (std::size_t i = 0; i < _cameraNodes.size(); ++i) {
            if (_cameraNodes[i] == previousCamera) {
                selected = (int)i + 1;
                break;
            }
        }
    }
    _cameraCombo->setCurrentIndex_no_emit(selected);
    _cameraCombo->setEnabled_natron(!_cameraNodes.empty());
    _cameraCombo->blockSignals(blocked);
    if (_viewport3D && selected == 0) {
        _viewport3D->setLookThroughCamera(NodePtr());
    }
}

void
ViewerPlusTab::update2DInfoBars()
{
    if (!_imp) {
        return;
    }
    if (_imp->infoWidget[0]) {
        _imp->infoWidget[0]->show();
    }
    if (_imp->infoWidget[1]) {
        const bool showB = (getCompositingOperator() != eViewerCompositingOperatorNone)
                           && _imp->secondInputImage
                           && _imp->secondInputImage->getEnabled_natron()
                           && (_imp->secondInputImage->activeIndex() != 0);
        _imp->infoWidget[1]->setVisible(showB);
    }
}

void
ViewerPlusTab::onModeComboSelected(int index)
{
    if (_syncingModeCombo || !_plusViewer) {
        return;
    }
    ViewerPlusNode* node = getPlusNode();
    if (!node) {
        return;
    }
    setTabModeInternal((TabMode)index, true);
}

void
ViewerPlusTab::onCameraSelected(int index)
{
    if (!_viewport3D) {
        return;
    }
    if (index > 0 && (index - 1) < (int)_cameraNodes.size()) {
        _viewport3D->setLookThroughCamera(_cameraNodes[index - 1]);
    } else {
        _viewport3D->setLookThroughCamera(NodePtr());
    }
}

void
ViewerPlusTab::onViewerPlusInputChanged(int /*inputNb*/)
{
    sync3DSceneRoot();
    refreshModeAvailability();
    if (_viewport3D && _activeMode == eTabMode3D) {
        _viewport3D->requestRedraw();
    }
}

bool
ViewerPlusTab::eventFilter(QObject* target, QEvent* e)
{
    if (target == _cameraCombo && e && e->type() == QEvent::MouseButtonPress) {
        refresh3DCameraCombo();
    }
    return ViewerTab::eventFilter(target, e);
}

void
ViewerPlusTab::onViewerPlusActiveInputsChanged()
{
    refreshModeAvailability();
    if (_activeMode == eTabMode3D && _imp) {
        _imp->infoWidget[0]->hide();
        _imp->infoWidget[1]->hide();
    }
}

void
ViewerPlusTab::onTimelineFrameChanged(SequenceTime /*frame*/, int /*reason*/)
{
    if (_viewport3D && _activeMode == eTabMode3D) {
        _viewport3D->requestRedraw();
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
