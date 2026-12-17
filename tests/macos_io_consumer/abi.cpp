// SPDX-License-Identifier: Apache-2.0
#define CELL_VERIFY_XCODE_TYPES
#include "../../src/macos/io_abi.hpp"

#define CELL_COREMIDI_VERIFY_LAYOUT
#include "../../framework/cmake/toolchains/macos-midi/CellCoreMidi.hpp"
namespace midi1 = cell::macos::midi1;
static_assert(sizeof(midi1::MIDIPacket) == sizeof(MIDIPacket));
static_assert(sizeof(midi1::MIDIPacketList) == sizeof(MIDIPacketList));
static_assert(offsetof(midi1::MIDIPacketList, packet) == offsetof(MIDIPacketList, packet));
static_assert(offsetof(midi1::MIDIPacket, timeStamp) == offsetof(MIDIPacket, timeStamp));
static_assert(offsetof(midi1::MIDIPacket, length) == offsetof(MIDIPacket, length));
static_assert(offsetof(midi1::MIDIPacket, data) == offsetof(MIDIPacket, data));
static_assert(sizeof(midi1::MIDIObjectAddRemoveNotification) == sizeof(MIDIObjectAddRemoveNotification));
static_assert(offsetof(midi1::MIDIObjectAddRemoveNotification, child) ==
              offsetof(MIDIObjectAddRemoveNotification, child));
static_assert(midi1::kMIDIMsgObjectRemoved == kMIDIMsgObjectRemoved);
static_assert(sizeof(midi1::ItemCount) == sizeof(ItemCount));
static_assert(sizeof(midi1::ByteCount) == sizeof(ByteCount));
