// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cell/dynamic_library.hpp>
#include <cstddef>
#include <cstdint>
#include <stdexcept>

// The subset of the public macOS C ABI needed by these adapters. The native
// check below verifies sizes, offsets, selectors and signatures against Xcode.
#if defined(CELL_VERIFY_XCODE_TYPES)
#include <CoreAudio/CoreAudio.h>
#include <CoreFoundation/CoreFoundation.h>
#include <CoreMIDI/CoreMIDI.h>
#include <type_traits>
#endif

struct __CFString;
struct __CFAllocator;

namespace cell::macos {
using UInt = std::uint32_t;
using Status = std::int32_t;

constexpr UInt fourCC(char a, char b, char c, char d) noexcept {
    return (UInt(a) << 24) | (UInt(b) << 16) | (UInt(c) << 8) | UInt(d);
}
inline constexpr UInt global = fourCC('g', 'l', 'o', 'b');
inline constexpr UInt input = fourCC('i', 'n', 'p', 't');
inline constexpr UInt output = fourCC('o', 'u', 't', 'p');
inline constexpr UInt streams = fourCC('s', 't', 'm', '#');
inline constexpr UInt virtualFormat = fourCC('s', 'f', 'm', 't');
inline constexpr UInt nominalRate = fourCC('n', 's', 'r', 't');
inline constexpr UInt bufferFrames = fourCC('f', 's', 'i', 'z');
inline constexpr UInt defaultInput = fourCC('d', 'I', 'n', ' ');
inline constexpr UInt defaultOutput = fourCC('d', 'O', 'u', 't');
inline constexpr UInt translateUid = fourCC('u', 'i', 'd', 'd');
inline constexpr UInt linearPcm = fourCC('l', 'p', 'c', 'm');
inline constexpr UInt floatFlag = 1u, bigEndian = 2u, nonInterleaved = 32u;
inline constexpr UInt systemObject = 1u, utf8 = 0x08000100;

struct Address { UInt selector, scope, element; };
struct AudioBuffer { UInt channels, bytes; void* data; };
struct BufferList { UInt count; AudioBuffer buffers[1]; };
struct TimeStamp;
struct StreamFormat {
    double rate;
    UInt format, flags, packetBytes, packetFrames, frameBytes, channels, sampleBits, reserved;
};

template <class AudioBuffers, class Timestamp>
using AudioCallback = Status (*)(UInt, const Timestamp*, const AudioBuffers*, const Timestamp*,
                                 AudioBuffers*, const Timestamp*, void*);

template <class ObjectAddress, class AudioBuffers, class Timestamp,
          class Proc = AudioCallback<AudioBuffers, Timestamp>>
struct AudioAbi {
    using Callback = Proc;
    using Create = Status (*)(UInt, Callback, void*, Callback*);
    using Transport = Status (*)(UInt, Callback);
    using Get = Status (*)(UInt, const ObjectAddress*, UInt, const void*, UInt*, void*);
    using Size = Status (*)(UInt, const ObjectAddress*, UInt, const void*, UInt*);
    using Set = Status (*)(UInt, const ObjectAddress*, UInt, const void*, UInt, const void*);
};
using Audio = AudioAbi<Address, BufferList, TimeStamp>;

using String = const __CFString*;
using CreateString = String (*)(const ::__CFAllocator*, const char*, UInt);
using Release = void (*)(const void*);
inline constexpr UInt midi2 = 2;

// Core MIDI packets are packed on four-byte boundaries.
#pragma pack(push, 4)
template <class Protocol>
struct EventList {
    Protocol protocol;
    UInt count;
    struct Packet { std::uint64_t stamp; UInt size; UInt words[64]; } packets[1];
};
#pragma pack(pop)
using Events = EventList<int>;

template <class List>
using MidiReceiver = void (^)(const List*, void*);

template <class List, class Packet, class Protocol, class Receiver = MidiReceiver<List>>
struct MidiAbi {
    using Receive = Receiver;
    using Destination = Status (*)(UInt, String, Protocol, UInt*, Receive);
    using Output = Status (*)(UInt, String, UInt*);
    using Dispose = Status (*)(UInt);
    using Init = Packet* (*)(List*, Protocol);
    using Add = Packet* (*)(List*, std::size_t, Packet*, std::uint64_t, std::size_t, const UInt*);
    using Send = Status (*)(UInt, UInt, const List*);
};
using Midi = MidiAbi<Events, Events::Packet, int>;
struct MidiNotice;
using Client = Status (*)(String, void (*)(const MidiNotice*, void*), void*, UInt*);

template <class Function>
Function load(const DynamicLibrary& library, const char* symbol) {
    if (auto address = library.getFunction(symbol)) return reinterpret_cast<Function>(address);
    throw std::runtime_error(std::string("Missing macOS I/O API: ") + symbol);
}

inline void check(Status status, const char* operation) {
    if (status) throw std::runtime_error(std::string(operation) + " failed (OSStatus " + std::to_string(status) + ")");
}

#if defined(CELL_VERIFY_XCODE_TYPES)
static_assert(sizeof(Address) == sizeof(AudioObjectPropertyAddress));
static_assert(offsetof(Address, selector) == offsetof(AudioObjectPropertyAddress, mSelector));
static_assert(offsetof(Address, scope) == offsetof(AudioObjectPropertyAddress, mScope));
static_assert(offsetof(Address, element) == offsetof(AudioObjectPropertyAddress, mElement));
static_assert(sizeof(AudioBuffer) == sizeof(::AudioBuffer));
static_assert(offsetof(AudioBuffer, channels) == offsetof(::AudioBuffer, mNumberChannels));
static_assert(offsetof(AudioBuffer, bytes) == offsetof(::AudioBuffer, mDataByteSize));
static_assert(offsetof(AudioBuffer, data) == offsetof(::AudioBuffer, mData));
static_assert(sizeof(BufferList) == sizeof(AudioBufferList));
static_assert(offsetof(BufferList, buffers) == offsetof(AudioBufferList, mBuffers));
static_assert(sizeof(StreamFormat) == sizeof(AudioStreamBasicDescription));
static_assert(offsetof(StreamFormat, frameBytes) == offsetof(AudioStreamBasicDescription, mBytesPerFrame));
static_assert(offsetof(StreamFormat, channels) == offsetof(AudioStreamBasicDescription, mChannelsPerFrame));
static_assert(global == kAudioObjectPropertyScopeGlobal && input == kAudioObjectPropertyScopeInput &&
              output == kAudioObjectPropertyScopeOutput && systemObject == kAudioObjectSystemObject);
static_assert(streams == kAudioDevicePropertyStreams && virtualFormat == kAudioStreamPropertyVirtualFormat);
static_assert(nominalRate == kAudioDevicePropertyNominalSampleRate && bufferFrames == kAudioDevicePropertyBufferFrameSize);
static_assert(defaultInput == kAudioHardwarePropertyDefaultInputDevice && defaultOutput == kAudioHardwarePropertyDefaultOutputDevice);
static_assert(translateUid == kAudioHardwarePropertyTranslateUIDToDevice && utf8 == kCFStringEncodingUTF8);
static_assert(linearPcm == kAudioFormatLinearPCM && floatFlag == kAudioFormatFlagIsFloat &&
              bigEndian == kAudioFormatFlagIsBigEndian && nonInterleaved == kAudioFormatFlagIsNonInterleaved);
// Newer SDKs annotate callbacks and some functions with nonblocking.
// Check that guarantee separately from the calling types.
using NativeAudio = AudioAbi<AudioObjectPropertyAddress, AudioBufferList, AudioTimeStamp, AudioDeviceIOProc>;
static_assert(std::is_convertible_v<AudioDeviceIOProc, AudioCallback<AudioBufferList, AudioTimeStamp>>);
static_assert(std::is_same_v<NativeAudio::Create, decltype(&AudioDeviceCreateIOProcID)>);
static_assert(std::is_same_v<NativeAudio::Transport, decltype(&AudioDeviceStart)>);
static_assert(std::is_same_v<NativeAudio::Transport, decltype(&AudioDeviceStop)>);
static_assert(std::is_same_v<NativeAudio::Transport, decltype(&AudioDeviceDestroyIOProcID)>);
static_assert(std::is_same_v<NativeAudio::Get, decltype(&AudioObjectGetPropertyData)>);
static_assert(std::is_same_v<NativeAudio::Size, decltype(&AudioObjectGetPropertyDataSize)>);
static_assert(std::is_same_v<NativeAudio::Set, decltype(&AudioObjectSetPropertyData)>);
static_assert(std::is_same_v<String, CFStringRef>);
static_assert(std::is_same_v<CreateString, decltype(&CFStringCreateWithCString)>);
static_assert(std::is_same_v<Release, decltype(&CFRelease)>);

static_assert(sizeof(Events::Packet) == sizeof(MIDIEventPacket));
static_assert(alignof(Events::Packet) == alignof(MIDIEventPacket));
static_assert(sizeof(Events) == sizeof(MIDIEventList));
static_assert(offsetof(Events, count) == offsetof(MIDIEventList, numPackets));
static_assert(offsetof(Events, packets) == offsetof(MIDIEventList, packet));
static_assert(offsetof(Events::Packet, size) == offsetof(MIDIEventPacket, wordCount));
static_assert(offsetof(Events::Packet, words) == offsetof(MIDIEventPacket, words));
static_assert(midi2 == kMIDIProtocol_2_0);
using NativeMidi = MidiAbi<MIDIEventList, MIDIEventPacket, MIDIProtocolID, MIDIReceiveBlock>;
static_assert(std::is_convertible_v<MIDIReceiveBlock, MidiReceiver<MIDIEventList>>);
static_assert(std::is_same_v<NativeMidi::Destination, decltype(&MIDIDestinationCreateWithProtocol)>);
static_assert(std::is_same_v<NativeMidi::Output, decltype(&MIDIOutputPortCreate)>);
static_assert(std::is_same_v<NativeMidi::Dispose, decltype(&MIDIPortDispose)>);
static_assert(std::is_same_v<NativeMidi::Dispose, decltype(&MIDIEndpointDispose)>);
static_assert(std::is_same_v<NativeMidi::Dispose, decltype(&MIDIClientDispose)>);
static_assert(std::is_convertible_v<decltype(&MIDIEventListInit), NativeMidi::Init>);
static_assert(std::is_convertible_v<decltype(&MIDIEventListAdd), NativeMidi::Add>);
static_assert(std::is_convertible_v<decltype(&MIDISendEventList), NativeMidi::Send>);
static_assert(std::is_same_v<Status (*)(String, MIDINotifyProc, void*, UInt*), decltype(&MIDIClientCreate)>);
#endif

}
