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

#ifndef NATRON_ENGINE_CAMERAPROVIDER_H
#define NATRON_ENGINE_CAMERAPROVIDER_H

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

/**
 * @brief Panoramic (VR) camera parameters, mirroring Cycles/Blender's panoramic
 * camera sockets. Only used when `enabled` is true (Camera3D projectionType
 * "panoramic"). Angles are in radians; central-cylindrical V range is the raw
 * Cycles range (-1..1 by default).
 */
struct CameraPanorama
{
    enum Type {
        eTypeEquirectangular = 0,
        eTypeEquiangularCubemap = 1,
        eTypeMirrorball = 2,
        eTypeFisheyeEquidistant = 3,
        eTypeFisheyeEquisolid = 4,
        eTypeFisheyeLensPolynomial = 5,
        eTypeCentralCylindrical = 6
    };

    bool enabled = false;
    int type = eTypeEquirectangular;
    double fov = M_PI;              // fisheye FOV (radians)
    double lens = 10.5;             // fisheye lens (mm)
    double latitudeMin = -M_PI / 2.0;
    double latitudeMax = M_PI / 2.0;
    double longitudeMin = -M_PI;
    double longitudeMax = M_PI;
    double polyK[5] = { 0.0, 0.0, 0.0, 0.0, 0.0 }; // k0 = bias
    double cylUMin = -M_PI;
    double cylUMax = M_PI;
    double cylVMin = -1.0;
    double cylVMax = 1.0;
    // Central cylindrical radius: Cycles gets V range = V / radius (Blender's
    // central_cylindrical_radius, default 1.0).
    double cylRadius = 1.0;

    // Spherical stereo (Cycles panoramic stereo). stereoEye: 0 none, 1 left,
    // 2 right (Cycles Camera::STEREO_NONE/STEREO_LEFT/STEREO_RIGHT).
    int stereoEye = 0;
    double interocular = 0.065;          // eye separation (scene units)
    double convergence = 1.95;           // convergence distance = 30 * 0.065
    // Convergence mode: 0 off-axis (converge at `convergence`), 1 parallel
    // (Cycles convergence_distance = FLT_MAX, no convergence).
    int convergenceMode = 0;
    bool poleMerge = false;
    double poleMergeFrom = M_PI / 3.0;          // 60 deg
    double poleMergeTo = 5.0 * M_PI / 12.0;     // 75 deg
};

/**
 * @brief Interface for any node that can provide camera data.
 *
 * Implemented by Camera3DNode and ReadAlembicCamera.
 * Used by ScanlineRender, Project3D, etc. to get camera matrices
 * from their cam input without caring which type of camera node is connected.
 */
class CameraProvider
{
public:
    virtual ~CameraProvider() {}

    virtual void getCameraPosition(double time,
                                   double& tx, double& ty, double& tz,
                                   double& rx, double& ry, double& rz) const = 0;

    virtual double getCameraFocalLength(double time) const = 0;
    virtual double getCameraHAperture(double time) const = 0;
    virtual double getCameraVAperture(double time) const { (void)time; return 18.672; }
    virtual double getCameraNear(double time) const { (void)time; return 0.1; }
    virtual double getCameraFar(double time) const { (void)time; return 10000.0; }

    // Lens shift, normalized to the horizontal/vertical aperture (Blender's
    // shift_x/shift_y, USD apertureOffset/aperture). 0 = centred.
    virtual double getCameraLensShiftX(double /*time*/) const { return 0.0; }
    virtual double getCameraLensShiftY(double /*time*/) const { return 0.0; }
    // 0 = independent H/V apertures (Natron default), 1 = horizontal sensor
    // fit (V derived from project aspect), 2 = vertical fit.
    virtual int getCameraSensorFit(double /*time*/) const { return 0; }

    // Depth of Field
    virtual bool getCameraDOFEnabled(double /*time*/) const { return false; }
    virtual double getCameraFStop(double /*time*/) const { return 2.8; }
    virtual double getCameraFocusDistance(double /*time*/) const { return 10.0; }
    virtual int getCameraBokehBlades(double /*time*/) const { return 0; }
    virtual double getCameraBladeRotation(double /*time*/) const { return 0.0; }

    // Panoramic (VR) projection. Default: disabled (perspective).
    virtual CameraPanorama getCameraPanorama(double /*time*/) const { return CameraPanorama(); }
};

#endif // NATRON_ENGINE_CAMERAPROVIDER_H
