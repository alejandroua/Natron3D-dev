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

#ifndef NATRON_ENGINE_DEV_LIVELINK_LIVELINKSOURCE_H
#define NATRON_ENGINE_DEV_LIVELINK_LIVELINKSOURCE_H

// ***** BEGIN PYTHON BLOCK *****
#include <Python.h>
// ***** END PYTHON BLOCK *****

#include "../../../Global/Macros.h"

#include "../../EffectInstance.h"
#include "../../ViewIdx.h"

#include "LiveLinkIPC.h"

#include <atomic>
#include <chrono>
#include <cstdio>
#include <memory>
#include <mutex>
#include <thread>

#include "../../EngineFwd.h"

class QJsonObject;   // QtCore (control-channel message type), defined in the .cpp

NATRON_NAMESPACE_ENTER

#define PLUGINID_NATRON_LIVELINKSOURCE "fr.inria.built-in.LiveLinkSource"

struct LiveLinkSourcePrivate;

/**
 * @brief Live image source fed by the Blender LiveLink bridge.
 *
 * Pulls the newest viewport frame of a running Blender instance through a
 * shared-memory ring (see LiveLinkIPC) and outputs it as a float RGBA image.
 * Zero inputs — this is a source/generator node.
 *
 * The stream is display-referred (Blender's viewport color management is baked
 * in); the node decodes the sRGB device encoding into scene-linear floats so
 * the viewer round-trips to exactly what Blender showed.
 */
class LiveLinkSource
    : public EffectInstance
{
    Q_OBJECT

public:

    static EffectInstance* BuildEffect(NodePtr n) { return new LiveLinkSource(n); }

    LiveLinkSource(NodePtr node);
    virtual ~LiveLinkSource();

    virtual int getMajorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 1; }
    virtual int getMinorVersion() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 0; }
    virtual int getNInputs() const OVERRIDE FINAL WARN_UNUSED_RETURN { return 0; }
    virtual bool getCanTransform() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual bool isInputOptional(int /*inputNb*/) const OVERRIDE FINAL WARN_UNUSED_RETURN { return true; }

    virtual std::string getPluginID() const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return PLUGINID_NATRON_LIVELINKSOURCE; }

    virtual std::string getPluginLabel() const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return "LiveLinkSource"; }

    virtual std::string getPluginDescription() const OVERRIDE FINAL WARN_UNUSED_RETURN;

    virtual void getPluginGrouping(std::list<std::string>* grouping) const OVERRIDE FINAL
    { grouping->push_back("Other"); }

    virtual void addAcceptedComponents(int /*inputNb*/, std::list<ImagePlaneDesc>* comps) OVERRIDE FINAL
    {
        // Source node: RGBA is produced regardless of inputNb (-1 selects the
        // output plane declaration, which drives the render allocation).
        comps->push_back(ImagePlaneDesc::getRGBAComponents());
    }

    virtual void addSupportedBitDepth(std::list<ImageBitDepthEnum>* depths) const OVERRIDE FINAL
    {
        depths->push_back(eImageBitDepthFloat);
    }

    virtual RenderSafetyEnum renderThreadSafety() const OVERRIDE FINAL WARN_UNUSED_RETURN
    { return eRenderSafetyInstanceSafe; }

    virtual bool supportsTiles() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual bool supportsMultiResolution() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }

    /**
     * @brief A live stream is never cacheable: every frame is different by
     * definition, and the stream ring is the single source of truth.
     * Also avoids routing the output through the cached-image bitmap/trimap
     * machinery, which a source that changes underneath the cache cannot
     * meaningfully participate in.
     */
    virtual bool shouldCacheOutput(bool /*isFrameVaryingOrAnimated*/, double /*time*/, ViewIdx /*view*/, int /*visitsCount*/) const OVERRIDE FINAL WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool getCreateChannelSelectorKnob() const OVERRIDE FINAL WARN_UNUSED_RETURN { return false; }
    virtual bool isHostChannelSelectorSupported(bool*, bool*, bool*, bool*) const OVERRIDE WARN_UNUSED_RETURN
    {
        return false;
    }

    virtual bool knobChanged(KnobI* k, ValueChangedReasonEnum reason, ViewSpec view, double time, bool originatedFromMainThread) OVERRIDE FINAL;

private:

    virtual void initializeKnobs() OVERRIDE FINAL;
    virtual StatusEnum getPreferredMetadata(NodeMetadata& metadata) OVERRIDE FINAL;
    virtual StatusEnum getRegionOfDefinition(U64 hash, double time, const RenderScale& scale, ViewIdx view, RectD* rod) OVERRIDE FINAL WARN_UNUSED_RETURN;
    virtual StatusEnum render(const RenderActionArgs& args) OVERRIDE WARN_UNUSED_RETURN;

    // main-thread helpers (called from knobChanged / onNodeCreated)
    void scanSessions();
    bool attachSession(const NatronLiveLink::SessionInfo& session);
    void detachSession();
    void refreshNow();
    void updateStatusKnob();

    // M2: auto-refresh pipeline (runs on the main thread via queued posts)
    void refreshFromStream();
    void refreshNowInternal();
    void updateEffectiveRod();

    // M2: project adaptation (explicit user clicks only)
    void adaptProjectToStream(bool formatOnly);

    // M2: control channel (JSON-lines over localhost TCP; the node is the
    // server, the Blender addon is the client)
    void startControlServer();
    void stopControlServer();
    void onNewControlConnection();
    void onControlSocketReadyRead();
    void onControlClientDisconnected();
    void handleControlLine(const QByteArray& line);
    void sendControlMessage(const QJsonObject& msg);
    void sendSeekToClients(int frame);
    void applyIncomingFrame(int frame);

    std::unique_ptr<LiveLinkSourcePrivate> _imp;
};

NATRON_NAMESPACE_EXIT

#endif // NATRON_ENGINE_DEV_LIVELINK_LIVELINKSOURCE_H
