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

#ifndef NATRON_ENGINE_DEV_LIVELINK_LIVELINKPROTOCOL_H
#define NATRON_ENGINE_DEV_LIVELINK_LIVELINKPROTOCOL_H

// LiveLink shared-memory stream protocol v1, shared with the Blender addon
// (Natron/tools/livelink/blender_addon) — keep in sync with PROTOCOL.md.
//
// Layout (all little-endian):
//   [0 .. 256)   header
//   [256 .. 256 + 3*slotStride)   pixel slots
//
// Publication (single writer, N readers, never blocking):
//   writer: claim a slot with state FREE (or stale READING) -> WRITING ->
//           write pixels + markers -> READABLE -> published_slot = slot ->
//           seq += 1  (seq written LAST, it is the commit point)
//   reader: s0 = seq; slot = published_slot; if slot_state == READABLE ->
//           mark READING (+ lease ms) -> copy -> mark FREE ->
//           accept only if seq and published_slot unchanged.

#include <cstdint>

namespace NatronLiveLink {

enum ProtocolConstants
{
    kMagic = 0x4E4C4C31u,      // "NLL1"
    kProtoVersion = 1,
    kHeaderSize = 256,
    kSlotCount = 3,
};

enum PixelFormatEnum
{
    kFormatRGBA8 = 0,          // 4 bytes/px, display-referred (sRGB device encoding)
    kFormatRGBA16 = 1,         // 4 x 16-bit unsigned int
    kFormatRGBA16F = 2,        // 4 x 16-bit float (half)
    kFormatRGBA32F = 3,        // 4 x 32-bit float
};

enum SlotStateEnum
{
    kSlotFree = 0,
    kSlotWriting = 1,
    kSlotReadable = 2,
    kSlotReading = 3,
};

// header field offsets (bytes)
enum HeaderOffsets
{
    kOffMagic = 0,             // u32
    kOffProtoVersion = 4,      // u32
    kOffHeaderSize = 8,        // u32
    kOffFormat = 12,           // u32
    kOffWidth = 16,            // u32
    kOffHeight = 20,           // u32
    kOffBytesPerPixel = 24,    // u32
    kOffSlotCount = 28,        // u32
    kOffSlotsOffset = 32,      // u64
    kOffSlotStride = 40,       // u64
    kOffSeq = 48,              // u64
    kOffPublishedSlot = 56,    // u32
    kOffSlotState = 60,        // u32 x kSlotCount
    kOffSlotLeaseMs = 72,      // u64 x kSlotCount
    kOffBlenderFrame = 96,     // u32
    kOffFpsNum = 100,          // u32
    kOffFpsDen = 104,          // u32
    kOffFrameStart = 108,      // u32
    kOffFrameEnd = 112,        // u32
    kOffSceneFlags = 116,      // u32 (bit0: scene dirty)
    kOffViewTransform = 120,   // char[32]
    kOffColorSpace = 152,      // char[32]
    kOffWriterPid = 184,       // u32
    kOffScalePct = 188,        // u32 (100 = full res)
    kOffHeartbeatMs = 192,     // u64 writer wall clock (UTC ms)
    kOffSessionId = 200,       // char[40]
};

enum SceneFlagBits
{
    kSceneFlagDirty = 1u << 0,
};

static inline std::uint32_t
bytesPerPixel(std::uint32_t format)
{
    switch (format) {
        case kFormatRGBA8:  return 4;
        case kFormatRGBA16: return 8;
        case kFormatRGBA16F: return 8;
        case kFormatRGBA32F: return 16;
        default: return 0;
    }
}

static inline const char*
formatName(std::uint32_t format)
{
    switch (format) {
        case kFormatRGBA8:  return "RGBA8";
        case kFormatRGBA16: return "RGBA16";
        case kFormatRGBA16F: return "RGBA16F";
        case kFormatRGBA32F: return "RGBA32F";
        default: return "Unknown";
    }
}

// slot stride is 256-byte aligned
static inline std::uint64_t
align256(std::uint64_t x)
{
    return (x + 255u) & ~static_cast<std::uint64_t>(255u);
}

} // namespace NatronLiveLink

#endif // NATRON_ENGINE_DEV_LIVELINK_LIVELINKPROTOCOL_H
