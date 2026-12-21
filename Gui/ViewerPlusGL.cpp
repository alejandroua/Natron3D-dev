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

#include "ViewerPlusGL.h"
#include "ViewerGLPrivate.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <limits>
#include <memory>

#include "Global/GLIncludes.h"
#include "Global/Macros.h"

#include <QCursor>
#include <QMouseEvent>
#include <QWheelEvent>
#include <QOpenGLContext>
#include <QOpenGLShaderProgram>
#include <QVector2D>

#include <OpenColorIO/OpenColorIO.h>
namespace OCIO_VP = OCIO_NAMESPACE;

#include "Engine/AppManager.h"
#include "Engine/Image.h"
#include "Engine/Node.h"
#include "Engine/Settings.h"
#include "Engine/Texture.h"
#include "Engine/ViewerInstance.h"

#include "Gui/ActionShortcuts.h"
#include "Gui/Gui.h"
#include "Gui/GuiAppInstance.h"
#include "Gui/GuiApplicationManager.h"
#include "Gui/Histogram.h"
#include "Gui/InfoViewerWidget.h"
#include "Gui/Shaders.h"
#include "Gui/ViewerTab.h"

#ifndef M_PI
#define M_PI 3.14159265358979323846264338327950288
#endif

NATRON_NAMESPACE_ENTER

namespace {

static const double kVRPitchClampDeg = 87.5;
static const double kVRFovMin = 10.0;
static const double kVRFovMax = 130.0;
static const double kVRDefaultFov = 70.0;

static double clampD(double v, double lo, double hi)
{
    if (v < lo) {
        return lo;
    }
    if (v > hi) {
        return hi;
    }
    return v;
}

class VrBlendSetter
{
    bool didBlend;

public:
    explicit VrBlendSetter(ImagePremultiplicationEnum premult)
    {
        didBlend = premult != eImagePremultiplicationOpaque;
        if (didBlend) {
            glEnable(GL_BLEND);
        }
        switch (premult) {
        case eImagePremultiplicationPremultiplied:
            glBlendFunc(GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case eImagePremultiplicationUnPremultiplied:
            glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
            break;
        case eImagePremultiplicationOpaque:
            break;
        }
    }
    ~VrBlendSetter()
    {
        if (didBlend) {
            glDisable(GL_BLEND);
        }
    }
};

static const char* kVRMathGLSL =
    "uniform vec2 vrRectMin;\n"
    "uniform vec2 vrRectSize;\n"
    "uniform float vrTanHalfFov;\n"
    "uniform float vrAspect;\n"
    "uniform float vrYaw;\n"
    "uniform float vrPitch;\n"
    "uniform vec2 vrWin0;\n"
    "uniform vec2 vrWin1;\n"
    "uniform vec2 vrVis0;\n"
    "uniform vec2 vrVis1;\n"
    "uniform vec2 vrEye0;\n"
    "uniform vec2 vrEye1;\n"
    "vec2 vrComputePanoUV(vec2 fc) {\n"
    "    vec2 c = ((fc - vrRectMin) / vrRectSize) * 2.0 - 1.0;\n"
    "    vec3 dir = normalize(vec3(c.x * vrTanHalfFov * vrAspect, c.y * vrTanHalfFov, -1.0));\n"
    "    float cy = cos(vrYaw);\n"
    "    float sy = sin(vrYaw);\n"
    "    dir = vec3(cy * dir.x + sy * dir.z, dir.y, -sy * dir.x + cy * dir.z);\n"
    "    float cp = cos(vrPitch);\n"
    "    float sp = sin(vrPitch);\n"
    "    dir = vec3(dir.x, cp * dir.y + sp * dir.z, -sp * dir.y + cp * dir.z);\n"
    "    float lon = atan(dir.x, -dir.z);\n"
    "    float lat = asin(clamp(dir.y, -1.0, 1.0));\n"
    "    vec2 uv = vec2(0.5 + lon / 6.28318530717958647, 0.5 + lat / 3.1415926535897932);\n"
    "    return vrEye0 + uv * (vrEye1 - vrEye0);\n"
    "}\n";

static const char* kVRRGBFragSrc =
    "uniform sampler2D Tex;\n"
    "uniform float gain;\n"
    "uniform float offset;\n"
    "uniform int lut;\n"
    "uniform float gamma;\n"
    "uniform float applyColor;\n"
    "float vr_linear_to_srgb(float c) {\n"
    "    return (c <= 0.0031308) ? (12.92 * c) : (((1.0 + 0.055) * pow(c, 1.0 / 2.4)) - 0.055);\n"
    "}\n"
    "float vr_linear_to_rec709(float c) {\n"
    "    return (c < 0.018) ? (4.500 * c) : (1.099 * pow(c, 0.45) - 0.099);\n"
    "}\n"
    "float vr_linear_to_bt1886(float c) {\n"
    "    return pow(c, 1.0 / 2.4);\n"
    "}\n"
    "void main() {\n"
    "    vec2 puv = vrComputePanoUV(gl_FragCoord.xy);\n"
    "    vec4 color_tmp = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "    if (puv.x >= vrVis0.x && puv.x <= vrVis1.x && puv.y >= vrVis0.y && puv.y <= vrVis1.y) {\n"
    "        vec2 tuv = vrWin0 + puv * (vrWin1 - vrWin0);\n"
    "        color_tmp = texture2D(Tex, tuv);\n"
    "    }\n"
    "    if (applyColor > 0.5) {\n"
    "        color_tmp.rgb = (color_tmp.rgb * gain) + offset;\n"
    "        if (lut == 0) {\n"
    "            color_tmp.r = vr_linear_to_srgb(color_tmp.r);\n"
    "            color_tmp.g = vr_linear_to_srgb(color_tmp.g);\n"
    "            color_tmp.b = vr_linear_to_srgb(color_tmp.b);\n"
    "        } else if (lut == 2) {\n"
    "            color_tmp.r = vr_linear_to_rec709(color_tmp.r);\n"
    "            color_tmp.g = vr_linear_to_rec709(color_tmp.g);\n"
    "            color_tmp.b = vr_linear_to_rec709(color_tmp.b);\n"
    "        } else if (lut == 3) {\n"
    "            color_tmp.r = vr_linear_to_bt1886(color_tmp.r);\n"
    "            color_tmp.g = vr_linear_to_bt1886(color_tmp.g);\n"
    "            color_tmp.b = vr_linear_to_bt1886(color_tmp.b);\n"
    "        }\n"
    "        if (gamma <= 0.0) {\n"
    "            color_tmp.r = (color_tmp.r >= 1.0) ? 1.0 : 0.0;\n"
    "            color_tmp.g = (color_tmp.g >= 1.0) ? 1.0 : 0.0;\n"
    "            color_tmp.b = (color_tmp.b >= 1.0) ? 1.0 : 0.0;\n"
    "        } else {\n"
    "            color_tmp.r = pow(color_tmp.r, 1.0 / gamma);\n"
    "            color_tmp.g = pow(color_tmp.g, 1.0 / gamma);\n"
    "            color_tmp.b = pow(color_tmp.b, 1.0 / gamma);\n"
    "        }\n"
    "    }\n"
    "    gl_FragColor = color_tmp;\n"
    "}\n";

static const char* kVROcioMain =
    "\nvoid main() {\n"
    "    vec2 puv = vrComputePanoUV(gl_FragCoord.xy);\n"
    "    vec4 c = vec4(0.0, 0.0, 0.0, 1.0);\n"
    "    if (puv.x >= vrVis0.x && puv.x <= vrVis1.x && puv.y >= vrVis0.y && puv.y <= vrVis1.y) {\n"
    "        vec2 tuv = vrWin0 + puv * (vrWin1 - vrWin0);\n"
    "        c = texture2D(Tex, tuv);\n"
    "    }\n"
    "    c.rgb = c.rgb * gain + offset;\n"
    "    if (gamma <= 0.0) {\n"
    "        c.rgb = vec3(greaterThanEqual(c.rgb, vec3(1.0)));\n"
    "    } else if (gamma != 1.0) {\n"
    "        c.rgb = pow(clamp(c.rgb, vec3(0.0), vec3(1.0)), vec3(1.0 / gamma));\n"
    "    }\n"
    "    c = OCIODisplay(c);\n"
    "    gl_FragColor = c;\n"
    "}\n";

} // anonymous namespace

struct ViewerPlusGL::Impl
{
    explicit Impl(ViewerPlusGL* q_)
        : q(q_)
        , mode(eMode2D)
        , yawDeg(0.)
        , pitchDeg(0.)
        , fovDeg(kVRDefaultFov)
        , layout(eLayoutMono)
        , eye(0)
        , lookDragging(false)
        , lastMouseX(-1)
        , lastMouseY(-1)
        , wipeInteraction(false)
        , shaderCtx(nullptr)
        , ocioBuilt(false)
        , ocioShaderValid(false)
        , usedOcio(false)
        , lastBoundProgram(nullptr)
    {
    }

    ViewerPlusGL* q;
    Mode mode;

    double yawDeg;
    double pitchDeg;
    double fovDeg;
    VRLayout layout;
    int eye;

    bool lookDragging;
    int lastMouseX;
    int lastMouseY;
    bool wipeInteraction;

    QOpenGLContext* shaderCtx;
    std::unique_ptr<QOpenGLShaderProgram> shaderRGB;
    std::unique_ptr<QOpenGLShaderProgram> shaderOCIO;
    bool ocioBuilt;
    bool ocioShaderValid;
    std::string ocioKey;
    bool usedOcio;
    QOpenGLShaderProgram* lastBoundProgram;
};

ViewerPlusGL::ViewerPlusGL(ViewerTab* parent,
                           const QOpenGLWidget* shareWidget)
    : ViewerGL(parent, shareWidget)
    , _vr( new Impl(this) )
{
    setFocusPolicy(Qt::ClickFocus);
}

ViewerPlusGL::~ViewerPlusGL()
{
    if ( isValid() ) {
        makeCurrent();
    }
    if ( _vr && _vr->shaderRGB ) {
        _vr->shaderRGB.reset();
    }
    if ( _vr && _vr->shaderOCIO ) {
        _vr->shaderOCIO.reset();
    }
}

ViewerPlusGL::Mode
ViewerPlusGL::getMode() const
{
    return _vr->mode;
}

void
ViewerPlusGL::maybeRerenderForVR()
{
    if ( (_vr->mode != eModeVR) || !_imp || !_imp->viewerTab ) {
        return;
    }
    if ( !_imp->displayTextures[0].texture || !_imp->displayTextures[1].texture ) {
        return;
    }
    if ( !_imp->viewerTab->getGui() ) {
        return;
    }
    if ( !getViewerTab()->isFullFrameProcessingEnabled() ) {
        checkIfViewPortRoIValidOrRender();
    }
}

void
ViewerPlusGL::setMode(Mode m)
{
    if (_vr->mode == m) {
        return;
    }
    _vr->mode = m;
    _vr->lookDragging = false;
    _vr->lastMouseX = -1;
    _vr->lastMouseY = -1;
    _vr->wipeInteraction = false;
    update();
    Q_EMIT modeChanged((int)m);
    maybeRerenderForVR();
}

bool
ViewerPlusGL::isVRMode() const
{
    return _vr->mode == eModeVR;
}

void
ViewerPlusGL::toggleMode()
{
    setMode(_vr->mode == eModeVR ? eMode2D : eModeVR);
}

void
ViewerPlusGL::setLook(double yawDeg, double pitchDeg, double fovDeg)
{
    _vr->yawDeg = yawDeg;
    _vr->pitchDeg = clampD(pitchDeg, -kVRPitchClampDeg, kVRPitchClampDeg);
    bool fovChangedNow = false;
    double newFov = clampD(fovDeg, kVRFovMin, kVRFovMax);
    if (newFov != _vr->fovDeg) {
        _vr->fovDeg = newFov;
        fovChangedNow = true;
    }
    update();
    if (fovChangedNow) {
        Q_EMIT fovChanged(_vr->fovDeg);
    }
    maybeRerenderForVR();
}

void
ViewerPlusGL::getLook(double* yawDeg, double* pitchDeg, double* fovDeg) const
{
    if (yawDeg) {
        *yawDeg = _vr->yawDeg;
    }
    if (pitchDeg) {
        *pitchDeg = _vr->pitchDeg;
    }
    if (fovDeg) {
        *fovDeg = _vr->fovDeg;
    }
}

void
ViewerPlusGL::resetLook()
{
    setLook(0., 0., kVRDefaultFov);
}

void
ViewerPlusGL::setFovDeg(double fovDeg)
{
    setLook(_vr->yawDeg, _vr->pitchDeg, fovDeg);
}

double
ViewerPlusGL::getFovDeg() const
{
    return _vr->fovDeg;
}

void
ViewerPlusGL::setLayoutMode(VRLayout l)
{
    if (_vr->layout != l) {
        _vr->layout = l;
        update();
    }
}

ViewerPlusGL::VRLayout
ViewerPlusGL::getLayoutMode() const
{
    return _vr->layout;
}

void
ViewerPlusGL::setEye(int eye)
{
    eye = (eye == 1) ? 1 : 0;
    if (_vr->eye != eye) {
        _vr->eye = eye;
        update();
    }
}

int
ViewerPlusGL::getEye() const
{
    return _vr->eye;
}

void
ViewerPlusGL::getStereoCrop(double* x0, double* x1, double* y0, double* y1) const
{
    *x0 = 0.;
    *x1 = 1.;
    *y0 = 0.;
    *y1 = 1.;
    switch (_vr->layout) {
    case eLayoutOverUnder:
        if (_vr->eye == 0) {
            *y0 = 0.5;
            *y1 = 1.0;
        } else {
            *y0 = 0.0;
            *y1 = 0.5;
        }
        break;
    case eLayoutSideBySide:
        if (_vr->eye == 0) {
            *x0 = 0.0;
            *x1 = 0.5;
        } else {
            *x0 = 0.5;
            *x1 = 1.0;
        }
        break;
    case eLayoutMono:
    default:
        break;
    }
}

double
ViewerPlusGL::getZoomFactor() const
{
    if (_vr->mode != eModeVR) {
        return ViewerGL::getZoomFactor();
    }
    double rodH = getRoD(0).height();
    if ( !(rodH > 0.) ) {
        rodH = getRoD(1).height();
    }
    if ( !(rodH > 0.) ) {
        rodH = 2048.;
    }
    const double fovRad = _vr->fovDeg * M_PI / 180.;
    const double displayRows = rodH * fovRad / M_PI;
    if ( (displayRows < 1.) || (height() < 1) ) {
        return 1.;
    }
    double zoom = (double)height() / displayRows;
    if (zoom > 1.) {
        zoom = 1.;
    } else if (zoom < 0.01) {
        zoom = 0.01;
    }
    return zoom;
}

RectI
ViewerPlusGL::getImageRectangleDisplayed(const RectI & imageRoDPixel,
                                         const double par,
                                         unsigned int mipmapLevel)
{
    if ( (_vr->mode == eModeVR) && !getViewerTab()->isFullFrameProcessingEnabled() ) {
        const double fovRad = _vr->fovDeg * M_PI / 180.;
        const double yawRad = _vr->yawDeg * M_PI / 180.;
        const double pitchRad = _vr->pitchDeg * M_PI / 180.;
        const double latSpan = std::min(fovRad / 2., M_PI / 2.);
        const double cosPitch = std::max(1e-3, std::cos(pitchRad));
        const double lonSpan = std::min(fovRad / (2. * cosPitch), M_PI);
        double latMin = pitchRad - latSpan;
        double latMax = pitchRad + latSpan;
        if (latMin < -M_PI / 2.) {
            latMin = -M_PI / 2.;
        }
        if (latMax > M_PI / 2.) {
            latMax = M_PI / 2.;
        }
        const double lonMin = yawRad - lonSpan;
        const double lonMax = yawRad + lonSpan;
        const int W = imageRoDPixel.width();
        const int H = imageRoDPixel.height();
        if ( (W > 0) && (H > 0) ) {
            auto wrapLon = [](double u) {
                while (u < 0.) { u += 1.; }
                while (u > 1.) { u -= 1.; }
                return u;
            };
            const double u0 = wrapLon(0.5 + lonMin / (2. * M_PI));
            const double u1 = wrapLon(0.5 + lonMax / (2. * M_PI));
            const double v0 = 0.5 + latMin / M_PI;
            const double v1 = 0.5 + latMax / M_PI;
            RectI roi;
            const int x1 = (int)std::floor( std::min(u0, u1) * W );
            const int x2 = (int)std::ceil( std::max(u0, u1) * W );
            roi.x1 = imageRoDPixel.x1 + std::max(0, std::min(W, x1));
            roi.x2 = imageRoDPixel.x1 + std::max(0, std::min(W, x2));
            if (roi.x2 <= roi.x1) {
                roi.x1 = imageRoDPixel.x1;
                roi.x2 = imageRoDPixel.x2;
            }
            roi.y1 = imageRoDPixel.y1 + std::max(0, std::min(H, (int)std::floor(v0 * H)));
            roi.y2 = imageRoDPixel.y1 + std::max(0, std::min(H, (int)std::ceil(v1 * H)));
            if (roi.y2 <= roi.y1) {
                roi.y1 = imageRoDPixel.y1;
                roi.y2 = imageRoDPixel.y2;
            }
            RectI clipped = roi.intersect(imageRoDPixel);
            if (!clipped.isNull()) {
                bool userRoiEnabled;
                RectD userRoI;
                {
                    QMutexLocker l(&_imp->userRoIMutex);
                    userRoiEnabled = _imp->userRoIEnabled;
                    userRoI = _imp->userRoI;
                }
                if (userRoiEnabled) {
                    clipped = clipped.intersect( userRoI.toPixelEnclosing(mipmapLevel, par) );
                }
                return clipped;
            }
        }
    }
    return ViewerGL::getImageRectangleDisplayed(imageRoDPixel, par, mipmapLevel);
}

void
ViewerPlusGL::fitImageToFormat()
{
    ViewerGL::fitImageToFormat();
    if (_vr->mode == eModeVR) {
        resetLook();
    }
}

void
ViewerPlusGL::updateColorPicker(int textureIndex,
                                int x,
                                int y)
{
    if (_vr->mode != eModeVR) {
        ViewerGL::updateColorPicker(textureIndex, x, y);
        return;
    }
    if ( (_imp->pickerState != ePickerStateInactive) || !_imp->viewerTab || !_imp->viewerTab->getGui() || _imp->viewerTab->getGui()->isGUIFrozen() ) {
        return;
    }
    const std::list<Histogram*>& histograms = _imp->viewerTab->getGui()->getHistograms();
    assert( qApp && qApp->thread() == QThread::currentThread() );
    if ( !displayingImage() ) {
        for (std::list<Histogram*>::const_iterator it = histograms.begin(); it != histograms.end(); ++it) {
            if ( (*it)->getViewerTextureInputDisplayed() == textureIndex ) {
                (*it)->hideViewerCursor();
            }
        }
        if ( _imp->infoViewer[textureIndex]->colorVisible() ) {
            _imp->infoViewer[textureIndex]->hideColorInfo();
        }
        if (textureIndex == 0) {
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
        return;
    }

    QPoint pos;
    if ( (x != std::numeric_limits<int>::max()) && (y != std::numeric_limits<int>::max()) ) {
        pos.setX(x);
        pos.setY(y);
    } else {
        pos = mapFromGlobal( QCursor::pos() );
    }

    QPointF imgPosCanonical;
    bool mapped = widgetToPanoCanonical(pos.x(), pos.y(), &imgPosCanonical);
    if (!mapped) {
        const RectD& rod = getRoD(textureIndex);
        imgPosCanonical = QPointF(rod.x1 - 1.e6, rod.y1 - 1.e6);
    }

    float r, g, b, a;
    bool linear = appPTR->getCurrentSettings()->getColorPickerLinear();
    bool picked = false;
    RectD rod = getRoD(textureIndex);
    RectD formatCanonical = getCanonicalFormat(textureIndex);
    unsigned int mmLevel = 0;
    if ( ( imgPosCanonical.x() >= rod.left() ) &&
         ( imgPosCanonical.x() < rod.right() ) &&
         ( imgPosCanonical.y() >= rod.bottom() ) &&
         ( imgPosCanonical.y() < rod.top() ) ) {
        if ( (pos.x() >= 0) && ( pos.x() < width() ) &&
             (pos.y() >= 0) && ( pos.y() < height() ) ) {
            bool clipping = isClippingImageToFormat();
            if ( !clipping ||
                 ( ( imgPosCanonical.x() >= formatCanonical.left() ) &&
                   ( imgPosCanonical.x() < formatCanonical.right() ) &&
                   ( imgPosCanonical.y() >= formatCanonical.bottom() ) &&
                   ( imgPosCanonical.y() < formatCanonical.top() ) ) ) {
                picked = getColorAt(imgPosCanonical.x(), imgPosCanonical.y(), linear, textureIndex, &r, &g, &b, &a, &mmLevel);
            }
        }
    }
    if (!picked) {
        _imp->infoViewer[textureIndex]->setColorValid(false);
        if (textureIndex == 0) {
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
    } else {
        _imp->infoViewer[textureIndex]->setColorApproximated(mmLevel > 0);
        _imp->infoViewer[textureIndex]->setColorValid(true);
        if ( !_imp->infoViewer[textureIndex]->colorVisible() ) {
            _imp->infoViewer[textureIndex]->showColorInfo();
        }
        _imp->infoViewer[textureIndex]->setColor(r, g, b, a);
        if (textureIndex == 0) {
            OfxRGBAColourD interactColor = { r, g, b, a };
            setParametricParamsPickerColor(interactColor, true, true);
        }
        std::vector<double> colorVec(4);
        colorVec[0] = r;
        colorVec[1] = g;
        colorVec[2] = b;
        colorVec[3] = a;
        for (std::list<Histogram*>::const_iterator it = histograms.begin(); it != histograms.end(); ++it) {
            if ( (*it)->getViewerTextureInputDisplayed() == textureIndex ) {
                (*it)->setViewerCursor(colorVec);
            }
        }
    }
}

bool
ViewerPlusGL::widgetToPanoCanonical(int x, int y, QPointF* out) const
{
    int texIndex = 0;
    if ( !(_imp->displayTextures[0].isVisible && _imp->displayTextures[0].texture) ) {
        if ( _imp->displayTextures[1].isVisible && _imp->displayTextures[1].texture ) {
            texIndex = 1;
        } else {
            return false;
        }
    }
    RectD pano = getRoD(texIndex);
    if (isClippingImageToFormat()) {
        pano.clipIfOverlaps(_imp->displayTextures[texIndex].format);
    }
    if ( pano.isNull() || (pano.width() <= 0.) || (pano.height() <= 0.) ) {
        return false;
    }
    double zoomLeft, zoomRight, zoomBottom, zoomTop;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        zoomLeft = _imp->zoomCtx.left();
        zoomRight = _imp->zoomCtx.right();
        zoomBottom = _imp->zoomCtx.bottom();
        zoomTop = _imp->zoomCtx.top();
    }
    if ( (zoomRight == zoomLeft) || (zoomTop == zoomBottom) || (height() < 1) || (width() < 1) ) {
        return false;
    }
    QPointF zoomPos = toZoomCoordinates( QPointF(x, y) );
    const double cx = ((zoomPos.x() - pano.x1) / pano.width()) * 2. - 1.;
    const double cy = ((zoomPos.y() - pano.y1) / pano.height()) * 2. - 1.;
    if ( (cx < -1.) || (cx > 1.) || (cy < -1.) || (cy > 1.) ) {
        return false;
    }
    const double dpr = devicePixelRatio();
    const double devW = (double)width() * dpr;
    const double devH = (double)height() * dpr;
    const double rectW = pano.width() / (zoomRight - zoomLeft) * devW;
    const double rectH = pano.height() / (zoomTop - zoomBottom) * devH;
    const double aspect = (rectH > 0.) ? (rectW / rectH) : 1.;
    const double tanHalfFov = std::tan(_vr->fovDeg * 0.5 * M_PI / 180.);
    double dx = cx * tanHalfFov * aspect;
    double dy = cy * tanHalfFov;
    double dz = -1.;
    double len = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (len > 0.) {
        dx /= len;
        dy /= len;
        dz /= len;
    }
    const double yaw = _vr->yawDeg * M_PI / 180.;
    const double cyaw = std::cos(yaw);
    const double syaw = std::sin(yaw);
    const double dx1 = cyaw * dx + syaw * dz;
    const double dz1 = -syaw * dx + cyaw * dz;
    const double pitch = _vr->pitchDeg * M_PI / 180.;
    const double cpitch = std::cos(pitch);
    const double spitch = std::sin(pitch);
    const double dy2 = cpitch * dy + spitch * dz1;
    const double dz2 = -spitch * dy + cpitch * dz1;
    const double lon = std::atan2(dx1, -dz2);
    double latArg = dy2;
    if (latArg < -1.) {
        latArg = -1.;
    } else if (latArg > 1.) {
        latArg = 1.;
    }
    const double lat = std::asin(latArg);
    const double u = 0.5 + lon / (2. * M_PI);
    const double v = 0.5 + lat / M_PI;
    double ex0, ex1, ey0, ey1;
    getStereoCrop(&ex0, &ex1, &ey0, &ey1);
    const double pu = ex0 + u * (ex1 - ex0);
    const double pv = ey0 + v * (ey1 - ey0);
    *out = QPointF(pano.x1 + pu * pano.width(), pano.y1 + pv * pano.height());
    return true;
}

bool
ViewerPlusGL::pickColorVR(double x, double y, bool /*pickInput*/)
{
    float r, g, b, a;
    QPointF imgPos;
    if ( !widgetToPanoCanonical((int)x, (int)y, &imgPos) ) {
        return false;
    }
    _imp->lastPickerPos = imgPos;
    const bool linear = appPTR->getCurrentSettings()->getColorPickerLinear();
    bool ret = false;
    for (int i = 0; i < 2; ++i) {
        unsigned int mmLevel = 0;
        bool picked = getColorAt(imgPos.x(), imgPos.y(), linear, i, &r, &g, &b, &a, &mmLevel);
        if (picked) {
            if (i == 0) {
                _imp->viewerTab->getGui()->setColorPickersColor(r, g, b, a);
            }
            _imp->infoViewer[i]->setColorApproximated(mmLevel > 0);
            _imp->infoViewer[i]->setColorValid(true);
            if ( !_imp->infoViewer[i]->colorVisible() ) {
                _imp->infoViewer[i]->showColorInfo();
            }
            _imp->infoViewer[i]->setColor(r, g, b, a);
            ret = true;
            OfxRGBAColourD interactColor = { r, g, b, a };
            setParametricParamsPickerColor(interactColor, true, true);
        } else {
            _imp->infoViewer[i]->setColorValid(false);
            setParametricParamsPickerColor(OfxRGBAColourD(), false, false);
        }
    }
    return ret;
}

void
ViewerPlusGL::mousePressEvent(QMouseEvent* e)
{
    if (_vr->mode != eModeVR) {
        ViewerGL::mousePressEvent(e);
        return;
    }
    if ( !_imp->viewerTab || !_imp->viewerTab->getGui() ) {
        return;
    }
    // Wipe handle interaction stays with the 2D implementation.
    if ( (e->button() == Qt::LeftButton) && _imp->overlay && isWipeHandleVisible() ) {
        QPointF zoomPos;
        double zoomScreenPixelWidth, zoomScreenPixelHeight;
        {
            QMutexLocker l(&_imp->zoomCtxMutex);
            zoomPos = _imp->zoomCtx.toZoomCoordinates( e->x(), e->y() );
            zoomScreenPixelWidth = _imp->zoomCtx.screenPixelWidth();
            zoomScreenPixelHeight = _imp->zoomCtx.screenPixelHeight();
        }
        if ( _imp->isNearbyWipeCenter(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
             _imp->isNearbyWipeMixHandle(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
             _imp->isNearbyWipeRotateBar(zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ) {
            _vr->wipeInteraction = true;
            ViewerGL::mousePressEvent(e);
            return;
        }
    }
    // Ctrl-click color picker shortcut: use the VR sphere inverse mapping.
    if ( isMouseShortcut(kShortcutGroupViewer, kShortcutIDMousePickColor, e->modifiers(), e->button()) &&
         displayingImage() ) {
        _imp->pickerState = ePickerStatePoint;
        if ( pickColorVR(e->x(), e->y(), false) ) {
            _imp->ms = eMouseStatePickingColor;
            update();
            return;
        }
    }
    // User ROI handles stay with the 2D implementation.
    if ( (e->button() == Qt::LeftButton) && !(e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) ) {
        RectD userRoI;
        bool userRoIEnabled;
        {
            QMutexLocker l(&_imp->userRoIMutex);
            userRoI = _imp->userRoI;
            userRoIEnabled = _imp->userRoIEnabled;
        }
        if (userRoIEnabled) {
            QPointF zoomPos;
            double zoomScreenPixelWidth, zoomScreenPixelHeight;
            {
                QMutexLocker l(&_imp->zoomCtxMutex);
                zoomPos = _imp->zoomCtx.toZoomCoordinates( e->x(), e->y() );
                zoomScreenPixelWidth = _imp->zoomCtx.screenPixelWidth();
                zoomScreenPixelHeight = _imp->zoomCtx.screenPixelHeight();
            }
            const bool nearRoi =
                isNearByUserRoIBottomEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoILeftEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoIRightEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoITopEdge(userRoI, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoI((userRoI.x1 + userRoI.x2) / 2., (userRoI.y1 + userRoI.y2) / 2.,
                                      zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoI(userRoI.x1, userRoI.y2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoI(userRoI.x2, userRoI.y2, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoI(userRoI.x1, userRoI.y1, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight) ||
                isNearByUserRoI(userRoI.x2, userRoI.y1, zoomPos, zoomScreenPixelWidth, zoomScreenPixelHeight);
            if (nearRoi) {
                ViewerGL::mousePressEvent(e);
                _vr->wipeInteraction = true;
                return;
            }
        }
    }
    // Any non-left button or modified click (pan, menu, ...) is handled by the
    // inherited 2D logic.
    if ( (e->button() != Qt::LeftButton) ||
         (e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier)) ) {
        ViewerGL::mousePressEvent(e);
        return;
    }
    _imp->viewerTab->onMousePressCalledInViewer();
    setFocus();
    _imp->lastMousePosition = e->pos();
    _vr->lookDragging = true;
    _vr->lastMouseX = e->x();
    _vr->lastMouseY = e->y();
}

void
ViewerPlusGL::mouseReleaseEvent(QMouseEvent* e)
{
    if (_vr->mode != eModeVR) {
        ViewerGL::mouseReleaseEvent(e);
        return;
    }
    if (_vr->wipeInteraction) {
        ViewerGL::mouseReleaseEvent(e);
        if (e->buttons() == Qt::NoButton) {
            _vr->wipeInteraction = false;
        }
        return;
    }
    if (e->button() == Qt::LeftButton) {
        _vr->lookDragging = false;
        _vr->lastMouseX = -1;
        _vr->lastMouseY = -1;
        if (_imp->ms == eMouseStatePickingColor) {
            _imp->ms = eMouseStateUndefined;
            update();
        }
    } else {
        ViewerGL::mouseReleaseEvent(e);
    }
}

void
ViewerPlusGL::mouseMoveEvent(QMouseEvent* e)
{
    if (_vr->mode != eModeVR) {
        ViewerGL::mouseMoveEvent(e);
        return;
    }
    if (_vr->wipeInteraction) {
        ViewerGL::mouseMoveEvent(e);
        return;
    }
    if ( _vr->lookDragging && (_vr->lastMouseX >= 0) && (_vr->lastMouseY >= 0) ) {
        const int dx = e->x() - _vr->lastMouseX;
        const int dy = e->y() - _vr->lastMouseY;
        _vr->lastMouseX = e->x();
        _vr->lastMouseY = e->y();
        const int base = (height() > 0) ? height() : 480;
        const double k = _vr->fovDeg / (double)std::max(240, base);
        setLook(_vr->yawDeg + dx * k, _vr->pitchDeg - dy * k, _vr->fovDeg);
    }
    _imp->lastMousePosition = e->pos();
    QPointF imgPos;
    if ( !widgetToPanoCanonical(e->x(), e->y(), &imgPos) ) {
        const RectD& rod = getRoD(0);
        imgPos = QPointF(rod.x1 - 1.e6, rod.y1 - 1.e6);
    }
    updateInfoWidgetColorPicker(imgPos, QPoint(e->x(), e->y()));
}

void
ViewerPlusGL::wheelEvent(QWheelEvent* e)
{
    if (_vr->mode != eModeVR) {
        ViewerGL::wheelEvent(e);
        return;
    }
    if ( e->modifiers() & (Qt::ControlModifier | Qt::AltModifier | Qt::MetaModifier) ) {
        ViewerGL::wheelEvent(e);
        return;
    }
    const double delta = e->angleDelta().y() / 120.0;
    if (std::fabs(delta) < 0.01) {
        return;
    }
    const double factor = std::pow(0.92, delta);
    setLook(_vr->yawDeg, _vr->pitchDeg, _vr->fovDeg * factor);
    e->accept();
}

void
ViewerPlusGL::buildVRShadersIfNeeded()
{
    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx) {
        return;
    }
    if (_vr->shaderCtx != ctx) {
        (void)_vr->shaderRGB.release();
        (void)_vr->shaderOCIO.release();
        _vr->shaderCtx = ctx;
        _vr->ocioBuilt = false;
        _vr->ocioShaderValid = false;
        _vr->lastBoundProgram = nullptr;
        _vr->usedOcio = false;
    }
    if (!_vr->shaderRGB) {
        _vr->shaderRGB.reset( new QOpenGLShaderProgram(ctx) );
        if ( !_vr->shaderRGB->addShaderFromSourceCode(QOpenGLShader::Vertex, vertRGB) ) {
            qDebug() << "ViewerPlusGL: VR RGB vertex shader failed:" << qPrintable( _vr->shaderRGB->log() );
        }
        std::string frag = std::string(kVRMathGLSL) + kVRRGBFragSrc;
        if ( !_vr->shaderRGB->addShaderFromSourceCode(QOpenGLShader::Fragment, frag.c_str()) ) {
            qDebug() << "ViewerPlusGL: VR RGB fragment shader failed:" << qPrintable( _vr->shaderRGB->log() );
        }
        if ( !_vr->shaderRGB->link() ) {
            qDebug() << "ViewerPlusGL: VR RGB link failed:" << qPrintable( _vr->shaderRGB->log() );
        }
    }
}

void
ViewerPlusGL::buildVROcioShaderIfNeeded()
{
    const std::string key = _imp->ocioDisplay + "|" + _imp->ocioView;
    if ( _vr->ocioBuilt && (key == _vr->ocioKey) && _vr->shaderOCIO && _vr->ocioShaderValid && !_imp->ocioShaderDirty ) {
        return;
    }
    _vr->ocioBuilt = true;
    _vr->ocioKey = key;
    _vr->ocioShaderValid = false;
    if (_vr->shaderOCIO) {
        _vr->shaderOCIO.reset();
    }
    if ( _imp->ocioDisplay.empty() || _imp->ocioView.empty() ) {
        return;
    }
    // Builds the 2D OCIO shader and the shared LUT textures (ocioLutTextures).
    if ( !_imp->buildOcioShaderIfNeeded() || !_imp->ocioShaderValid ) {
        return;
    }
    std::string shaderText;
    try {
        OCIO_VP::ConstConfigRcPtr config = OCIO_VP::GetCurrentConfig();
        if (!config) {
            return;
        }
        OCIO_VP::DisplayViewTransformRcPtr dvt = OCIO_VP::DisplayViewTransform::Create();
        dvt->setSrc(OCIO_VP::ROLE_SCENE_LINEAR);
        dvt->setDisplay( _imp->ocioDisplay.c_str() );
        dvt->setView( _imp->ocioView.c_str() );
        OCIO_VP::ConstProcessorRcPtr proc = config->getProcessor(dvt);
        OCIO_VP::ConstGPUProcessorRcPtr gpu = proc->getDefaultGPUProcessor();
        OCIO_VP::GpuShaderDescRcPtr desc = OCIO_VP::GpuShaderDesc::CreateShaderDesc();
        desc->setLanguage(OCIO_VP::GPU_LANGUAGE_GLSL_1_2);
        desc->setFunctionName("OCIODisplay");
        desc->setResourcePrefix("ocio_");
        gpu->extractGpuShaderInfo(desc);
        shaderText = desc->getShaderText();
    } catch (const std::exception& e) {
        qDebug() << "ViewerPlusGL: OCIO VR shader build failed:" << e.what();
        return;
    }
    std::string frag;
    frag += "uniform sampler2D Tex;\n";
    frag += "uniform float gain;\n";
    frag += "uniform float offset;\n";
    frag += "uniform float gamma;\n";
    frag += kVRMathGLSL;
    frag += shaderText;
    frag += kVROcioMain;

    QOpenGLContext* ctx = QOpenGLContext::currentContext();
    if (!ctx) {
        return;
    }
    _vr->shaderOCIO.reset( new QOpenGLShaderProgram(ctx) );
    bool ok = _vr->shaderOCIO->addShaderFromSourceCode(QOpenGLShader::Vertex, vertRGB);
    if (ok) {
        ok = _vr->shaderOCIO->addShaderFromSourceCode(QOpenGLShader::Fragment, frag.c_str());
        if (!ok) {
            qDebug() << "ViewerPlusGL: OCIO VR fragment shader failed:" << qPrintable( _vr->shaderOCIO->log() );
        }
    }
    if (ok) {
        ok = _vr->shaderOCIO->link();
        if (!ok) {
            qDebug() << "ViewerPlusGL: OCIO VR link failed:" << qPrintable( _vr->shaderOCIO->log() );
        }
    }
    if (!ok || !_vr->shaderOCIO->isLinked()) {
        _vr->shaderOCIO.reset();
        return;
    }
    _vr->ocioShaderValid = true;
}

void
ViewerPlusGL::activateVRShader(int textureIndex,
                               unsigned int mipmapLevel,
                               const RectD& geoRect,
                               double zoomLeft,
                               double zoomRight,
                               double zoomBottom,
                               double zoomTop)
{
    ViewerGL::Implementation& im = *_imp;
    TexturePtr tex = im.displayTextures[textureIndex].texture;
    if (!tex) {
        return;
    }
    buildVRShadersIfNeeded();
    if ( !_vr->shaderRGB ) {
        return;
    }

    const bool useShader = (getBitDepth() != eImageBitDepthByte);
    bool useOcio = useShader && !im.ocioDisplay.empty() && !im.ocioView.empty();
    if (useOcio) {
        buildVROcioShaderIfNeeded();
        useOcio = _vr->ocioShaderValid && _vr->shaderOCIO;
    }

    QOpenGLShaderProgram* prog = nullptr;
    bool boundOcio = false;

    if (useOcio) {
        prog = _vr->shaderOCIO.get();
        if ( !prog->bind() ) {
            qDebug() << "ViewerPlusGL: OCIO VR bind failed:" << qPrintable( prog->log() );
            return;
        }
        prog->setUniformValue("Tex", 0);
        prog->setUniformValue("gain", (float)im.displayTextures[textureIndex].gain);
        prog->setUniformValue("offset", (float)im.displayTextures[textureIndex].offset);
        prog->setUniformValue("gamma", (float)im.displayTextures[textureIndex].gamma);
        for (std::size_t k = 0; k < im.ocioLutTextures.size(); ++k) {
            const GLenum unit = GL_TEXTURE0 + 1 + (GLenum)k;
            glActiveTexture(unit);
            glBindTexture(im.ocioLutTextures[k].target, im.ocioLutTextures[k].texId);
            prog->setUniformValue(im.ocioLutTextures[k].samplerName.c_str(), (GLint)(1 + k));
        }
        glActiveTexture(GL_TEXTURE0);
        boundOcio = true;
    } else {
        prog = _vr->shaderRGB.get();
        if ( !prog->bind() ) {
            qDebug() << "ViewerPlusGL: RGB VR bind failed:" << qPrintable( prog->log() );
            return;
        }
        prog->setUniformValue("Tex", 0);
        prog->setUniformValue("gain", (float)im.displayTextures[textureIndex].gain);
        prog->setUniformValue("offset", (float)im.displayTextures[textureIndex].offset);
        prog->setUniformValue("lut", (GLint)im.displayingImageLut);
        prog->setUniformValue("gamma", (float)im.displayTextures[textureIndex].gamma);
        prog->setUniformValue("applyColor", useShader ? 1.0f : 0.0f);
    }

    // --- VR mapping uniforms ------------------------------------------------
    const double dpr = devicePixelRatio();
    const double devW = (double)width() * dpr;
    const double devH = (double)height() * dpr;
    const double zr = zoomRight - zoomLeft;
    const double zt = zoomTop - zoomBottom;
    float rectMinX = 0.f, rectMinY = 0.f, rectW = 1.f, rectH = 1.f;
    if ( (zr > 0.) && (zt > 0.) && (devW > 0.) && (devH > 0.) ) {
        rectMinX = (float)((geoRect.x1 - zoomLeft) / zr * devW);
        rectMinY = (float)((geoRect.y1 - zoomBottom) / zt * devH);
        rectW = (float)(geoRect.width() / zr * devW);
        rectH = (float)(geoRect.height() / zt * devH);
    }
    const float aspect = (rectH > 0.f) ? (rectW / rectH) : 1.f;
    const float tanHalfFov = (float)std::tan(_vr->fovDeg * 0.5 * M_PI / 180.);

    // Pano domain = the image rect clipped to format (the sphere's full 360).
    RectD pano = getRoD(textureIndex);
    if (isClippingImageToFormat()) {
        pano.clipIfOverlaps(im.displayTextures[textureIndex].format);
    }
    const double par = im.displayTextures[textureIndex].pixelAspectRatio;
    const TextureRect& texRect = tex->getTextureRect();
    const double texW = (double)texRect.width();
    const double texH = (double)texRect.height();
    double win0x = 0., win1x = 1., win0y = 0., win1y = 1.;
    double vis0x = 0., vis1x = 1., vis0y = 0., vis1y = 1.;
    if ( !pano.isNull() && (texW > 0.) && (texH > 0.) ) {
        const RectI panoPx = pano.toPixelEnclosing(mipmapLevel, par);
        if ( (panoPx.width() > 0) && (panoPx.height() > 0) ) {
            const double offx = (panoPx.x1 - texRect.x1) / texW;
            const double scalex = (double)panoPx.width() / texW;
            const double offy = (panoPx.y1 - texRect.y1) / texH;
            const double scaley = (double)panoPx.height() / texH;
            const double insetX = (texW > 1.) ? (0.5 / texW) : 0.;
            const double insetY = (texH > 1.) ? (0.5 / texH) : 0.;
            win0x = offx + insetX;
            win1x = offx + scalex - insetX;
            win0y = offy + insetY;
            win1y = offy + scaley - insetY;
            vis0x = clampD((texRect.x1 - panoPx.x1) / (double)panoPx.width(), 0., 1.);
            vis1x = clampD((texRect.x2 - panoPx.x1) / (double)panoPx.width(), 0., 1.);
            vis0y = clampD((texRect.y1 - panoPx.y1) / (double)panoPx.height(), 0., 1.);
            vis1y = clampD((texRect.y2 - panoPx.y1) / (double)panoPx.height(), 0., 1.);
            if (vis1x <= vis0x) {
                vis0x = 0.;
                vis1x = 1.;
            }
            if (vis1y <= vis0y) {
                vis0y = 0.;
                vis1y = 1.;
            }
        }
    }
    double ex0, ex1, ey0, ey1;
    getStereoCrop(&ex0, &ex1, &ey0, &ey1);

    prog->setUniformValue("vrRectMin", QVector2D(rectMinX, rectMinY));
    prog->setUniformValue("vrRectSize", QVector2D(rectW, rectH));
    prog->setUniformValue("vrTanHalfFov", tanHalfFov);
    prog->setUniformValue("vrAspect", aspect);
    prog->setUniformValue("vrYaw", (float)(_vr->yawDeg * M_PI / 180.));
    prog->setUniformValue("vrPitch", (float)(_vr->pitchDeg * M_PI / 180.));
    prog->setUniformValue("vrWin0", QVector2D((float)win0x, (float)win0y));
    prog->setUniformValue("vrWin1", QVector2D((float)win1x, (float)win1y));
    prog->setUniformValue("vrVis0", QVector2D((float)vis0x, (float)vis0y));
    prog->setUniformValue("vrVis1", QVector2D((float)vis1x, (float)vis1y));
    prog->setUniformValue("vrEye0", QVector2D((float)ex0, (float)ey0));
    prog->setUniformValue("vrEye1", QVector2D((float)ex1, (float)ey1));

    _vr->lastBoundProgram = prog;
    _vr->usedOcio = boundOcio;
}

void
ViewerPlusGL::unbindVRShader()
{
    if (_vr->usedOcio && _imp) {
        for (std::size_t k = 0; k < _imp->ocioLutTextures.size(); ++k) {
            glActiveTexture( GL_TEXTURE0 + 1 + (GLenum)k );
            glBindTexture(_imp->ocioLutTextures[k].target, 0);
        }
        glActiveTexture(GL_TEXTURE0);
    }
    if (_vr->lastBoundProgram) {
        _vr->lastBoundProgram->release();
        _vr->lastBoundProgram = nullptr;
    }
    _vr->usedOcio = false;
}

void
ViewerPlusGL::drawVRQuad(unsigned int mipmapLevel,
                         int textureIndex,
                         int polygonMode)
{
    ViewerGL::Implementation& im = *_imp;
    if ( !im.displayTextures[textureIndex].isVisible || !im.displayTextures[textureIndex].texture ) {
        return;
    }
    RectD geo = getRoD(textureIndex);
    if (isClippingImageToFormat()) {
        geo.clipIfOverlaps(im.displayTextures[textureIndex].format);
    }
    if ( geo.isNull() || (geo.width() <= 0.) || (geo.height() <= 0.) ) {
        return;
    }

    int mode = polygonMode; // 0 = whole, 1 = wipe left, 2 = wipe right
    QPolygonF polygonPoints;
    if (mode != 0) {
        const bool rightPlane = (mode == 2);
        ViewerGL::Implementation::WipePolygonEnum t = im.getWipePolygon(geo, rightPlane, &polygonPoints);
        if (t == ViewerGL::Implementation::eWipePolygonEmpty) {
            return;
        }
        if (t == ViewerGL::Implementation::eWipePolygonFull) {
            mode = 0;
        }
    }

    double zoomLeft, zoomRight, zoomBottom, zoomTop;
    {
        QMutexLocker l(&im.zoomCtxMutex);
        zoomLeft = im.zoomCtx.left();
        zoomRight = im.zoomCtx.right();
        zoomBottom = im.zoomCtx.bottom();
        zoomTop = im.zoomCtx.top();
    }
    if ( (zoomRight == zoomLeft) || (zoomTop == zoomBottom) ) {
        return;
    }

    GLint prevTex = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, &prevTex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, im.displayTextures[textureIndex].texture->getTexID());

    activateVRShader(textureIndex, mipmapLevel, geo, zoomLeft, zoomRight, zoomBottom, zoomTop);

    if (mode == 0) {
        glBegin(GL_QUADS);
        glVertex2d(geo.x1, geo.y1);
        glVertex2d(geo.x2, geo.y1);
        glVertex2d(geo.x2, geo.y2);
        glVertex2d(geo.x1, geo.y2);
        glEnd();
    } else {
        glBegin(GL_POLYGON);
        for (int i = 0; i < polygonPoints.size(); ++i) {
            glVertex2d(polygonPoints[i].x(), polygonPoints[i].y());
        }
        glEnd();
    }

    unbindVRShader();
    glBindTexture(GL_TEXTURE_2D, (GLuint)prevTex);
}

void
ViewerPlusGL::paintGL()
{
    if (_vr->mode != eModeVR) {
        ViewerGL::paintGL();
        return;
    }
    if ( !_imp->viewerTab || !_imp->viewerTab->getGui() ) {
        return;
    }
    glCheckError();

    {
        double screenPixelRatio = devicePixelRatio();
        if (screenPixelRatio != _imp->_screenPixelRatio) {
            _imp->_screenPixelRatio = screenPixelRatio;
            _imp->_textFont.reset(new QFont(appFont, appFontSize * screenPixelRatio));
        }
    }
    assert(_imp->_textFont);

    double zoomLeft, zoomRight, zoomBottom, zoomTop;
    {
        QMutexLocker l(&_imp->zoomCtxMutex);
        assert(0 < _imp->zoomCtx.factor() && _imp->zoomCtx.factor() <= 1024);
        zoomLeft = _imp->zoomCtx.left();
        zoomRight = _imp->zoomCtx.right();
        zoomBottom = _imp->zoomCtx.bottom();
        zoomTop = _imp->zoomCtx.top();
    }
    if ( (zoomLeft == zoomRight) || (zoomTop == zoomBottom) ) {
        clearColorBuffer( _imp->clearColor.redF(), _imp->clearColor.greenF(), _imp->clearColor.blueF(), _imp->clearColor.alphaF() );
        glCheckError();
        return;
    }

    glMatrixMode(GL_PROJECTION);
    glLoadIdentity();
    glOrtho(zoomLeft, zoomRight, zoomBottom, zoomTop, -1, 1);
    _imp->glShadow.setX( (zoomRight - zoomLeft) / width() );
    _imp->glShadow.setY( (zoomTop - zoomBottom) / height() );
    glMatrixMode(GL_MODELVIEW);
    glLoadIdentity();
    glCheckError();

    ViewerCompositingOperatorEnum compOperator = _imp->viewerTab->getCompositingOperator();

    int activeInputs[2];
    ViewerInstance* internalViewer = _imp->viewerTab->getInternalNode();
    if (!internalViewer) {
        return;
    }
    internalViewer->getActiveInputs(activeInputs[0], activeInputs[1]);
    bool drawTexture[2];
    drawTexture[0] = _imp->displayTextures[0].isVisible;
    drawTexture[1] = _imp->displayTextures[1].isVisible && compOperator != eViewerCompositingOperatorNone;
    if ( (activeInputs[0] == activeInputs[1]) &&
         (compOperator != eViewerCompositingOperatorWipeMinus) &&
         (compOperator != eViewerCompositingOperatorStackMinus) ) {
        drawTexture[1] = false;
    }

    double wipeMix;
    {
        QMutexLocker l(&_imp->wipeControlsMutex);
        wipeMix = _imp->mixAmount;
    }

    const bool stack = (compOperator == eViewerCompositingOperatorStackUnder ||
                        compOperator == eViewerCompositingOperatorStackOver ||
                        compOperator == eViewerCompositingOperatorStackMinus ||
                        compOperator == eViewerCompositingOperatorStackOnionSkin ||
                        false);

    GLuint savedTexture = 0;
    glGetIntegerv(GL_TEXTURE_BINDING_2D, (GLint*)&savedTexture);
    {
        GLProtectAttrib a(GL_COLOR_BUFFER_BIT | GL_ENABLE_BIT | GL_CURRENT_BIT);

        clearColorBuffer( _imp->clearColor.redF(), _imp->clearColor.greenF(), _imp->clearColor.blueF(), _imp->clearColor.alphaF() );
        glCheckErrorIgnoreOSXBug();

        glEnable(GL_TEXTURE_2D);
        glColor4d(1., 1., 1., 1.);
        glBlendColor(1, 1, 1, wipeMix);

        bool checkerboard = _imp->viewerTab->isCheckerboardEnabled();
        if (checkerboard) {
            RectD canonicalFormat = _imp->displayTextures[0].format;
            if ( !canonicalFormat.isNull() ) {
                if (compOperator == eViewerCompositingOperatorNone) {
                    _imp->drawCheckerboardTexture(canonicalFormat);
                } else if ( operatorIsWipe(compOperator) ) {
                    QPolygonF polygonPoints;
                    ViewerGL::Implementation::WipePolygonEnum t = _imp->getWipePolygon(canonicalFormat,
                                                                                       false,
                                                                                       &polygonPoints);
                    if (t == ViewerGL::Implementation::eWipePolygonFull) {
                        _imp->drawCheckerboardTexture(canonicalFormat);
                    } else if (t == ViewerGL::Implementation::eWipePolygonPartial) {
                        _imp->drawCheckerboardTexture(polygonPoints);
                    }
                }
            }
        }

        ImagePremultiplicationEnum premultA = _imp->displayTextures[0].premult;

        // Polygon mode: 0 = whole, 1 = wipe left, 2 = wipe right.
        switch (compOperator) {
        case eViewerCompositingOperatorNone: {
            if (drawTexture[0]) {
                VrBlendSetter b(checkerboard ? premultA : eImagePremultiplicationOpaque);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, 0);
            }
            break;
        }
        case eViewerCompositingOperatorWipeUnder:
        case eViewerCompositingOperatorStackUnder: {
            if (drawTexture[0] && !stack) {
                VrBlendSetter b(checkerboard ? premultA : eImagePremultiplicationOpaque);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, 1);
            }
            if (drawTexture[0]) {
                VrBlendSetter b(premultA);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, stack ? 0 : 2);
            }
            if (drawTexture[1]) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
                drawVRQuad(_imp->displayTextures[1].mipmapLevel, 1, stack ? 0 : 2);
                glDisable(GL_BLEND);
            }
            break;
        }
        case eViewerCompositingOperatorWipeOver:
        case eViewerCompositingOperatorStackOver: {
            if (drawTexture[0] && !stack) {
                VrBlendSetter b(checkerboard ? premultA : eImagePremultiplicationOpaque);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, 1);
            }
            if (drawTexture[1]) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
                drawVRQuad(_imp->displayTextures[1].mipmapLevel, 1, stack ? 0 : 2);
                glDisable(GL_BLEND);
            }
            if (drawTexture[0]) {
                VrBlendSetter b(premultA);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, stack ? 0 : 2);
            }
            break;
        }
        case eViewerCompositingOperatorWipeMinus:
        case eViewerCompositingOperatorStackMinus: {
            if (drawTexture[0] && !stack) {
                VrBlendSetter b(checkerboard ? premultA : eImagePremultiplicationOpaque);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, 1);
            }
            if (drawTexture[0]) {
                VrBlendSetter b(premultA);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, stack ? 0 : 2);
            }
            if (drawTexture[1]) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE);
                glBlendEquation(GL_FUNC_REVERSE_SUBTRACT);
                drawVRQuad(_imp->displayTextures[1].mipmapLevel, 1, stack ? 0 : 2);
                glDisable(GL_BLEND);
                glBlendEquation(GL_FUNC_ADD);
            }
            break;
        }
        case eViewerCompositingOperatorWipeOnionSkin:
        case eViewerCompositingOperatorStackOnionSkin: {
            if (drawTexture[0] && !stack) {
                VrBlendSetter b(checkerboard ? premultA : eImagePremultiplicationOpaque);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, 1);
            }
            if (drawTexture[0]) {
                VrBlendSetter b(premultA);
                drawVRQuad(_imp->displayTextures[0].mipmapLevel, 0, stack ? 0 : 2);
            }
            if (drawTexture[1]) {
                glEnable(GL_BLEND);
                glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE);
                drawVRQuad(_imp->displayTextures[1].mipmapLevel, 1, stack ? 0 : 2);
                glDisable(GL_BLEND);
            }
            break;
        }
        } // switch
    } // GLProtectAttrib

    glBindTexture(GL_TEXTURE_2D, savedTexture);
    glCheckError();

    if (_imp->overlay) {
        drawOverlay(getCurrentMipmapLevel());
    } else {
        const QFont& f = font();
        QFontMetrics fm(f);
        QPointF pos;
        {
            QMutexLocker k(&_imp->zoomCtxMutex);
            pos = _imp->zoomCtx.toZoomCoordinates( 10, height() - fm.height() );
        }
        renderText(pos.x(), pos.y(), tr("Overlays off"), QColor(200, 0, 0), f);
    }
    if (_imp->ms == eMouseStateSelecting) {
        _imp->drawSelectionRectangle();
    }
    glCheckErrorAssert();
}

NATRON_NAMESPACE_EXIT
