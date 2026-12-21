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

#include "Gui/ViewerTab.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * ViewerPlusTab -- the pane of a ViewerPlus node.
 *
 * Inherits the full 2D ViewerTab shell (toolbar, player, info bars, picker,
 * colorspace, layer/alpha, A/B, gain/gamma, timeline, viewer contexts) and
 * adds the ViewerPlus mode selector plus the VR sub-mode controls (stereo
 * layout/eye, FOV, reset view). The GL canvas is a ViewerPlusGL.
 */
class ViewerPlusTab
    : public ViewerTab
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    explicit ViewerPlusTab(const std::list<NodeGuiPtr> & existingNodesContext,
                           const std::list<NodeGuiPtr>& activePluginsContext,
                           Gui* gui,
                           ViewerInstance* node,
                           QWidget* parent = 0);
    virtual ~ViewerPlusTab() OVERRIDE;

    ViewerPlusGL* getPlusViewer() const;

protected:

    virtual void keyPressEvent(QKeyEvent* e) OVERRIDE;
    virtual bool eventFilter(QObject* target, QEvent* e) OVERRIDE;

private Q_SLOTS:

    void onVrModeSelected(int index);
    void onVrModeChanged(int mode);
    void onVrFovSpin(double fov);
    void onVrFovFromViewer(double fov);
    void onVrLayoutSelected(int index);
    void onVrEyeSelected(int index);
    void onVrResetView();

private:

    ViewerPlusGL* _plusViewer;
    QWidget* _plusRow;
    QWidget* _vrControls;
    ComboBox* _vrModeCombo;
    ComboBox* _vrLayoutCombo;
    ComboBox* _vrEyeCombo;
    SpinBox* _vrFovBox;
    Button* _vrResetButton;
    bool _syncingFov;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_VIEWERPLUSTAB_H
