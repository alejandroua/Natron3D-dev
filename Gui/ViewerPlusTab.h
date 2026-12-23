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

#ifndef NATRON_GUI_VIEWERPLUSTAB_H
#define NATRON_GUI_VIEWERPLUSTAB_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"
#include "Global/GlobalDefines.h"
#include "Global/QtCompat.h"

#include <vector>

#include "Gui/ViewerTab.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

class ViewerPlusHoverFilter;
class ViewerPlusNode;

/**
 * ViewerPlusTab -- the pane of a ViewerPlus node.
 *
 * Inherits the full 2D ViewerTab shell (toolbar, player, info bars, picker,
 * colorspace, layer/alpha, A/B, gain/gamma, timeline, viewer contexts) and
 * adds the ViewerPlus mode selector (2D/VR/3D), the VR sub-mode controls
 * (stereo layout/eye, FOV, reset view), an embedded Viewport3D for the
 * dedicated 3D scene input, and the hover-scoped Tab toggle.
 */
class ViewerPlusTab
    : public ViewerTab
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    enum TabMode
    {
        eTabMode2D = 0,
        eTabModeVR = 1,
        eTabMode3D = 2
    };

    explicit ViewerPlusTab(const std::list<NodeGuiPtr> & existingNodesContext,
                           const std::list<NodeGuiPtr>& activePluginsContext,
                           Gui* gui,
                           ViewerInstance* node,
                           QWidget* parent = 0);
    virtual ~ViewerPlusTab() OVERRIDE;

    ViewerPlusGL* getPlusViewer() const;

    TabMode getTabMode() const;
    void setTabMode(TabMode mode);
    bool canToggle2D3D() const;
    bool handleAppHoverTab(QObject* target, QEvent* e);

private Q_SLOTS:

    void onModeComboSelected(int index);
    void onCameraSelected(int index);
    void onVrLayoutSelected(int index);
    void onVrEyeSelected(int index);
    void onVrFovSpin(double fov);
    void onVrFovFromViewer(double fov);
    void onVrResetView();
    void onViewerPlusInputChanged(int inputNb);
    void onViewerPlusActiveInputsChanged();
    void onTimelineFrameChanged(SequenceTime frame, int reason);

private:

    friend class ViewerPlusHoverFilter;

    ViewerPlusNode* getPlusNode() const;
    void setTabModeInternal(TabMode mode, bool giveFocus);
    void refreshModeAvailability();
    void sync3DSceneRoot();
    void refresh3DCameraCombo();
    void update2DInfoBars();
    void toggle2D3D();
    virtual bool eventFilter(QObject* target, QEvent* e) OVERRIDE;

    ViewerPlusGL* _plusViewer;
    QWidget* _plusRow;
    QWidget* _vrControls;
    ComboBox* _vrModeCombo;
    ComboBox* _vrLayoutCombo;
    ComboBox* _vrEyeCombo;
    SpinBox* _vrFovBox;
    Button* _vrResetButton;
    ComboBox* _cameraCombo;
    Viewport3D* _viewport3D;
    ViewerPlusHoverFilter* _hoverFilter;
    std::vector<NodePtr> _cameraNodes;
    TabMode _activeMode;
    TabMode _last2DMode;
    bool _syncingModeCombo;
    bool _syncingFov;
    bool _firstShow3D;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_VIEWERPLUSTAB_H
