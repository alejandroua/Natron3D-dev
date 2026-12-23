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

#ifndef NATRON_ENGINE_DEV_VIEWERPLUS_VIEWERPLUSNODE_H
#define NATRON_ENGINE_DEV_VIEWERPLUS_VIEWERPLUSNODE_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

#include "Engine/ViewerInstance.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief The "ViewerPlus" node: a ViewerInstance whose pane is the unified
 * ViewerPlus canvas (ViewerPlusTab / ViewerPlusGL): the 2D viewer base plus
 * the VR equirectangular sub-mode, toggled with Tab.
 *
 * Node-level behaviour is the standard ViewerInstance (same inputs/cache/
 * render engine); only the pane differs (see GuiAppInstance::createNodeGui ->
 * Gui::createViewerPlusGui).
 */
class ViewerPlusNode
    : public ViewerInstance
{
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    static EffectInstance* BuildEffect(NodePtr n) { return new ViewerPlusNode(n); }

    // Dedicated scene input (third input, index 2): receives 3D node graphs
    // (Cube3D/ReadGeo/SceneGroup/...). It is neither A nor B.
    enum InputIndex
    {
        eInput3D = 2
    };

    explicit ViewerPlusNode(NodePtr node);
    virtual ~ViewerPlusNode();

    virtual std::string getPluginID() const OVERRIDE FINAL;
    virtual std::string getPluginLabel() const OVERRIDE FINAL;
    virtual std::string getPluginDescription() const OVERRIDE FINAL;
    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL;

    virtual std::string getInputLabel(int inputNb) const OVERRIDE;
    virtual bool isInputScene(int inputNb) const OVERRIDE;

    // Inputs 1/2 are A/B images; input 3 is the dedicated 3D scene input.
    virtual int getNInputs() const OVERRIDE;

    // Mode availability: a 2D image is connected to an A/B image input, or a
    // geometry scene is connected to the dedicated 3D scene input.
    bool has2DInput() const;
    bool has3DInput() const;
    NodePtr get3DInputNode() const;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_DEV_VIEWERPLUS_VIEWERPLUSNODE_H
