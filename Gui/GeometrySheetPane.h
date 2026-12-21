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

#ifndef NATRON_GUI_GEOMETRYSHEETPANE_H
#define NATRON_GUI_GEOMETRYSHEETPANE_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"

CLANG_DIAG_OFF(deprecated)
CLANG_DIAG_OFF(uninitialized)
#include <QWidget>
CLANG_DIAG_ON(deprecated)
CLANG_DIAG_ON(uninitialized)

#include "Global/QtCompat.h"

#include "Gui/PanelWidget.h"
#include "Gui/GuiFwd.h"

NATRON_NAMESPACE_ENTER

/**
 * @brief Central pane listing the archive contents of any archive-capable
 * node in the project (ReadGeo, ReadGeoArchive, ReadAlembicArchive, ...).
 *
 * The node selector is populated from the project's active nodes and the
 * selected node's hierarchy is shown in the shared ArchiveTreeWidget, with
 * the same search / check / context-menu actions as the node settings panel.
 */
class GeometrySheetPane
    : public QWidget
    , public PanelWidget
{
GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
GCC_DIAG_SUGGEST_OVERRIDE_ON

public:
    GeometrySheetPane(Gui* gui);
    virtual ~GeometrySheetPane();

    virtual void onPanelMadeCurrent() OVERRIDE;

    void refreshNodeList(bool force);

private Q_SLOTS:
    void onSelectionChanged(int index);
    void onRefreshClicked();
    void onSyncTimeout();

private:
    void rebuildTreeForCurrent();
    void clearTree();
    void syncBoundTree();

    struct GeometrySheetPanePrivate;
    GeometrySheetPanePrivate* _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_GEOMETRYSHEETPANE_H
