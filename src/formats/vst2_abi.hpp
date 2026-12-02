// SPDX-License-Identifier: Apache-2.0
#pragma once

#include <cstddef>
#include <cstdint>

// CELL's experimental 64-bit compatibility declarations. These describe
// only the binary interface used by the adapter and its host probe.
#if defined(_WIN32)
#define VSTCALLBACK __cdecl
#else
#define VSTCALLBACK
#endif

namespace cell::vst2::abi {

using VstInt16 = std::int16_t;
using VstInt32 = std::int32_t;
using VstIntPtr = std::intptr_t;

struct AEffect;
using Dispatch = VstIntPtr (VSTCALLBACK *)(AEffect*, VstInt32, VstInt32, VstIntPtr, void*, float);
using audioMasterCallback = Dispatch;
using Render = void (VSTCALLBACK *)(AEffect*, float**, float**, VstInt32);
using SetParameter = void (VSTCALLBACK *)(AEffect*, VstInt32, float);
using GetParameter = float (VSTCALLBACK *)(AEffect*, VstInt32);
using RenderDouble = void (VSTCALLBACK *)(AEffect*, double**, double**, VstInt32);

struct AEffect {
    VstInt32 magic;
    Dispatch dispatcher;
    Render process;
    SetParameter setParameter;
    GetParameter getParameter;
    VstInt32 numPrograms, numParams, numInputs, numOutputs, flags;
    VstIntPtr hostReserved[2];
    VstInt32 initialDelay;
    VstInt32 reservedQualities[2];
    float reservedRatio;
    void* object;
    void* user;
    VstInt32 uniqueID, version;
    Render processReplacing;
    RenderDouble processDoubleReplacing;
    std::byte reserved[56];
};

struct VstTimeInfo {
    double samplePos, sampleRate, nanoSeconds, ppqPos, tempo;
    double barStartPos, cycleStartPos, cycleEndPos;
    VstInt32 timeSigNumerator, timeSigDenominator;
    VstInt32 smpteOffset, smpteFrameRate, samplesToNextClock, flags;
};

struct VstEvent {
    VstInt32 type, byteSize, deltaFrames, flags;
    std::byte payload[16];
};

struct VstMidiEvent {
    VstInt32 type, byteSize, deltaFrames, flags;
    VstInt32 noteLength, noteOffset;
    std::uint8_t midiData[4];
    std::byte reserved[4];
};

struct VstEvents {
    VstInt32 numEvents;
    VstIntPtr reserved;
    VstEvent* events[2];
};

struct VstSpeakerArrangement {
    VstInt32 type, numChannels;
    std::byte speakerRecords[8][112];
};

struct VstPinProperties {
    char label[64];
    VstInt32 flags, arrangementType;
    char shortLabel[8];
    std::byte reserved[48];
};

struct ERect { VstInt16 top, left, bottom, right; };

enum HostOpcode : VstInt32 {
    audioMasterAutomate = 0, audioMasterVersion = 1, audioMasterGetTime = 7,
    audioMasterIOChanged = 13, audioMasterNeedIdle = 14, audioMasterSizeWindow = 15,
    audioMasterGetSampleRate = 16, audioMasterGetBlockSize = 17,
    audioMasterGetCurrentProcessLevel = 23, audioMasterUpdateDisplay = 42,
    audioMasterBeginEdit = 43, audioMasterEndEdit = 44
};

enum EffectOpcode : VstInt32 {
    effOpen = 0, effClose = 1, effSetProgram = 2, effGetProgram = 3, effGetProgramName = 5,
    effGetParamLabel = 6, effGetParamDisplay = 7, effGetParamName = 8,
    effSetSampleRate = 10, effSetBlockSize = 11, effMainsChanged = 12,
    effEditGetRect = 13, effEditOpen = 14, effEditClose = 15, effEditIdle = 19,
    effGetChunk = 23, effSetChunk = 24, effProcessEvents = 25, effCanBeAutomated = 26,
    effString2Parameter = 27, effGetProgramNameIndexed = 29, effGetInputProperties = 33,
    effGetOutputProperties = 34, effGetPlugCategory = 35, effSetSpeakerArrangement = 42,
    effGetEffectName = 45, effGetVendorString = 47, effGetProductString = 48,
    effGetVendorVersion = 49, effCanDo = 51, effGetTailSize = 52, effIdle = 53,
    effGetVstVersion = 58, effGetSpeakerArrangement = 69, effStartProcess = 71,
    effStopProcess = 72, effGetNumMidiInputChannels = 78, effGetNumMidiOutputChannels = 79
};

inline constexpr VstInt32 kEffectMagic = 0x56737450;
inline constexpr VstInt32 effFlagsHasEditor = 1, effFlagsCanReplacing = 1 << 4, effFlagsProgramChunks = 1 << 5;
inline constexpr VstInt32 kVstTransportPlaying = 1 << 1, kVstTransportCycleActive = 1 << 2, kVstTransportRecording = 1 << 3;
inline constexpr VstInt32 kVstPpqPosValid = 1 << 9, kVstTempoValid = 1 << 10, kVstTimeSigValid = 1 << 13;
inline constexpr VstInt32 kVstMidiType = 1, kVstProcessLevelOffline = 4, kPlugCategEffect = 1;
inline constexpr VstInt32 kSpeakerArrMono = 0, kSpeakerArrStereo = 1;
inline constexpr VstInt32 kVstPinIsActive = 1, kVstPinIsStereo = 2;
inline constexpr std::size_t kVstMaxEffectNameLen = 32, kVstMaxProgNameLen = 24, kVstMaxParamStrLen = 8;
inline constexpr std::size_t kVstMaxVendorStrLen = 64, kVstMaxProductStrLen = 64;

static_assert(sizeof(void*) == 8, "CELL's experimental VST2 ABI targets 64-bit hosts");
static_assert(sizeof(AEffect) == 192 && offsetof(AEffect, dispatcher) == 8 &&
              offsetof(AEffect, flags) == 56 && offsetof(AEffect, user) == 104 &&
              offsetof(AEffect, processReplacing) == 120);
static_assert(sizeof(VstTimeInfo) == 88 && offsetof(VstTimeInfo, flags) == 84);
static_assert(sizeof(VstEvent) == 32 && sizeof(VstMidiEvent) == 32 && offsetof(VstEvents, events) == 16);
static_assert(sizeof(VstSpeakerArrangement) == 904 && sizeof(VstPinProperties) == 128 && sizeof(ERect) == 8);

} // namespace cell::vst2::abi
