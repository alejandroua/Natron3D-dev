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

#include "ViewerPlusNode.h"

#include "../../AppManager.h"
#include "../../Node.h"

NATRON_NAMESPACE_ENTER

ViewerPlusNode::ViewerPlusNode(NodePtr node)
    : ViewerInstance(node)
{
}

ViewerPlusNode::~ViewerPlusNode()
{
}

std::string
ViewerPlusNode::getPluginID() const
{
    return PLUGINID_NATRON_VIEWERPLUS;
}

std::string
ViewerPlusNode::getPluginLabel() const
{
    return "ViewerPlus";
}

void
ViewerPlusNode::getPluginGrouping(std::list<std::string>* grouping) const
{
    grouping->push_back(PLUGIN_GROUP_IMAGE);
}

std::string
ViewerPlusNode::getPluginDescription() const
{
    return tr("ViewerPlus: unified 2D / VR / 3D viewer. Inputs 1 and 2 are the "
              "2D A/B image inputs; input 3 is the dedicated 3D scene input. "
              "Press Tab in the pane to toggle 2D and 3D when both are connected.").toStdString();
}

std::string
ViewerPlusNode::getInputLabel(int inputNb) const
{
    if (inputNb == eInput3D) {
        return "3D";
    }
    return ViewerInstance::getInputLabel(inputNb);
}

bool
ViewerPlusNode::isInputScene(int inputNb) const
{
    return inputNb == eInput3D;
}

int
ViewerPlusNode::getNInputs() const
{
    return eInput3D + 1;
}

bool
ViewerPlusNode::has2DInput() const
{
    NodePtr self = getNode();
    if (!self) {
        return false;
    }
    int activeA = -1, activeB = -1;
    getActiveInputs(activeA, activeB);
    if (activeA >= 0 && activeA != eInput3D && self->getInput(activeA)) {
        return true;
    }
    if (activeB >= 0 && activeB != eInput3D && self->getInput(activeB)) {
        return true;
    }
    const int maxInputs = self->getNInputs();
    for (int i = 0; i < maxInputs; ++i) {
        if (i != eInput3D && self->getInput(i)) {
            return true;
        }
    }
    return false;
}

bool
ViewerPlusNode::has3DInput() const
{
    return get3DInputNode() != NodePtr();
}

NodePtr
ViewerPlusNode::get3DInputNode() const
{
    NodePtr self = getNode();
    return self ? self->getInput(eInput3D) : NodePtr();
}

NATRON_NAMESPACE_EXIT
