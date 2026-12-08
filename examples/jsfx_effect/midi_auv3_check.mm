// SPDX-License-Identifier: Apache-2.0
#import <AudioToolbox/AudioToolbox.h>
#import <AudioToolbox/AUAudioUnitImplementation.h>
#import <AVFoundation/AVFoundation.h>

#include "midi_fixture.hpp"
#include <algorithm>
#include <cstddef>
#include <iostream>

@interface CellAUv3Effect : AUAudioUnit
@end

namespace {
struct RenderTrace {
    struct Entry {
        AUEventSampleTime frame{};
        unsigned type{}, port{}, size{};
        std::array<std::uint8_t, 16> bytes{};
    };
    struct Delivery {
        AUEventSampleTime time{};
        NSInteger bytes{};
        OSStatus status{};
    };
    std::array<Entry, 16> entries{};
    std::array<Delivery, 16> deliveries{};
    std::array<float, 3> leftSamples{};
    std::size_t count{}, deliveryCount{};
    UInt32 timeFlags{};
    bool byteCallbackAvailable{};

    void print() const {
        std::cerr << "AU time flags " << timeFlags << ", byte output callback " << byteCallbackAvailable
                  << ", adapter sends " << deliveryCount << ", left samples "
                  << leftSamples[0] << ' ' << leftSamples[1] << ' ' << leftSamples[2] << '\n';
        for (const auto& delivery : std::span(deliveries).first(deliveryCount))
            std::cerr << "  AU output callback time " << delivery.time << " length " << delivery.bytes
                      << " returned " << delivery.status << '\n';
        std::cerr << "AU render input (" << count << ")\n";
        for (const auto& entry : std::span(entries).first(count)) {
            std::cerr << "  frame " << entry.frame << " type " << entry.type << " port " << entry.port
                      << " size " << entry.size << ':';
            for (const auto byte : std::span(entry.bytes).first(std::min<std::size_t>(entry.size, entry.bytes.size())))
                std::cerr << ' ' << std::hex << unsigned(byte);
            std::cerr << std::dec << '\n';
        }
    }
};
}

@interface CellScriptBankProbe : CellAUv3Effect {
@public
    RenderTrace* trace;
}
@end

@implementation CellScriptBankProbe
- (AUMIDIOutputEventBlock)MIDIOutputEventBlock {
    const auto callback = [super MIDIOutputEventBlock];
    const auto output = trace;
    if (!output) return callback;
    output->byteCallbackAvailable = callback != nil;
    if (!callback) return nil;
    return ^OSStatus(AUEventSampleTime time, std::uint8_t cable, NSInteger size, const std::uint8_t* bytes) {
        const auto status = callback(time, cable, size, bytes);
        if (output->deliveryCount < output->deliveries.size())
            output->deliveries[output->deliveryCount++] = {time, size, status};
        return status;
    };
}

- (AUInternalRenderBlock)internalRenderBlock {
    const auto render = [super internalRenderBlock];
    const auto output = trace;
    return ^AUAudioUnitStatus(AudioUnitRenderActionFlags* flags, const AudioTimeStamp* time,
                              AUAudioFrameCount frames, NSInteger bus, AudioBufferList* buffers,
                              const AURenderEvent* events, __unsafe_unretained AURenderPullInputBlock pull) {
        output->count = output->deliveryCount = 0;
        output->timeFlags = time->mFlags;
        for (auto* event = events; event && output->count < output->entries.size(); event = event->head.next) {
            auto& entry = output->entries[output->count++];
            entry = {};
            entry.frame = event->head.eventSampleTime - static_cast<AUEventSampleTime>(time->mSampleTime);
            entry.type = event->head.eventType;
            if (entry.type == AURenderEventMIDI || entry.type == AURenderEventMIDISysEx) {
                entry.port = event->MIDI.cable;
                entry.size = event->MIDI.length;
                const auto* bytes = reinterpret_cast<const std::uint8_t*>(&event->MIDI) + offsetof(AUMIDIEvent, data);
                std::copy_n(bytes, std::min<std::size_t>(entry.size, entry.bytes.size()), entry.bytes.begin());
            }
        }
        return render(flags, time, frames, bus, buffers, events, pull);
    };
}
@end

namespace {
using namespace cell::jsfx::test;
constexpr AudioComponentDescription description{kAudioUnitType_MusicEffect, 0x43625379, 0x43656c6c, 0, 0};

class Host {
public:
    Host(AUAudioUnit* unit, RenderTrace& trace) : unit_(unit), trace_(trace) {}

    void prepare() {
        unit_.maximumFramesToRender = frames;
        // The byte MIDI callback uses the host's default legacy protocol.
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
        trace_.leftSamples = {result.left.front(), result.left[16], result.left.back()};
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
    RenderTrace& trace_;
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
            [AUAudioUnit registerSubclass:CellScriptBankProbe.class asComponentDescription:description
                name:@"Cell: Script Bank Contract" version:1];
            NSError* error = nil;
            RenderTrace trace;
            auto* unit = [[CellScriptBankProbe alloc] initWithComponentDescription:description options:0 error:&error];
            if (!unit) throw std::runtime_error(error ? error.localizedDescription.UTF8String :
                                                       "Could not open the AUv3 script bank");
            unit->trace = &trace;
            Host host(unit, trace);
            host.prepare();
            try {
                // The public AU scheduler expects valid bytes on the published cable.
                checkBank(host, argv[2], false);
            } catch (...) {
                trace.print();
                throw;
            }
            std::cout << "PASS: AUv3 script SysEx bank and session round-trip\n";
            return 0;
        } catch (const std::exception& error) {
            std::cerr << error.what() << '\n';
            return 1;
        }
    }
}
