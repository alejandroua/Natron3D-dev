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
#include "../../Project.h"
#include "../../TimeLine.h"

#include <QHostAddress>
#include <QDateTime>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonParseError>
#include <QSaveFile>
#include <QTimer>
#include <QTcpServer>
#include <QTcpSocket>

// Sender liveness: a heartbeat older than this means the sender process is
// gone OR its main thread has been stalled a very long time (shader compiles
// etc.) — hold the last frame and look for a replacement session.
static const std::uint64_t kSenderStaleMs = 20000;

#include <atomic>
#include <chrono>
#include <cstdarg>
#include <cmath>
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

    // M2 knobs
    KnobChoiceWPtr resolutionMode;      // Project format | Stream
    KnobIntWPtr maxRefreshRate;         // Hz, 0 disables auto-refresh
    KnobBoolWPtr followTimeline;        // apply incoming Blender frame changes
    KnobBoolWPtr sendTimeline;          // Natron->Blender seeks (M3)
    KnobButtonWPtr adaptFormatBtn;      // "Set project format to stream"
    KnobButtonWPtr adaptFpsBtn;         // "Set project FPS"
    KnobIntWPtr frameTag;               // hidden: blender frame of last decoded frame
    KnobIntWPtr decodeSeq;              // hidden: bumps the hash on EVERY decode
    KnobIntWPtr syncedFrame;            // hidden: last frame applied to the timeline

    // stream state
    ShmRing shm;
    std::shared_ptr<const StreamFrame> latest;      // published snapshot (mutex-guarded)
    std::mutex frameMutex;                          // guards latest / streamDims / rod dims
    std::uint64_t lastSeq = 0;
    StreamHeaderInfo streamDims;                    // last known header (for RoD/metadata)
    bool haveDims = false;
    std::string sessionId;
    int rodW = 0;                                   // effective output dims (mode-aware)
    int rodH = 0;
    int projW = 0;                                  // live project format cache (main thread)
    int projH = 0;
    double projFps = 0;
    LiveLinkSource* owner = nullptr;                // QObject context for queued posts

    // worker thread
    std::thread worker;
    std::atomic<bool> workerRunning{false};

    // auto-refresh (queued posts -> main thread)
    std::atomic<bool> refreshPending{false};
    std::mutex refreshMutex;
    std::chrono::steady_clock::time_point lastRefreshTime;
    int lastRegistryCheckMs = 0;                    // monotonic-ish ms stamp (main thread)

    std::atomic<int> lastCapturedFrame{-1};         // blender frame of the last decoded frame
    std::atomic<int> inFlightSeek{-1};              // M3 loop-guard foundation

    // control channel (JSON-lines TCP; node = server, lives on the main thread)
    QTcpServer* controlServer = nullptr;
    QList<QTcpSocket*> ctlClients;
    QHash<QTcpSocket*, QByteArray> ctlBuffers;
    int controlPort = 0;
    std::string senderScene;
    std::string senderEngine;
    std::string senderViewTransform;
    std::string lastSentProjectPath;
    QMetaObject::Connection frameConn;
    std::int64_t seekMsgId = 0;

    QTimer* reconnectTimer = nullptr;

    // session cache for the choice knob
    std::vector<SessionInfo> sessions;
};

LiveLinkSource::LiveLinkSource(NodePtr node)
    : EffectInstance(node)
    , _imp(new LiveLinkSourcePrivate())
{
    setSupportsRenderScaleMaybe(eSupportsNo);
    _imp->owner = this;

    // sender sessions may appear after the node (the plan's auto-reconnect):
    // scan every 2 s while unconnected and Auto-connect is on. While attached,
    // the SHM heartbeat detects sender death: hold the last decoded frame and
    // re-attach to a fresh session (a different one first, else our own).
    _imp->reconnectTimer = new QTimer(this);
    _imp->reconnectTimer->setInterval(2000);
    LiveLinkSourcePrivate* p = _imp.get();
    QObject::connect(_imp->reconnectTimer, &QTimer::timeout, this, [p] {
        if (!p->shm.isOpen() || !p->workerRunning.load()) {
            if (p->shm.isOpen() && !p->workerRunning.load()) {
                return; // shutting down
            }
            KnobBoolPtr ac = p->autoConnect.lock();
            if (!ac || !ac->getValue()) {
                return;
            }
            std::vector<SessionInfo> sessions;
            readSessionRegistry(&sessions, 5000, nullptr);
            if (!sessions.empty()) {
                p->sessions = sessions;
                // the caller (timer slot) runs on the main thread — attach directly
                LiveLinkSource* self = p->owner;
                self->attachSession(sessions.front());
            }
            return;
        }
        // attached: is the sender still alive? Tolerate long main-thread
        // stalls on the sender side (shader compiles, heavy scene ops starve
        // Blender's timers) — 20 s before declaring death
        StreamHeaderInfo info;
        if (!p->shm.peekHeader(&info) || info.heartbeatMs == 0) {
            return;
        }
        const std::uint64_t nowMs = (std::uint64_t)QDateTime::currentMSecsSinceEpoch();
        if (info.heartbeatMs + kSenderStaleMs > nowMs) {
            return; // healthy (idle-but-alive senders refresh via the control tick)
        }
        std::vector<SessionInfo> sessions;
        readSessionRegistry(&sessions, 5000, nullptr);
        SessionInfo pick;
        bool have = false;
        for (const SessionInfo& s : sessions) {
            if (s.sessionId != p->sessionId) {
                pick = s;   // prefer a different (fresh) session
                have = true;
                break;
            }
        }
        if (!have && !sessions.empty()) {
            pick = sessions.front();   // otherwise re-attach our own
            have = true;
        }
        if (!have) {
            // sender gone, no replacement yet — keep holding the last frame
            // and refresh the Status label (it otherwise only updates per
            // decode, which stops with the sender)
            p->owner->updateStatusKnob();
            return;
        }
        llLog("sender heartbeat stale (%llu ms) — re-attaching to %s",
              (unsigned long long)(nowMs - info.heartbeatMs),
              pick.sessionId.c_str());
        LiveLinkSource* self = p->owner;
        self->detachSession();
        self->attachSession(pick);
    });
    _imp->reconnectTimer->start();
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
        KnobChoicePtr k = AppManager::createKnob<KnobChoice>(this, tr("Resolution Mode"));
        k->setName("resolutionMode");
        std::vector<ChoiceOption> opts;
        opts.push_back(ChoiceOption("project", "Project format", "Output the project format; the stream is scaled to fit (aspect preserved, centered)."));
        opts.push_back(ChoiceOption("stream", "Stream", "Output the stream's own resolution 1:1."));
        k->populateChoices(opts);
        k->setDefaultValue(0);
        k->setHintToolTip(tr("Project format (default) keeps the node's output canvas identical to the "
                             "project — use the adapt buttons when the stream differs. Stream mode follows "
                             "the incoming resolution exactly."));
        page->addKnob(k);
        _imp->resolutionMode = k;
    }
    {
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("Max Refresh Rate"));
        k->setName("maxRefreshRate");
        k->setDefaultValue(30);
        k->setMinimum(0);
        k->setMaximum(60);
        k->setHintToolTip(tr("Maximum auto-refresh rate in Hz while frames are streaming. "
                             "0 disables auto-refresh (use Refresh Now manually)."));
        page->addKnob(k);
        _imp->maxRefreshRate = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Follow Timeline"));
        k->setName("followTimeline");
        k->setDefaultValue(true);
        k->setHintToolTip(tr("Apply frame changes announced by Blender to Natron's timeline."));
        page->addKnob(k);
        _imp->followTimeline = k;
    }
    {
        KnobBoolPtr k = AppManager::createKnob<KnobBool>(this, tr("Send Timeline to Blender"));
        k->setName("sendTimeline");
        k->setDefaultValue(false);
        k->setHintToolTip(tr("Seeking Natron's timeline requests the matching frame in Blender "
                             "(echo-suppressed: frames applied from Blender announcements are "
                             "not sent back)."));
        page->addKnob(k);
        _imp->sendTimeline = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Set Project Format to Stream"));
        k->setName("adaptProjectFormat");
        k->setHintToolTip(tr("Change the project format to the incoming stream resolution "
                             "(explicit user action; nothing is ever changed automatically)."));
        page->addKnob(k);
        _imp->adaptFormatBtn = k;
    }
    {
        KnobButtonPtr k = AppManager::createKnob<KnobButton>(this, tr("Set Project FPS"));
        k->setName("adaptProjectFps");
        k->setHintToolTip(tr("Change the project frame rate to the incoming stream frame rate "
                             "(explicit user action; nothing is ever changed automatically)."));
        page->addKnob(k);
        _imp->adaptFpsBtn = k;
    }
    {
        // Hidden probe: the Blender frame of the last decoded stream frame.
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("frameTag"));
        k->setName("frameTag");
        k->setSecret(true);
        k->setAnimationEnabled(false);
        page->addKnob(k);
        _imp->frameTag = k;
    }
    {
        // Hidden: a monotonically increasing counter bumped on EVERY decode.
        // The viewer's cache keys on the node hash — orbit/pan/edit changes
        // alter pixels but not frameTag, so without this the viewer serves a
        // stale image until the frame changes.
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("decodeSeq"));
        k->setName("decodeSeq");
        k->setSecret(true);
        k->setAnimationEnabled(false);
        page->addKnob(k);
        _imp->decodeSeq = k;
    }
    {
        // Hidden probe: the last frame applied to Natron's timeline from the stream.
        KnobIntPtr k = AppManager::createKnob<KnobInt>(this, tr("syncedFrame"));
        k->setName("syncedFrame");
        k->setSecret(true);
        k->setAnimationEnabled(false);
        page->addKnob(k);
        _imp->syncedFrame = k;
    }
    {
        KnobStringPtr k = AppManager::createKnob<KnobString>(this, tr("Status"));
        k->setName("status");
        k->setAsLabel();
        k->setEvaluateOnChange(false);
        page->addKnob(k);
        _imp->statusStr = k;
    }

    updateEffectiveRod(); // prime the project-format cache + RoD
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
            if (si.senderPid > 0) {
                label += " · pid " + std::to_string(si.senderPid);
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
    startControlServer();
    updateEffectiveRod(); // Stream mode RoD may differ from the project format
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
                p->lastCapturedFrame.store((int)frame->info.blenderFrame, std::memory_order_relaxed);
                ++frames;
                if (frames == 1 || (frames % 128 == 0)) {
                    llLog("frames: %llu seq: %llu", (unsigned long long)frames, (unsigned long long)newSeq);
                }
                // M2-1: coalesced main-thread refresh — at most one queued
                // post at a time (the event loop drains it at its own pace)
                if (!p->refreshPending.exchange(true, std::memory_order_acq_rel)) {
                    QMetaObject::invokeMethod(p->owner, [p] { p->owner->refreshFromStream(); }, Qt::QueuedConnection);
                }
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
    stopControlServer();
    _imp->shm.detach();
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        _imp->latest.reset();
        _imp->rodW = _imp->rodH = 0;
    }
    _imp->haveDims = false;
    _imp->sessionId.clear();
    updateStatusKnob();
}

void
LiveLinkSource::refreshNow()
{
    // manual button: always run the full recipe
    refreshNowInternal();
    updateStatusKnob();
}

void
LiveLinkSource::refreshFromStream()
{
    // main thread only (queued post from the IPC worker)
    _imp->refreshPending.store(false, std::memory_order_release);

    KnobIntPtr rr = _imp->maxRefreshRate.lock();
    int rate = rr ? rr->getValue() : 30;
    if (rate <= 0) {
        return; // auto-refresh disabled; the button still works
    }
    std::chrono::steady_clock::time_point now = std::chrono::steady_clock::now();
    {
        std::lock_guard<std::mutex> l(_imp->refreshMutex);
        double minIntervalMs = 1000.0 / std::max(1, rate);
        double elapsedMs = std::chrono::duration<double, std::milli>(now - _imp->lastRefreshTime).count();
        if (elapsedMs < minIntervalMs) {
            return; // dropped; the next arriving frame triggers a fresh post
        }
        _imp->lastRefreshTime = now;
    }
    refreshNowInternal();
}

void
LiveLinkSource::refreshNowInternal()
{
    updateEffectiveRod();
    refreshMetadata_public(true);
    clearPersistentMessage(false);
    AppInstancePtr app = getApp();
    if (app) {
        app->renderAllViewers(true);
    }

    // record the Blender frame of the last decoded frame (hidden probe; also
    // bumps the node hash so downstream caches re-evaluate on content change)
    int f = _imp->lastCapturedFrame.load(std::memory_order_relaxed);
    if (f >= 0) {
        KnobIntPtr k = _imp->frameTag.lock();
        if (k && k->getValue() != f) {
            k->setValue(f);
        }
    }
    // bump the hash on EVERY decode: orbit/pan/edit changes alter the pixels
    // without changing the frame — without this the viewer serves a stale
    // image until the frame changes
    {
        KnobIntPtr k = _imp->decodeSeq.lock();
        if (k) {
            k->setValue(k->getValue() + 1);
        }
    }

    // keep the session registry's receiver entry alive (the sender heartbeats
    // the same file; if it lost our control_port, re-publish it)
    if (_imp->controlServer && !_imp->sessionId.empty()) {
        std::int64_t nowMs = (std::int64_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                                 std::chrono::steady_clock::now().time_since_epoch()).count();
        if (nowMs - _imp->lastRegistryCheckMs > 2000) {
            _imp->lastRegistryCheckMs = (int)nowMs;
            std::vector<SessionInfo> sessions;
            readSessionRegistry(&sessions, 0, nullptr);
            for (const SessionInfo& si : sessions) {
                if (si.sessionId == _imp->sessionId && si.controlPort != _imp->controlPort) {
                    updateSessionRegistryReceiver(_imp->sessionId, _imp->controlPort,
                                                  getNode()->getScriptName_mt_safe());
                    break;
                }
            }
        }
        // keep the sender informed of the saved project path (the addon
        // stores it in the .blend so a Natron relaunch from Blender can
        // reopen it)
        {
            AppInstancePtr app = getApp();
            if (app) {
                ProjectPtr proj = app->getProject();
                if (proj && proj->hasProjectBeenSavedByUser()) {
                    std::string path = proj->getProjectPath().toUtf8().constData();
                    if (path != _imp->lastSentProjectPath) {
                        _imp->lastSentProjectPath = path;
                        QJsonObject msg;
                        msg.insert(QLatin1String("type"), QLatin1String("project"));
                        msg.insert(QLatin1String("path"),
                                   QString::fromStdString(path));
                        sendControlMessage(msg);
                        llLog("project path sent to sender: %s", path.c_str());
                    }
                }
            }
        }
    }
}

void
LiveLinkSource::updateEffectiveRod()
{
    // main thread: refresh the live project-format cache, then pick the
    // effective output dims per the resolution-mode policy
    {
        int pw = 0;
        int ph = 0;
        double pfps = 0;
        AppInstancePtr app = getApp();
        if (app) {
            ProjectPtr proj = app->getProject();
            if (proj) {
                std::vector<ChoiceOption> formats;
                int cur = 0;
                Format pf;
                proj->getProjectFormatEntries(&formats, &cur);
                if (proj->getProjectFormatAtIndex(cur, &pf)) {
                    pw = (int)pf.width();
                    ph = (int)pf.height();
                }
                pfps = proj->getProjectFrameRate();
            }
        }
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        _imp->projW = pw;
        _imp->projH = ph;
        _imp->projFps = pfps;
    }

    int w = 0;
    int h = 0;
    KnobChoicePtr rm = _imp->resolutionMode.lock();
    int mode = rm ? rm->getValue() : 0;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        if (mode == 1 && _imp->haveDims && _imp->streamDims.width > 0) {
            w = (int)_imp->streamDims.width;   // Stream mode
            h = (int)_imp->streamDims.height;
        } else if (_imp->projW > 0 && _imp->projH > 0) {
            w = _imp->projW;                   // Project mode (default)
            h = _imp->projH;
        }
    }
    bool changed = false;
    if (w > 0 && h > 0) {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        if (w != _imp->rodW || h != _imp->rodH) {
            _imp->rodW = w;
            _imp->rodH = h;
            changed = true;
        }
    }
    if (changed) {
        refreshMetadata_public(true);
    }
}

void
LiveLinkSource::adaptProjectToStream(bool formatOnly)
{
    StreamHeaderInfo info;
    bool have = false;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        if (_imp->haveDims) {
            info = _imp->streamDims;
            have = true;
        }
    }
    if (!have || info.width == 0) {
        return;
    }
    AppInstancePtr app = getApp();
    if (!app) {
        return;
    }
    ProjectPtr proj = app->getProject();
    if (!proj) {
        return;
    }
    if (formatOnly) {
        Format f;
        f.x1 = 0;
        f.y1 = 0;
        f.x2 = (double)info.width;
        f.y2 = (double)info.height;
        proj->setOrAddProjectFormat(f, false);
    } else if (info.fpsDen > 0) {
        KnobIPtr k = proj->getKnobByName("frameRate");
        KnobDoublePtr dk = std::dynamic_pointer_cast<KnobDouble>(k);
        if (dk) {
            dk->setValue((double)info.fpsNum / (double)info.fpsDen);
        }
    }
    updateEffectiveRod();
    refreshNowInternal();
    updateStatusKnob();
}

void
LiveLinkSource::startControlServer()
{
    if (_imp->controlServer) {
        return;
    }
    _imp->controlServer = new QTcpServer(this);
    QObject::connect(_imp->controlServer, &QTcpServer::newConnection,
                     this, &LiveLinkSource::onNewControlConnection);
    if (!_imp->controlServer->listen(QHostAddress::LocalHost, 0)) {
        llLog("control server listen FAILED: %s",
              _imp->controlServer->errorString().toUtf8().constData());
        _imp->controlServer->deleteLater();
        _imp->controlServer = nullptr;
        return;
    }
    _imp->controlPort = _imp->controlServer->serverPort();
    llLog("control server on port %d", _imp->controlPort);
    // publish the port + receiver identity into the discovery registry so the
    // Blender addon can connect (explicit receiver click is not required:
    // auto-connect pairing wrote this session's receiver already)
    updateSessionRegistryReceiver(_imp->sessionId, _imp->controlPort,
                                  getNode()->getScriptName_mt_safe());

    // M3-1: forward Natron timeline changes to connected senders.
    // Echo guard: when WE applied a sender frame announcement, inFlightSeek
    // holds that frame; frameChanged fires synchronously inside seekFrame and
    // consumes the guard via exchange() — the echo is not re-sent to the
    // sender. A genuine user scrub (inFlightSeek == -1 or different frame)
    // is forwarded, gated by the sendTimeline knob.
    if (!_imp->frameConn) {
        AppInstancePtr app = getApp();
        if (app) {
            TimeLinePtr tl = app->getTimeLine();
            if (tl) {
                LiveLinkSourcePrivate* p = _imp.get();
                _imp->frameConn = QObject::connect(
                    tl.get(), &TimeLine::frameChanged, this,
                    [p](SequenceTime f, int) {
                        int expected = p->inFlightSeek.exchange(-1, std::memory_order_relaxed);
                        if (expected == (int)f) {
                            return;
                        }
                        KnobBoolPtr st = p->sendTimeline.lock();
                        if (!st || !st->getValue()) {
                            return;
                        }
                        if (p->ctlClients.isEmpty()) {
                            return;
                        }
                        p->owner->sendSeekToClients((int)f);
                    });
            }
        }
    }
}

void
LiveLinkSource::stopControlServer()
{
    if (_imp->frameConn) {
        QObject::disconnect(_imp->frameConn);
        _imp->frameConn = QMetaObject::Connection();
    }
    for (QTcpSocket* c : _imp->ctlClients) {
        if (c) {
            c->disconnectFromHost();
            c->deleteLater();
        }
    }
    _imp->ctlClients.clear();
    _imp->ctlBuffers.clear();
    if (_imp->controlServer) {
        _imp->controlServer->close();
        _imp->controlServer->deleteLater();
        _imp->controlServer = nullptr;
    }
    _imp->controlPort = 0;
}

void
LiveLinkSource::onNewControlConnection()
{
    while (QTcpSocket* s = _imp->controlServer->nextPendingConnection()) {
        // Multiple clients are allowed: the sender addon is the primary one,
        // but automation (tests, future tooling) may attach as extra clients.
        // Seeks are broadcast to all of them.
        _imp->ctlClients.append(s);
        _imp->ctlBuffers[s].clear();
        QObject::connect(s, &QTcpSocket::readyRead, this, &LiveLinkSource::onControlSocketReadyRead);
        QObject::connect(s, &QTcpSocket::disconnected, this, &LiveLinkSource::onControlClientDisconnected);
        llLog("control client connected (%s:%u)",
              s->peerAddress().toString().toUtf8().constData(), (unsigned)s->peerPort());
    }
}

void
LiveLinkSource::onControlSocketReadyRead()
{
    QTcpSocket* s = qobject_cast<QTcpSocket*>(sender());
    if (!s || !_imp->ctlBuffers.contains(s)) {
        return;
    }
    QByteArray& buf = _imp->ctlBuffers[s];
    buf.append(s->readAll());
    for (;;) {
        int idx = buf.indexOf('\n');
        if (idx < 0) {
            break;
        }
        QByteArray line = buf.left(idx);
        buf.remove(0, idx + 1);
        if (!line.isEmpty()) {
            handleControlLine(line);
        }
    }
    // guard against a hostile peer flooding without newlines
    if (buf.size() > 1 << 20) {
        buf.clear();
    }
}

void
LiveLinkSource::onControlClientDisconnected()
{
    QTcpSocket* s = qobject_cast<QTcpSocket*>(sender());
    if (s) {
        llLog("control client disconnected (state=%d, err=%s)",
              (int)s->state(), s->errorString().toUtf8().constData());
        _imp->ctlClients.removeAll(s);
        _imp->ctlBuffers.remove(s);
        s->deleteLater();
    }
}

void
LiveLinkSource::sendControlMessage(const QJsonObject& msg)
{
    if (_imp->ctlClients.isEmpty()) {
        return;
    }
    QByteArray data = QJsonDocument(msg).toJson(QJsonDocument::Compact);
    data.append('\n');
    for (QTcpSocket* c : _imp->ctlClients) {
        if (c && c->state() == QAbstractSocket::ConnectedState) {
            c->write(data);
        }
    }
}

void
LiveLinkSource::sendSeekToClients(int frame)
{
    QJsonObject msg;
    msg.insert(QLatin1String("type"), QLatin1String("seek"));
    msg.insert(QLatin1String("frame"), frame);
    msg.insert(QLatin1String("src"), QLatin1String("natron"));
    msg.insert(QLatin1String("msg_id"), (qint64)(++_imp->seekMsgId));
    sendControlMessage(msg);
}

void
LiveLinkSource::handleControlLine(const QByteArray& line)
{
    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(line, &perr);
    if (!doc.isObject()) {
        return;
    }
    QJsonObject msg = doc.object();
    QString type = msg.value(QLatin1String("type")).toString();

    if (type == QLatin1String("hello")) {
        QJsonObject ack;
        ack.insert(QLatin1String("type"), QLatin1String("hello_ack"));
        ack.insert(QLatin1String("accepted"), true);
        ack.insert(QLatin1String("node_name"), QString::fromStdString(getNode()->getScriptName_mt_safe()));
        sendControlMessage(ack);
        // tell the sender where the project lives (it stores it in the
        // .blend so a Natron relaunch from Blender can reopen it)
        {
            AppInstancePtr app = getApp();
            if (app) {
                ProjectPtr proj = app->getProject();
                if (proj && proj->hasProjectBeenSavedByUser()) {
                    QJsonObject pj;
                    pj.insert(QLatin1String("type"), QLatin1String("project"));
                    pj.insert(QLatin1String("path"), proj->getProjectPath());
                    sendControlMessage(pj);
                }
            }
        }
    } else if (type == QLatin1String("meta")) {
        _imp->senderScene = msg.value(QLatin1String("scene")).toString().toStdString();
        _imp->senderEngine = msg.value(QLatin1String("engine")).toString().toStdString();
        _imp->senderViewTransform = msg.value(QLatin1String("view_transform")).toString().toStdString();
        updateStatusKnob();
    } else if (type == QLatin1String("frame")) {
        // Blender->Natron timeline (M2-3): apply with last-writer-wins
        int f = msg.value(QLatin1String("frame")).toInt();
        KnobBoolPtr ft = _imp->followTimeline.lock();
        if (ft && ft->getValue() && f != _imp->inFlightSeek.load()) {
            applyIncomingFrame(f);
        }
    } else if (type == QLatin1String("dirty")) {
        // scene/engine/res changed on the sender side: refresh + re-handshake meta
        refreshNowInternal();
    } else if (type == QLatin1String("ping")) {
        QJsonObject pong;
        pong.insert(QLatin1String("type"), QLatin1String("pong"));
        pong.insert(QLatin1String("t_client"), msg.value(QLatin1String("t_client")));
        sendControlMessage(pong);
    } else if (type == QLatin1String("seek")) {
        // M3-1 automation hook: an external control client (test harness or a
        // future tool) drives Natron's timeline. inFlightSeek is NOT set, so
        // the frameChanged path forwards the seek to the sender exactly like
        // a user scrub.
        int f = msg.value(QLatin1String("frame")).toInt();
        KnobBoolPtr st = _imp->sendTimeline.lock();
        llLog("control: external seek %d (sendTimeline=%s, clients=%d)", f,
              (st && st->getValue()) ? "on" : "off", (int)_imp->ctlClients.size());
        AppInstancePtr app = getApp();
        if (app) {
            TimeLinePtr tl = app->getTimeLine();
            if (tl) {
                tl->seekFrame(f, false, nullptr, eTimelineChangeReasonOtherSeek);
            }
        }
    } else if (type == QLatin1String("resized")) {
        // the sender re-created its session (viewport resize / bit-depth
        // change): swap immediately instead of waiting for heartbeat
        // staleness
        llLog("sender resized — swapping to the new session");
        detachSession();
        std::vector<SessionInfo> sessions;
        readSessionRegistry(&sessions, /*maxAgeMs*/ 5000, nullptr);
        if (!sessions.empty()) {
            attachSession(sessions.front());
        } else {
            updateStatusKnob();
        }
    } else if (type == QLatin1String("bye")) {
        llLog("control: bye received (reason=%s)",
              msg.value(QLatin1String("reason")).toString().toUtf8().constData());
        QTcpSocket* s = qobject_cast<QTcpSocket*>(sender());
        if (s) {
            s->disconnectFromHost();
        }
    }
    // "slot" (optional publish hint) ignored
}

void
LiveLinkSource::applyIncomingFrame(int frame)
{
    AppInstancePtr app = getApp();
    if (!app) {
        return;
    }
    TimeLinePtr tl = app->getTimeLine();
    if (!tl) {
        return;
    }
    _imp->inFlightSeek.store(frame, std::memory_order_relaxed);
    tl->seekFrame(frame, false, nullptr, eTimelineChangeReasonOtherSeek);
    // If the timeline was already at this frame, no frameChanged echo fired
    // (seekFrame only emits on actual change) — clear the guard so a later
    // user scrub landing on the same frame is still forwarded to the sender.
    if (_imp->inFlightSeek.load(std::memory_order_relaxed) == frame) {
        _imp->inFlightSeek.store(-1, std::memory_order_relaxed);
    }
    KnobIntPtr sf = _imp->syncedFrame.lock();
    if (sf && sf->getValue() != frame) {
        sf->setValue(frame);
    }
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
            if (!_imp->senderEngine.empty()) {
                txt += " · " + _imp->senderEngine;
            }
        } else {
            txt = "Connected, waiting for sender pixels…";
        }
        // M3-3: when the sender's heartbeat is stale, say so (the last frame
        // is still being served — auto-reconnect replaces the session when a
        // fresh one appears)
        {
            StreamHeaderInfo hb;
            if (_imp->shm.peekHeader(&hb) && hb.heartbeatMs != 0) {
                const std::uint64_t nowMs =
                    (std::uint64_t)QDateTime::currentMSecsSinceEpoch();
                if (hb.heartbeatMs + kSenderStaleMs <= nowMs) {
                    txt += " · sender lost, holding last frame";
                }
            }
        }
        if (!_imp->sessionId.empty()) {
            txt += " · session " + _imp->sessionId;
        }

        // M2-2: resolution/fps mismatch warning (Project mode default; the
        // adapt buttons are the only way anything is ever changed)
        KnobChoicePtr rm = _imp->resolutionMode.lock();
        int mode = rm ? rm->getValue() : 0;
        AppInstancePtr app = getApp();
        if (mode == 0 && app && info.width > 0) {
            ProjectPtr proj = app->getProject();
            if (proj) {
                std::vector<ChoiceOption> formats;
                int cur = 0;
                Format pf;
                bool haveFormat = false;
                proj->getProjectFormatEntries(&formats, &cur);
                if (proj->getProjectFormatAtIndex(cur, &pf)) {
                    haveFormat = true;
                }
                double projFps = proj->getProjectFrameRate();
                double streamFps = info.fpsDen > 0 ? (double)info.fpsNum / (double)info.fpsDen : 0.0;
                bool resMismatch = haveFormat &&
                                   ((int)info.width != (int)pf.x2 - (int)pf.x1 ||
                                    (int)info.height != (int)pf.y2 - (int)pf.y1);
                bool fpsMismatch = haveFormat && projFps > 0 && std::fabs(streamFps - projFps) > 0.01;
                if (resMismatch || fpsMismatch) {
                    std::string what;
                    if (resMismatch) {
                        what += "resolution";
                    }
                    if (fpsMismatch) {
                        what += what.empty() ? std::string("frame rate") : std::string(" + frame rate");
                    }
                    char buf[256];
                    std::snprintf(buf, sizeof(buf),
                                  "\n⚠ Stream %ux%u @ %.3f fps vs project %dx%d @ %.2f fps — %s mismatch (adapt?)",
                                  info.width, info.height, streamFps,
                                  (int)pf.width(), (int)pf.height(), projFps,
                                  what.c_str());
                    txt += buf;
                }
            }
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
    if (_imp->adaptFormatBtn.lock().get() == k) {
        adaptProjectToStream(true);
        return true;
    }
    if (_imp->adaptFpsBtn.lock().get() == k) {
        adaptProjectToStream(false);
        return false;
    }
    if (_imp->resolutionMode.lock().get() == k) {
        // RoD policy changed: recompute the output extent and re-render
        updateEffectiveRod();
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

    // Output extent follows the resolution-mode policy (project format by
    // default; stream dims in Stream mode). rodW/rodH are kept in sync on the
    // main thread by updateEffectiveRod(); fall back to the project-format
    // cache, then 1920x1080, before the first sync.
    int w = 0;
    int h = 0;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        w = _imp->rodW;
        h = _imp->rodH;
        if (w <= 0 || h <= 0) {
            w = _imp->projW;
            h = _imp->projH;
        }
    }
    if (w <= 0 || h <= 0) {
        w = 1920;
        h = 1080;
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
    int w = 0;
    int h = 0;
    {
        std::lock_guard<std::mutex> l(_imp->frameMutex);
        w = _imp->rodW;
        h = _imp->rodH;
        if (w <= 0 || h <= 0) {
            w = _imp->projW;
            h = _imp->projH;
        }
    }
    if (w <= 0 || h <= 0) {
        w = 1920;
        h = 1080;
    }
    rod->x1 = 0;
    rod->y1 = 0;
    rod->x2 = std::max(1, w);
    rod->y2 = std::max(1, h);
    return eStatusOK;
}

// ---- pixel conversion helpers ----

// RGBA8/RGBA16 streams are display-referred with the sRGB device encoding
// baked in (Blender applied its view transform, then encoded for the display).
// We undo only the device encoding so the viewer re-encodes to the identical
// display result (the view-transform "look" stays in the data).
// RGBA16F/RGBA32F carry scene-linear values directly (the sender's offscreen
// path skips color management) — decoded as-is, preserving HDR.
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

    // Destination rect: aspect-preserving fit, centered inside the output
    // bounds. In Stream mode bounds == stream dims, so this is the identity
    // mapping; in Project mode the stream is scaled to fit the canvas.
    const int bw = bounds.width();
    const int bh = bounds.height();
    const double fitScale = std::min((double)bw / (double)sw, (double)bh / (double)sh);
    const int fitW = std::max(1, (int)std::lround((double)sw * fitScale));
    const int fitH = std::max(1, (int)std::lround((double)sh * fitScale));
    const int x0 = bounds.x1 + (bw - fitW) / 2;
    const int y0 = bounds.y1 + (bh - fitH) / 2;

    for (int y = bounds.y1; y < bounds.y2; ++y) {
        for (int x = bounds.x1; x < bounds.x2; ++x) {
            float* dst = (float*)wa.pixelAt(x, y);
            if (!dst) {
                llLog("%s: pixelAt(%d,%d) returned NULL!", tag, x, y);
                return;
            }
            if (x < x0 || x >= x0 + fitW || y < y0 || y >= y0 + fitH) {
                // letterbox region: transparent black
                dst[0] = dst[1] = dst[2] = dst[3] = 0.f;
                continue;
            }
            // stream rows are bottom-up like Natron images: row index rises upward
            double fy = (double)(y - y0) * (double)sh / (double)fitH;
            std::uint32_t sy = (std::uint32_t)std::min((double)sh - 1.0, std::max(0.0, fy));
            const unsigned char* srcRow = src + (std::size_t)sy * sw * bpp;
            double fx = (double)(x - x0) * (double)sw / (double)fitW;
            std::uint32_t sx = (std::uint32_t)std::min((double)sw - 1.0, std::max(0.0, fx));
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
            // float formats carry scene-linear values from the sender (Tier B
            // offscreen renders with do_color_management=False); no device
            // encoding to undo — passthrough preserves HDR (>1.0) values
            writeFrameToImage(*frame, outImg, [](const unsigned char* p, float* dst) {
                const std::uint16_t* q = reinterpret_cast<const std::uint16_t*>(p);
                dst[0] = halfToFloat(q[0]);
                dst[1] = halfToFloat(q[1]);
                dst[2] = halfToFloat(q[2]);
                dst[3] = halfToFloat(q[3]);
            }, "[RGBA16F]");
            break;
        }
        case kFormatRGBA32F: {
            writeFrameToImage(*frame, outImg, [](const unsigned char* p, float* dst) {
                const float* q = reinterpret_cast<const float*>(p);
                dst[0] = q[0];
                dst[1] = q[1];
                dst[2] = q[2];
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


