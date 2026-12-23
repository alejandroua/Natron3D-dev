/* ***** BEGIN LICENSE BLOCK *****
 * This file is part of Natron <https://natrongithub.github.io/>.
 *
 * Attribute locations baked into the ported core-profile shaders.
 *
 * On macOS everything is drawn through Gui/GLCompat, which binds the legacy
 * client arrays to its own compact layout: 0 position, 1 colour, 2 texcoord,
 * 3 normal.  On Windows/Linux the same shaders run in Qt's compatibility
 * context against the real fixed-function pipeline, where the legacy arrays
 * alias to the ARB_compatibility generic attributes instead: 0 vertex,
 * 2 normal, 3 colour and 8..15 for the texture coordinate sets.  Declaring a
 * shader input at 2 for the UVs or 1 for the colour only works on the compat
 * layer - on the native path the UVs would read the normal array and the
 * colour would read the weight array.  Keep these in sync with the arrays
 * each draw call feeds (glVertexPointer, glColorPointer, glTexCoordPointer,
 * glNormalPointer).
 * ***** END LICENSE BLOCK ***** */

#ifndef NATRON_GUI_GLATTRIBLOCATIONS_H
#define NATRON_GUI_GLATTRIBLOCATIONS_H

#include "Global/Macros.h"

#if defined(__NATRON_OSX__)
#  define NATRON_GLSL_ATTR_POS      "0"
#  define NATRON_GLSL_ATTR_COLOR    "1"
#  define NATRON_GLSL_ATTR_TEXCOORD "2"
#  define NATRON_GLSL_ATTR_NORMAL   "3"
#else
#  define NATRON_GLSL_ATTR_POS      "0"
#  define NATRON_GLSL_ATTR_COLOR    "3"
#  define NATRON_GLSL_ATTR_TEXCOORD "8"
#  define NATRON_GLSL_ATTR_NORMAL   "2"
#endif

#endif // NATRON_GUI_GLATTRIBLOCATIONS_H
