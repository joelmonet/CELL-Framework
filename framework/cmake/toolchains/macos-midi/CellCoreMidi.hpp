// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>

namespace cell::macos::midi1 {
using OSStatus = std::int32_t;
using SInt32 = std::int32_t;
using UInt32 = std::uint32_t;
using ItemCount = std::size_t;
using ByteCount = std::size_t;
using MIDIObjectRef = UInt32;
using MIDIEndpointRef = MIDIObjectRef;
using MIDIClientRef = MIDIObjectRef;
using MIDIPortRef = MIDIObjectRef;
using MIDIUniqueID = SInt32;
using MIDITimeStamp = std::uint64_t;
inline constexpr OSStatus noErr = 0;

struct MIDINotification {
    UInt32 messageID;
    UInt32 messageSize;
};
inline constexpr UInt32 kMIDIMsgObjectRemoved = 3;

struct MIDIObjectAddRemoveNotification {
    UInt32 messageID;
    UInt32 messageSize;
    MIDIObjectRef parent;
    SInt32 parentType;
    MIDIObjectRef child;
    SInt32 childType;
};

// Core MIDI can place successive MIDI 1.0 packets at unaligned addresses on
// Intel. The fixed struct size describes a packet's declared storage, not
// the stride in a variable-length list returned by the system.
struct __attribute__((packed)) MIDIPacket {
    MIDITimeStamp timeStamp;
    std::uint16_t length;
    std::uint8_t data[256];
    std::byte tailPadding[2];
};

struct alignas(4) MIDIPacketList {
    UInt32 numPackets;
    MIDIPacket packet[1];
};

static_assert(offsetof(MIDIPacket, data) == 10);
static_assert(offsetof(MIDIPacketList, packet) == 4);

inline const MIDIPacket* MIDIPacketNext(const MIDIPacket* packet) noexcept {
    auto next = reinterpret_cast<std::uintptr_t>(packet) + offsetof(MIDIPacket, data) + packet->length;
#if defined(__aarch64__) || defined(__arm64__)
    next = (next + 3u) & ~std::uintptr_t(3);
#endif
    return reinterpret_cast<const MIDIPacket*>(next);
}
}

#if !defined(CELL_COREMIDI_VERIFY_LAYOUT)
#include <CoreFoundation/CoreFoundation.h>

namespace cell::macos::midi1 {
using MIDINotifyProc = void (*)(const MIDINotification*, void*);
using MIDIReadProc = void (*)(const MIDIPacketList*, void*, void*);

extern "C" {
extern const CFStringRef kMIDIPropertyDisplayName;
extern const CFStringRef kMIDIPropertyName;
extern const CFStringRef kMIDIPropertyUniqueID;
ItemCount MIDIGetNumberOfSources();
ItemCount MIDIGetNumberOfDestinations();
MIDIEndpointRef MIDIGetSource(ItemCount index);
MIDIEndpointRef MIDIGetDestination(ItemCount index);
OSStatus MIDIObjectGetIntegerProperty(MIDIObjectRef object, CFStringRef key, SInt32* value);
OSStatus MIDIObjectGetStringProperty(MIDIObjectRef object, CFStringRef key, CFStringRef* value);
OSStatus MIDIClientCreate(CFStringRef name, MIDINotifyProc notify, void* context, MIDIClientRef* client);
OSStatus MIDIClientDispose(MIDIClientRef client);
OSStatus MIDIInputPortCreate(MIDIClientRef client, CFStringRef name, MIDIReadProc read, void* context, MIDIPortRef* port);
OSStatus MIDIOutputPortCreate(MIDIClientRef client, CFStringRef name, MIDIPortRef* port);
OSStatus MIDIPortConnectSource(MIDIPortRef port, MIDIEndpointRef source, void* context);
OSStatus MIDIPortDisconnectSource(MIDIPortRef port, MIDIEndpointRef source);
OSStatus MIDIPortDispose(MIDIPortRef port);
MIDIPacket* MIDIPacketListInit(MIDIPacketList* list);
MIDIPacket* MIDIPacketListAdd(MIDIPacketList* list, ByteCount listSize, MIDIPacket* current,
                             MIDITimeStamp time, ByteCount count, const std::uint8_t* data);
OSStatus MIDISend(MIDIPortRef port, MIDIEndpointRef destination, const MIDIPacketList* list);
}
}
#endif
