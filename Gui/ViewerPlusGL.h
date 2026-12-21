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

#ifndef NATRON_GUI_VIEWERPLUSGL_H
#define NATRON_GUI_VIEWERPLUSGL_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "Global/Macros.h"
#include "Global/GlobalDefines.h"

#include <memory>

#include "Gui/ViewerGL.h"

NATRON_NAMESPACE_ENTER

/**
 * ViewerPlusGL -- the ViewerPlus extended canvas.
 *
 * It is a ViewerGL (all 2D traits: float textures + GPU OCIO, multi-pass A/B
 * wipe/stack blend, overlays, partial updates/mipmaps/premult, shared picker)
 * with an extra VR equirectangular sub-mode (kVR) layered on the same
 * render/upload path (no CPU byte bake). The Tab key toggles 2D <-> VR.
 *
 * VR mode keeps the 2D geometry/overlay/wipe system and replaces only the
 * sampling: the fragment shaders map screen fragments to a lat-long sphere
 * (yaw/pitch look-around, FOV zoom, stereo packing, FOV-window sub-rect).
 */
class ViewerPlusGL
    : public ViewerGL
{
    GCC_DIAG_SUGGEST_OVERRIDE_OFF
    Q_OBJECT
    GCC_DIAG_SUGGEST_OVERRIDE_ON

public:

    enum Mode
    {
        eMode2D = 0,
        eModeVR = 1
    };

    enum VRLayout
    {
        eLayoutMono = 0,
        eLayoutOverUnder = 1,
        eLayoutSideBySide = 2
    };

    explicit ViewerPlusGL(ViewerTab* parent,
                          const QOpenGLWidget* shareWidget = NULL);
    virtual ~ViewerPlusGL() OVERRIDE;

    Mode getMode() const;
    void setMode(Mode m);
    void toggleMode();
    bool isVRMode() const;

    void setLook(double yawDeg, double pitchDeg, double fovDeg);
    void getLook(double* yawDeg, double* pitchDeg, double* fovDeg) const;
    void resetLook();

    void setFovDeg(double fovDeg);
    double getFovDeg() const;
    void setLayoutMode(VRLayout l);
    VRLayout getLayoutMode() const;
    void setEye(int eye);
    int getEye() const;

    // OpenGLViewerI overrides
    virtual double getZoomFactor() const OVERRIDE WARN_UNUSED_RETURN;
    virtual RectI getImageRectangleDisplayed(const RectI & imageRoDPixel,
                                             const double par,
                                             unsigned int mipmapLevel) OVERRIDE;
    virtual void fitImageToFormat() OVERRIDE;
    virtual void updateColorPicker(int textureIndex,
                                   int x = std::numeric_limits<int>::max(),
                                   int y = std::numeric_limits<int>::max()) OVERRIDE;

Q_SIGNALS:

    void modeChanged(int mode);
    void fovChanged(double fovDeg);

protected:

    virtual void paintGL() OVERRIDE;
    virtual void mousePressEvent(QMouseEvent* e) OVERRIDE;
    virtual void mouseReleaseEvent(QMouseEvent* e) OVERRIDE;
    virtual void mouseMoveEvent(QMouseEvent* e) OVERRIDE;
    virtual void wheelEvent(QWheelEvent* e) OVERRIDE;

private:

    struct Impl;
    std::unique_ptr<Impl> _vr;

    void paintVR();
    void drawVRQuad(unsigned int mipmapLevel, int textureIndex, int polygonMode);
    void buildVRShadersIfNeeded();
    void buildVROcioShaderIfNeeded();
    void activateVRShader(int textureIndex,
                          unsigned int mipmapLevel,
                          const RectD& geoRect,
                          double zoomLeft,
                          double zoomRight,
                          double zoomBottom,
                          double zoomTop);
    void unbindVRShader();
    void getStereoCrop(double* x0, double* x1, double* y0, double* y1) const;
    bool widgetToPanoCanonical(int x, int y, QPointF* out) const;
    bool pickColorVR(double x, double y, bool pickInput);
    void maybeRerenderForVR();
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_GUI_VIEWERPLUSGL_H
