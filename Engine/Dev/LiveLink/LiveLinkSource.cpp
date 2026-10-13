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

#include "LiveLinkSource.h"

#include "../../AppManager.h"
#include "../../AppInstance.h"
#include "../../Image.h"
#include "../../KnobTypes.h"
#include "../../Node.h"
#include "../../NodeMetadata.h"

#include <cstdarg>
#include <cstdio>

NATRON_NAMESPACE_ENTER

using namespace NatronLiveLink;

// stderr logging (fprintf, not qDebug: Qt logging goes to the debugger channel
// on Windows GUI apps, while test runs need it in redirected stderr).
// Temporary M1 diagnostics.
static void
llLog(const char* fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    std::fprintf(stderr, "[LiveLink] ");
    std::vfprintf(stderr, fmt, ap);
    std::fprintf(stderr, "\n");
    std::fflush(stderr);
    va_end(ap);
}

struct LiveLinkSourcePrivate
{
    // knobs
    KnobChoiceWPtr sessionChoice;
    KnobButtonWPtr refreshSessionsBtn;
    KnobButtonWPtr connectBtn;
    KnobButtonWPtr disconnectBtn;
    KnobBoolWPtr autoConnect;
    KnobChoiceWPtr formatChoice;
    KnobButtonWPtr refreshNowBtn;
    KnobStringWPtr statusStr;

    // stream state
    ShmRing shm;
    std::shared_ptr<const StreamFrame> latest;      // published snapshot (mutex-guarded)
    std::mutex frameMutex;                          // guards latest / streamDims
    std::uint64_t lastSeq = 0;
    StreamHeaderInfo streamDims;                    // last known header (for RoD/metadata)
    bool haveDims = false;
    std::string sessionId;

    // worker thread
    std::thread worker;
    std::atomic<bool> workerRunning{false};

    // session cache for the choice knob
    std::vector<SessionInfo> sessions;
};

LiveLinkSource::LiveLinkSource(NodePtr node)
    : EffectInstance(node)
    , _imp(new LiveLinkSourcePrivate())
{
    setSupportsRenderScaleMaybe(eSupportsNo);
}

LiveLinkSource::~LiveLinkSource()
{
    llLog("destructor");
    detachSession();
}

std::string
LiveLinkSource::getPluginDescription() const
{
    return tr("Live image source fed by the Blender LiveLink bridge.\n\n"
              "Receives the Blender 3D viewport in near-realtime through a shared-memory "
              "ring while you scrub or model in Blender. The image is display-referred "
              "(Blender's viewport color management is baked in).\n\n"
              "Run the 'Natron LiveLink' addon in Blender and connect — or enable "
              "auto-connect and it pairs with the first available sender.").toStdString();
}

void
LiveLinkSource::initializeKnobs()
{
    KnobPagePtr page = AppManager::createKnob<KnobPage>(this, tr("Live Link"));

    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Session"));
        k->setName("session");
        k->setHintToolTip(tr("Available Blender LiveLink senders (from the session registry). "
                             "Refreshed by the button next to it."));
        page->addKnob(k);
        _imp->sessionChoice = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Refresh Sessions"));
        k->setName("refreshSessions");
        k->setHintToolTip(tr("Re-scan the LiveLink session registry (~/.Natron/livelink/sessions.json)."));
        page->addKnob(k);
        _imp->refreshSessionsBtn = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Connect"));
        k->setName("connect");
        k->setHintToolTip(tr("Attach to the selected session's shared-memory stream."));
        page->addKnob(k);
        _imp->connectBtn = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Disconnect"));
        k->setName("disconnect");
        k->setHintToolTip(tr("Detach from the stream."));
        page->addKnob(k);
        _imp->disconnectBtn = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Auto-connect"));
        k->setName("autoConnect");
        k->setDefaultValue(true);
        k->setHintToolTip(tr("Automatically pair with the first available sender session "
                             "when this node is created."));
        page->addKnob(k);
        _imp->autoConnect = k;
    }
    {
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Stream Format"));
        k->setName("streamFormat");
        std::vector<ChoiceOption> opts;
        opts.push_back(ChoiceOption("Auto", "Auto (follow stream)", ""));
        opts.push_back(ChoiceOption("RGBA8", "RGBA 8-bit", ""));
        opts.push_back(ChoiceOption("RGBA16", "RGBA 16-bit", ""));
        opts.push_back(ChoiceOption("RGBA16F", "RGBA 16-bit float", ""));
        opts.push_back(ChoiceOption("RGBA32F", "RGBA 32-bit float", ""));
        k->populateChoices(opts);
        k->setDefaultValue(0);
        k->setHintToolTip(tr("In Auto mode the node decodes whatever format the sender "
                             "publishes. The other entries are filters for M2+; M1 always "
                             "follows the stream."));
        page->addKnob(k);
        _imp->formatChoice = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Refresh Now"));
        k->setName("refreshNow");
        k->setHintToolTip(tr("Force the viewer to re-pull the latest streamed frame."));
        page->addKnob(k);
        _imp->refreshNowBtn = k;
    }
    {
        KnobStringPtr k = AppManager::createKnob<KnobString>(this, tr("Status"));
        k->setName("status");
        k->setAsLabel();
        k->setEvaluateOnChange(false);
        page->addKnob(k);
        _imp->statusStr = k;
    }

    scanSessions();

    // auto-connect at creation time
    KnobBoolPtr ac = _imp->autoConnect.lock();
    if (ac && ac->getValue() && !_imp->sessions.empty()) {
        attachSession(_imp->sessions.front());
    } else {
        updateStatusKnob();
    }
}

void
LiveLinkSource::scanSessions()
{
    std::string err;
    _imp->sessions.clear();
    readSessionRegistry(&_imp->sessions, /*maxAgeMs*/ 5000, &err);

    KnobChoicePtr ck = _imp->sessionChoice.lock();
    if (ck) {
        std::vector<ChoiceOption> opts;
        opts.push_back(ChoiceOption("none", "(no session)", "No LiveLink sender available"));
        for (const SessionInfo& si : _imp->sessions) {
            std::string label = si.senderScene.empty() ? si.sessionId : si.senderScene;
            if (!si.senderEngine.empty()) {
                label += " [" + si.senderEngine + "]";
            }
            std::string tip = "session " + si.sessionId + "  ·  " + si.shmName +
                              "  ·  heartbeat " + std::to_string(si.lastHeartbeatMs) + "ms ago";
            opts.push_back(ChoiceOption(si.sessionId, label, tip));
        }
        ck->populateChoices(opts);
    }
    updateStatusKnob();
}

bool
LiveLinkSource::attachSession(const SessionInfo& session)
{
    llLog("attachSession: %s shm %s", session.sessionId.c_str(), session.shmName.c_str());
    detachSession();
    if (!_imp->shm.attach(session.shmName)) {
        llLog("shm attach FAILED: %s", session.shmName.c_str());
        updateStatusKnob();
        return false;
    }
    _imp->sessionId = session.sessionId;
    _imp->lastSeq = _imp->shm.seq(); // don't replay history; only stream new frames
    _imp->workerRunning = true;
    LiveLinkSourcePrivate* p = _imp.get();
    _imp->worker = std::thread([p] {
        llLog("worker thread started");
        U64 frames = 0;
        while (p->workerRunning.load(std::memory_order_relaxed)) {
            std::shared_ptr<StreamFrame> frame(new StreamFrame());
            std::uint64_t newSeq = p->lastSeq;
            if (p->shm.fetchLatest(p->lastSeq, &frame->pixels, &frame->info, &newSeq) && frame->info.width > 0) {
                p->lastSeq = newSeq;
                {
                    std::lock_guard<std::mutex> l(p->frameMutex);
                    p->latest = frame;
                    p->streamDims = frame->info;
                    p->haveDims = true;
                }
                ++frames;
                if (frames == 1 || (frames % 48 == 0)) {
                    llLog("frames: %llu seq: %llu", (unsigned long long)frames, (unsigned long long)newSeq);
                }
                // M2: post a throttled main-thread refresh here
            } else {
                std::this_thread::sleep_for(std::chrono::milliseconds(2));
            }
        }
        llLog("worker thread exiting after %llu frames", (unsigned long long)frames);
    });
    updateStatusKnob();
    return true;
}

void
LiveLinkSource::detachSession()
{
    if (_imp->workerRunning.load()) {
        llLog("detachSession: stopping worker");
        _imp->workerRunning.store(false);
        if (_imp->worker.joinable()) {
            _imp->worker.join();
        }
    }
    _imp->shm.detach();
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        _imp->latest.reset();
    }
    _imp->haveDims = false;
    _imp->sessionId.clear();
    updateStatusKnob();
}

void
LiveLinkSource::refreshNow()
{
    // same recipe as CyclesRender's Refresh Passes: re-publish metadata and
    // force every viewer to re-pull at the current frame
    refreshMetadata_public(true);
    clearPersistentMessage(false);
    AppInstancePtr app = getApp();
    if (app) {
        app->renderAllViewers(true);
    }
    updateStatusKnob();
}

void
LiveLinkSource::updateStatusKnob()
{
    KnobStringPtr sk = _imp->statusStr.lock();
    if (!sk) {
        return;
    }
    std::string txt;
    if (_imp->shm.isOpen()) {
        StreamHeaderInfo info;
        if (_imp->shm.peekHeader(&info) && info.width > 0) {
            char buf[256];
            std::snprintf(buf, sizeof(buf), "Connected: %ux%u %s · %u/%u fps · Blender frame %u · seq %llu",
                          info.width, info.height, formatName(info.format),
                          info.fpsNum, info.fpsDen, info.blenderFrame,
                          (unsigned long long)info.seq);
            txt = buf;
        } else {
            txt = "Connected, waiting for sender pixels…";
        }
        if (!_imp->sessionId.empty()) {
            txt += " · session " + _imp->sessionId;
        }
    } else {
        txt = _imp->sessions.empty() ? std::string("Not connected — no sender sessions found")
                                     : std::string("Not connected — pick a session and press Connect");
    }
    sk->setValue(txt);
}

bool
LiveLinkSource::knobChanged(KnobI* k, ValueChangedReasonEnum /*reason*/, ViewSpec /*view*/, double /*time*/, bool /*originatedFromMainThread*/)
{
    if (_imp->refreshSessionsBtn.lock().get() == k) {
        scanSessions();
        return false;
    }
    if (_imp->connectBtn.lock().get() == k) {
        KnobChoicePtr ck = _imp->sessionChoice.lock();
        if (ck) {
            int idx = ck->getValue();
            if (idx >= 1 && idx <= (int)_imp->sessions.size()) {
                attachSession(_imp->sessions[idx - 1]);
            }
        }
        return false;
    }
    if (_imp->disconnectBtn.lock().get() == k) {
        detachSession();
        return false;
    }
    if (_imp->refreshNowBtn.lock().get() == k) {
        refreshNow();
        return true;
    }
    return false;
}

StatusEnum
LiveLinkSource::getPreferredMetadata(NodeMetadata& metadata)
{
    // Every frame is different by definition — force a fresh ImageKey per frame
    // so scrubbing never serves a stale cache entry.
    metadata.setIsFrameVarying(true);

    // Output description (mirrors FastVolumeRender::getPreferredMetadata):
    // without nComps the engine allocates our output image with zero
    // components -> an unallocated buffer -> pixelAt() NULL.
    metadata.setNComps(-1, 4);                      // RGBA
    metadata.setBitDepth(-1, eImageBitDepthFloat);

    int w = 1920, h = 1080;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        if (_imp->haveDims && _imp->streamDims.width > 0) {
            w = (int)_imp->streamDims.width;
            h = (int)_imp->streamDims.height;
        }
    }
    RectI fmt;
    fmt.x1 = 0;
    fmt.y1 = 0;
    fmt.x2 = std::max(1, w);
    fmt.y2 = std::max(1, h);
    metadata.setOutputFormat(fmt);

    return eStatusOK;
}

StatusEnum
LiveLinkSource::getRegionOfDefinition(U64 /*hash*/, double /*time*/, const RenderScale& /*scale*/,
                                      ViewIdx /*view*/, RectD* rod)
{
    int w = 1920, h = 1080;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        if (_imp->haveDims && _imp->streamDims.width > 0) {
            w = (int)_imp->streamDims.width;
            h = (int)_imp->streamDims.height;
        }
    }
    rod->x1 = 0;
    rod->y1 = 0;
    rod->x2 = std::max(1, w);
    rod->y2 = std::max(1, h);
    return eStatusOK;
}

// ---- pixel conversion helpers ----

// The stream is display-referred with the sRGB device encoding baked in
// (Blender applied its view transform, then encoded for the display). We undo
// only the device encoding so the viewer re-encodes to the identical display
// result (the view-transform "look" stays in the data).
static float
srgbToLinearU8(std::uint8_t v)
{
    static const float* lut = [] {
        static float table[256];
        for (int i = 0; i < 256; ++i) {
            double c = i / 255.0;
            table[i] = (float)(c <= 0.04045 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4));
        }
        return table;
    }();
    return lut[v];
}

static float
srgbToLinearFloat(float c)
{
    if (c <= 0.f) {
        return 0.f;
    }
    if (c >= 1.f) {
        return 1.f;
    }
    return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
}

static float
halfToFloat(std::uint16_t h)
{
    // IEEE 754 half -> float
    std::uint32_t sign = (h & 0x8000u) << 16;
    std::uint32_t exp = (h & 0x7C00u) >> 10;
    std::uint32_t man = h & 0x03FFu;
    std::uint32_t bits;
    if (exp == 0) {
        bits = sign; // zero / subnormal (subnormals rare in renders; fold to 0)
    } else if (exp == 31) {
        bits = sign | 0x7F800000u | (man << 13); // inf / nan
    } else {
        bits = sign | ((exp - 15 + 127) << 23) | (man << 13);
    }
    float out;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

template <typename CONVERT>
static void
writeFrameToImage(const StreamFrame& frame, const ImagePtr& img, CONVERT convert, const char* tag)
{
    // NB: bounds MUST be captured before taking the write lock: Image::getBounds()
    // takes a read lock on the same _entryLock, and a QReadWriteLock(Recursive)
    // does not allow read-after-write in the same thread (it deadlocks — Qt docs).
    // Same ordering as CyclesRender (getBounds() before WriteAccess).
    const RectI bounds = img->getBounds();
    Image::WriteAccess wa(img.get());
    const std::uint32_t sw = frame.info.width;
    const std::uint32_t sh = frame.info.height;
    const std::uint32_t bpp = frame.info.bytesPerPixel;
    const unsigned char* src = frame.pixels.data();
    for (int y = bounds.y1; y < bounds.y2; ++y) {
        // stream rows are bottom-up like Natron images: row index rises upward
        double fy = (double)(y - bounds.y1) * (double)sh / (double)(bounds.y2 - bounds.y1);
        std::uint32_t sy = (std::uint32_t)std::min((double)sh - 1.0, std::max(0.0, fy));
        const unsigned char* srcRow = src + (std::size_t)sy * sw * bpp;
        for (int x = bounds.x1; x < bounds.x2; ++x) {
            double fx = (double)(x - bounds.x1) * (double)sw / (double)(bounds.x2 - bounds.x1);
            std::uint32_t sx = (std::uint32_t)std::min((double)sw - 1.0, std::max(0.0, fx));
            float* dst = (float*)wa.pixelAt(x, y);
            if (!dst) {
                llLog("%s: pixelAt(%d,%d) returned NULL!", tag, x, y);
                return;
            }
            convert(srcRow + (std::size_t)sx * bpp, dst);
        }
    }
    // one compact evidence line per decoded frame: first pixel after the fill
    const float* p0 = (const float*)wa.pixelAt(bounds.x1, bounds.y1);
    if (p0) {
        llLog("%s: decoded %ux%u -> first px %g %g %g %g",
              tag, bounds.width(), bounds.height(), p0[0], p0[1], p0[2], p0[3]);
    }
}

StatusEnum
LiveLinkSource::render(const RenderActionArgs& args)
{
    assert(!args.outputPlanes.empty());
    ImagePtr outImg = args.outputPlanes.front().second;
    if (!outImg) {
        return eStatusFailed;
    }

    std::shared_ptr<const StreamFrame> frame;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        frame = _imp->latest;
    }
    if (!frame || frame->pixels.empty()) {
        // no data yet: paint black (bounds captured before the write lock —
        // getBounds() read-after-write on the same thread would deadlock)
        const RectI& bounds = outImg->getBounds();
        Image::WriteAccess wa(outImg.get());
        for (int y = bounds.y1; y < bounds.y2; ++y) {
            for (int x = bounds.x1; x < bounds.x2; ++x) {
                float* dst = (float*)wa.pixelAt(x, y);
                if (dst) {
                    dst[0] = dst[1] = dst[2] = dst[3] = 0.f;
                }
            }
        }
        setPersistentMessage(eMessageTypeError, tr("LiveLink: no stream data — connect a Blender sender session").toStdString());
        llLog("render() done (no data)");
        return eStatusOK;
    }

    switch (frame->info.format) {
        case kFormatRGBA8:
            writeFrameToImage(*frame, outImg, [](const unsigned char* p, float* dst) {
                dst[0] = srgbToLinearU8(p[0]);
                dst[1] = srgbToLinearU8(p[1]);
                dst[2] = srgbToLinearU8(p[2]);
                dst[3] = p[3] / 255.f;
            }, "[RGBA8]");
            break;
        case kFormatRGBA16: {
            writeFrameToImage(*frame, outImg, [](const unsigned char* p, float* dst) {
                const std::uint16_t* q = reinterpret_cast<const std::uint16_t*>(p);
                dst[0] = srgbToLinearFloat(q[0] / 65535.f);
                dst[1] = srgbToLinearFloat(q[1] / 65535.f);
                dst[2] = srgbToLinearFloat(q[2] / 65535.f);
                dst[3] = q[3] / 65535.f;
            }, "[RGBA16]");
            break;
        }
        case kFormatRGBA16F: {
            writeFrameToImage(*frame, outImg, [](const unsigned char* p, float* dst) {
                const std::uint16_t* q = reinterpret_cast<const std::uint16_t*>(p);
                dst[0] = srgbToLinearFloat(halfToFloat(q[0]));
                dst[1] = srgbToLinearFloat(halfToFloat(q[1]));
                dst[2] = srgbToLinearFloat(halfToFloat(q[2]));
                dst[3] = halfToFloat(q[3]);
            }, "[RGBA16F]");
            break;
        }
        case kFormatRGBA32F: {
            writeFrameToImage(*frame, outImg, [](const unsigned char* p, float* dst) {
                const float* q = reinterpret_cast<const float*>(p);
                dst[0] = srgbToLinearFloat(q[0]);
                dst[1] = srgbToLinearFloat(q[1]);
                dst[2] = srgbToLinearFloat(q[2]);
                dst[3] = q[3];
            }, "[RGBA32F]");
            break;
        }
        default: {
            Image::WriteAccess wa(outImg.get());
            const RectI& bounds = outImg->getBounds();
            for (int y = bounds.y1; y < bounds.y2; ++y) {
                for (int x = bounds.x1; x < bounds.x2; ++x) {
                    float* dst = (float*)wa.pixelAt(x, y);
                    dst[0] = dst[1] = dst[2] = dst[3] = 0.f;
                }
            }
            break;
        }
    }

    llLog("render() done");
    return eStatusOK;
}

NATRON_NAMESPACE_EXIT


