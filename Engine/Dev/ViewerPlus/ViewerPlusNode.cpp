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
    return tr("ViewerPlus: the unified viewer with a 2D base and a VR "
              "equirectangular sub-mode. Press Tab in the viewer to toggle "
              "between 2D and VR.").toStdString();
}

NATRON_NAMESPACE_EXIT
