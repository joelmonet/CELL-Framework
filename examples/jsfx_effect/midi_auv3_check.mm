// SPDX-License-Identifier: Apache-2.0
#import <AudioToolbox/AudioToolbox.h>
#import <AVFoundation/AVFoundation.h>

#include "midi_fixture.hpp"
#include <algorithm>
#include <cstddef>
#include <iostream>

@interface CellAUv3Effect : AUAudioUnit
@end

namespace {
using namespace cell::jsfx::test;
constexpr AudioComponentDescription description{kAudioUnitType_MusicEffect, 0x43625379, 0x43656c6c, 0, 0};

class Host {
public:
    explicit Host(AUAudioUnit* unit) : unit_(unit) {}

    void prepare() {
        unit_.maximumFramesToRender = frames;
        unit_.hostMIDIProtocol = kMIDIProtocol_1_0;
        const auto output = &output_;
        unit_.MIDIOutputEventBlock = ^OSStatus(AUEventSampleTime time, std::uint8_t cable,
                                              NSInteger length, const std::uint8_t* bytes) {
            if (!output->block || time < output->start || time >= output->start + static_cast<AUEventSampleTime>(frames) ||
                cable != 0 || !bytes || length < 2 || length > UINT16_MAX)
                return kAudioUnitErr_InvalidPropertyValue;
            try {
                Event message{static_cast<std::uint32_t>(time - output->start), {bytes, bytes + length}, cable};
                output->block->events.push_back(std::move(message));
                return noErr;
            } catch (...) {
                return kAudioUnitErr_CannotDoInCurrentContext;
            }
        };
        render_ = unit_.renderBlock;
        scheduleMidi_ = unit_.scheduleMIDIEventBlock;
        scheduleParameter_ = unit_.scheduleParameterBlock;
        require(unit_.isMusicDeviceOrEffect && unit_.virtualMIDICableCount == 1 &&
                unit_.MIDIOutputNames.count == 1 && render_ && scheduleMidi_ && scheduleParameter_,
                "AUv3 did not expose the script's MIDI and automation interfaces");
        NSError* error = nil;
        active_ = [unit_ allocateRenderResourcesAndReturnError:&error];
        if (!active_) throw std::runtime_error(error ? error.localizedDescription.UTF8String :
                                                       "AUv3 render allocation failed");
    }

    ~Host() {
        if (active_) [unit_ deallocateRenderResources];
        unit_.MIDIOutputEventBlock = nil;
    }

    Block render(std::initializer_list<Event> events, std::optional<Automation> edit = {}) {
        if (edit) scheduleParameter_(next_ + edit->frame, 0, 1, static_cast<AUValue>(edit->plain));
        for (const auto& event : events)
            scheduleMidi_(next_ + event.frame, static_cast<std::uint8_t>(event.port),
                          static_cast<NSInteger>(event.bytes.size()), event.bytes.data());

        Block result;
        struct Buffers {
            UInt32 count;
            AudioBuffer buffers[2];
        };
        static_assert(offsetof(Buffers, buffers) == offsetof(AudioBufferList, mBuffers));
        Buffers outputs{2, {{1, sizeof(result.left), result.left.data()},
                            {1, sizeof(result.right), result.right.data()}}};
        AudioTimeStamp timestamp{};
        timestamp.mSampleTime = static_cast<Float64>(next_);
        timestamp.mFlags = kAudioTimeStampSampleTimeValid;
        AudioUnitRenderActionFlags flags{};
        const AURenderPullInputBlock pull = ^AUAudioUnitStatus(AudioUnitRenderActionFlags*,
            const AudioTimeStamp*, AUAudioFrameCount count, NSInteger bus, AudioBufferList* input) {
            if (bus != 0 || count != frames || input->mNumberBuffers != 2) return kAudioUnitErr_InvalidElement;
            for (UInt32 index = 0; index < 2; ++index) {
                const auto& channel = input->mBuffers[index];
                if (!channel.mData || channel.mDataByteSize < count * sizeof(float))
                    return kAudioUnitErr_FormatNotSupported;
                std::fill_n(static_cast<float*>(channel.mData), count, index == 0 ? .25f : -.5f);
            }
            return noErr;
        };
        output_ = {&result, next_};
        const auto status = render_(&flags, &timestamp, frames, 0, reinterpret_cast<AudioBufferList*>(&outputs), pull);
        output_ = {};
        require(status == noErr, "AUv3 processing failed");
        next_ += frames;
        return result;
    }

    NSDictionary<NSString*, id>* save() const {
        auto* state = unit_.fullState;
        require([state[@"Cell.EngineState"] isKindOfClass:NSData.class], "AUv3 session save failed");
        return state;
    }

    void load(NSDictionary<NSString*, id>* state) {
        unit_.fullState = state;
    }

private:
    struct Capture {
        Block* block{};
        AUEventSampleTime start{};
    } output_;
    AUAudioUnit* unit_;
    AURenderBlock render_{};
    AUScheduleMIDIEventBlock scheduleMidi_{};
    AUScheduleParameterBlock scheduleParameter_{};
    AUEventSampleTime next_{2048};
    bool active_{};
};
}

int main(int argc, char** argv) {
    @autoreleasepool {
        try {
            require(argc == 3 && std::string_view(argv[1]) == "--dump", "Expected --dump path");
            [AUAudioUnit registerSubclass:CellAUv3Effect.class asComponentDescription:description
                name:@"Cell: Script Bank Contract" version:1];
            NSError* error = nil;
            auto* unit = [[CellAUv3Effect alloc] initWithComponentDescription:description options:0 error:&error];
            if (!unit) throw std::runtime_error(error ? error.localizedDescription.UTF8String :
                                                       "Could not open the AUv3 script bank");
            Host host(unit);
            host.prepare();
            // The public AU scheduler expects valid bytes on the published cable.
            checkBank(host, argv[2], false);
            std::cout << "PASS: AUv3 script SysEx bank and session round-trip\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
}
