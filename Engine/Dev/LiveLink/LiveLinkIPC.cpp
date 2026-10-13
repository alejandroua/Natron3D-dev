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

#include "LiveLinkIPC.h"

#include <cstring>

#include <QDebug>
#include <QDateTime>
#include <QDir>
#include <QFile>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCoreApplication>
#include <QSaveFile>
#include <QStandardPaths>

NATRON_NAMESPACE_ENTER

using namespace ::NatronLiveLink;

namespace NatronLiveLink {

ShmRing::ShmRing()
{
}

ShmRing::~ShmRing()
{
    detach();
}

static inline void
parseHeader(unsigned char* base, StreamHeaderInfo* info)
{
    info->width = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffWidth));
    info->height = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffHeight));
    info->format = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffFormat));
    info->bytesPerPixel = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffBytesPerPixel));
    info->fpsNum = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffFpsNum));
    info->fpsDen = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffFpsDen));
    info->frameStart = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffFrameStart));
    info->frameEnd = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffFrameEnd));
    info->blenderFrame = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffBlenderFrame));
    info->sceneFlags = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffSceneFlags));
    info->scalePct = loadU32(reinterpret_cast<volatile std::uint32_t*>(base + kOffScalePct));
    info->seq = loadU64(reinterpret_cast<volatile std::uint64_t*>(base + kOffSeq));
    info->heartbeatMs = loadU64(reinterpret_cast<volatile std::uint64_t*>(base + kOffHeartbeatMs));
    info->viewTransform.assign(reinterpret_cast<const char*>(base + kOffViewTransform), 32);
    info->colorSpace.assign(reinterpret_cast<const char*>(base + kOffColorSpace), 32);
    info->sessionId.assign(reinterpret_cast<const char*>(base + kOffSessionId), 40);
    // strip trailing NULs
    for (std::string* s : { &info->viewTransform, &info->colorSpace, &info->sessionId }) {
        std::size_t p = s->find('\0');
        if (p != std::string::npos) {
            s->resize(p);
        }
    }
}

bool
ShmRing::peekHeader(StreamHeaderInfo* info) const
{
    if (!base_) {
        return false;
    }
    if (loadU32(reinterpret_cast<volatile std::uint32_t*>(base_ + kOffMagic)) != kMagic) {
        return false;
    }
    parseHeader(base_, info);
    return true;
}

bool
ShmRing::fetchLatest(std::uint64_t lastSeq,
                     std::vector<unsigned char>* pixels,
                     StreamHeaderInfo* info,
                     std::uint64_t* newSeq) const
{
    if (!base_) {
        return false;
    }
    for (int attempt = 0; attempt < 8; ++attempt) {
        const std::uint64_t s0 = seq();
        if (s0 == lastSeq) {
            return false; // nothing newer
        }
        const std::uint32_t slot = loadU32(reinterpret_cast<volatile std::uint32_t*>(base_ + kOffPublishedSlot));
        if (slot >= kSlotCount) {
            return false;
        }
        volatile std::uint32_t* stateP =
            reinterpret_cast<volatile std::uint32_t*>(base_ + kOffSlotState + 4 * slot);
        if (loadU32(stateP) != kSlotReadable) {
            return false; // currently being written; poll again
        }
        const std::uint64_t stride =
            loadU64(reinterpret_cast<volatile std::uint64_t*>(base_ + kOffSlotStride));
        const std::uint64_t slotsOff =
            loadU64(reinterpret_cast<volatile std::uint64_t*>(base_ + kOffSlotsOffset));
        if (stride == 0 || slotsOff == 0) {
            return false;
        }
        parseHeader(base_, info);
        const std::uint64_t strideRaw =
            (std::uint64_t)info->width * info->height * info->bytesPerPixel;
        if (strideRaw == 0 || stride < 32 + strideRaw ||
            slotsOff + slot * stride + stride > mapSize_) {
            return false; // inconsistent header (sender still setting up)
        }
        // claim the slot for reading (protects it from the writer reclaiming it)
        storeU32(stateP, kSlotReading);
        storeU64(reinterpret_cast<volatile std::uint64_t*>(base_ + kOffSlotLeaseMs + 8 * slot),
                 static_cast<std::uint64_t>(QDateTime::currentMSecsSinceEpoch()));

        unsigned char* slotBase = base_ + slotsOff + slot * stride;

        // seq double-read (seqlock): the writer must not have published again
        const std::uint64_t s1 = seq();
        const std::uint32_t pub1 = loadU32(reinterpret_cast<volatile std::uint32_t*>(base_ + kOffPublishedSlot));
        const bool stable = (s1 == s0 && pub1 == slot);
        // release the slot either way
        storeU32(stateP, kSlotFree);

        if (!stable) {
            continue; // torn read: retry on the newer publication
        }
        // slot layout: [0,16) head markers (t_ready + frame_id),
        //              [16, 16+strideRaw) pixels,
        //              [16+strideRaw, 16+strideRaw+16) footer (frame_id + chk)
        std::uint64_t headFrame = 0, footFrame = 0;
        std::memcpy(&headFrame, slotBase + 8, sizeof(headFrame));
        std::memcpy(&footFrame, slotBase + 16 + strideRaw, sizeof(footFrame));
        if (headFrame != footFrame) {
            continue; // inconsistent markers: retry
        }
        if (pixels) {
            pixels->resize(static_cast<std::size_t>(strideRaw));
            std::memcpy(pixels->data(), slotBase + 16, static_cast<std::size_t>(strideRaw));
        }
        if (newSeq) {
            *newSeq = s1;
        }
        return true;
    }
    return false;
}

// ---- session registry ----

static QString
registryPath()
{
    return QDir(QStandardPaths::writableLocation(QStandardPaths::HomeLocation))
           .filePath(QStringLiteral(".Natron/livelink/sessions.json"));
}

bool
readSessionRegistry(std::vector<SessionInfo>* sessions, std::uint64_t maxAgeMs, std::string* lastError)
{
    sessions->clear();
    QFile f(registryPath());
    if (!f.open(QIODevice::ReadOnly)) {
        if (lastError) {
            *lastError = "registry not found: " + registryPath().toStdString();
        }
        return false;
    }
    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
    if (!doc.isObject()) {
        if (lastError) {
            *lastError = "registry parse error: " + perr.errorString().toStdString();
        }
        return false;
    }
    const std::uint64_t now = static_cast<std::uint64_t>(QDateTime::currentMSecsSinceEpoch());
    const QJsonArray arr = doc.object().value(QStringLiteral("sessions")).toArray();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        SessionInfo si;
        si.sessionId = o.value(QStringLiteral("session_id")).toString().toStdString();
        si.shmName = o.value(QStringLiteral("shm_name")).toString().toStdString();
        si.controlPort = o.value(QStringLiteral("control_port")).toInt();
        const QJsonObject sender = o.value(QStringLiteral("sender")).toObject();
        si.senderApp = sender.value(QStringLiteral("app")).toString().toStdString();
        si.senderVersion = sender.value(QStringLiteral("version")).toString().toStdString();
        si.senderScene = sender.value(QStringLiteral("scene")).toString().toStdString();
        si.senderEngine = sender.value(QStringLiteral("engine")).toString().toStdString();
        si.senderPid = sender.value(QStringLiteral("pid")).toInt();
        const QJsonValue hb = o.value(QStringLiteral("last_heartbeat_ms"));
        std::uint64_t hbMs = hb.type() == QJsonValue::Double ? static_cast<std::uint64_t>(hb.toDouble()) : 0;
        if (hbMs > now) {
            hbMs = now; // clock skew guard
        }
        si.lastHeartbeatMs = now - hbMs;
        if (si.sessionId.empty() || si.shmName.empty()) {
            continue;
        }
        if (maxAgeMs && si.lastHeartbeatMs > maxAgeMs) {
            continue;
        }
        sessions->push_back(si);
    }
    return true;
}

bool
updateSessionRegistryReceiver(const std::string& sessionId, int controlPort, const std::string& nodeName)
{
    QFile f(registryPath());
    if (!f.open(QIODevice::ReadOnly)) {
        return false;
    }
    QJsonParseError perr;
    QJsonDocument doc = QJsonDocument::fromJson(f.readAll(), &perr);
    f.close();
    if (!doc.isObject()) {
        return false;
    }
    QJsonObject root = doc.object();
    QJsonArray arr = root.value(QStringLiteral("sessions")).toArray();
    bool found = false;
    for (int i = 0; i < arr.size(); ++i) {
        QJsonObject e = arr.at(i).toObject();
        if (e.value(QStringLiteral("session_id")).toString().toStdString() == sessionId) {
            e.insert(QStringLiteral("control_port"), controlPort);
            QJsonObject recv;
            recv.insert(QStringLiteral("app"), QStringLiteral("natron"));
            recv.insert(QStringLiteral("pid"), (int)QCoreApplication::applicationPid());
            recv.insert(QStringLiteral("node"), QString::fromStdString(nodeName));
            e.insert(QStringLiteral("receiver"), recv);
            arr[i] = e;
            found = true;
            break;
        }
    }
    if (!found) {
        return false;
    }
    root.insert(QStringLiteral("sessions"), arr);

    // atomic replace (temp file + commit), same convention as the Python side
    QSaveFile out(registryPath());
    if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        return false;
    }
    out.write(QJsonDocument(root).toJson(QJsonDocument::Indented));
    return out.commit();
}

} // namespace NatronLiveLink

NATRON_NAMESPACE_EXIT
