// SPDX-License-Identifier: Apache-2.0
#include "midi_fixture.hpp"

#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"

#include <cmath>
#include <iostream>

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;
using namespace cell::jsfx::test;
using TestEvent = cell::jsfx::test::Event;
using VstEvent = Steinberg::Vst::Event;

class Host {
public:
    Host(IComponent& instance, IAudioProcessor& audio) : component(instance), processor(audio) {}

    Block render(std::initializer_list<TestEvent> events, std::optional<Automation> edit = {}) {
        EventList inputs(16), outputs(16);
        for (const auto& message : events) {
            VstEvent event{};
            event.busIndex = message.port;
            event.sampleOffset = static_cast<int32>(message.frame);
            const auto& bytes = message.bytes;
            if (bytes.front() == 0xf0) {
                event.type = VstEvent::kDataEvent;
                event.data = {static_cast<uint32>(bytes.size()), DataEvent::kMidiSysEx, bytes.data()};
            } else if (bytes[0] >> 4 == 9 && bytes[2]) {
                event.type = VstEvent::kNoteOnEvent;
                event.noteOn = {static_cast<int16>(bytes[0] & 15), bytes[1], 0, bytes[2] / 127.f, 0, -1};
            } else {
                event.type = VstEvent::kNoteOffEvent;
                event.noteOff = {static_cast<int16>(bytes[0] & 15), bytes[1], bytes[2] / 127.f, -1, 0};
            }
            require(inputs.addEvent(event) == kResultOk, "Could not queue a VST3 event");
        }
        ParameterChanges automation(1);
        if (edit) {
            int32 index{}, point{};
            auto* queue = automation.addParameterData(1, index);
            require(queue && queue->addPoint(edit->frame, edit->normalized, point) == kResultOk,
                    "Could not queue VST3 automation");
        }

        Block result;
        std::array<float, frames> left{}, right{};
        left.fill(.25f);
        right.fill(-.5f);
        float* inChannels[]{left.data(), right.data()};
        float* outChannels[]{result.left.data(), result.right.data()};
        AudioBusBuffers in{}, out{};
        in.numChannels = out.numChannels = 2;
        in.channelBuffers32 = inChannels;
        out.channelBuffers32 = outChannels;
        ProcessData data{};
        data.processMode = kRealtime;
        data.symbolicSampleSize = kSample32;
        data.numSamples = frames;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &in;
        data.outputs = &out;
        data.inputEvents = &inputs;
        data.outputEvents = &outputs;
        data.inputParameterChanges = &automation;
        require(processor.process(data) == kResultOk, "VST3 processing failed");

        for (int32 i = 0; i < outputs.getEventCount(); ++i) {
            VstEvent event{};
            require(outputs.getEvent(i, event) == kResultOk && event.busIndex >= 0, "Invalid VST3 output");
            TestEvent message{static_cast<std::uint32_t>(event.sampleOffset), {}, static_cast<std::uint16_t>(event.busIndex)};
            if (event.type == VstEvent::kDataEvent && event.data.type == DataEvent::kMidiSysEx)
                message.bytes.assign(event.data.bytes, event.data.bytes + event.data.size);
            else if (event.type == VstEvent::kNoteOnEvent)
                message.bytes = {static_cast<std::uint8_t>(0x90 | event.noteOn.channel),
                    static_cast<std::uint8_t>(event.noteOn.pitch),
                    static_cast<std::uint8_t>(std::lround(127 * event.noteOn.velocity))};
            else if (event.type == VstEvent::kNoteOffEvent)
                message.bytes = {static_cast<std::uint8_t>(0x80 | event.noteOff.channel),
                    static_cast<std::uint8_t>(event.noteOff.pitch),
                    static_cast<std::uint8_t>(std::lround(127 * event.noteOff.velocity))};
            else throw std::runtime_error("Unexpected VST3 output event type");
            result.events.push_back(std::move(message));
        }
        return result;
    }

    IPtr<MemoryStream> save() {
        auto stream = owned(new MemoryStream);
        require(component.getState(stream) == kResultOk && stream->getSize() > 0, "VST3 session save failed");
        return stream;
    }

    void load(const IPtr<MemoryStream>& stream) {
        require(stream->seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk &&
                component.setState(stream) == kResultOk, "VST3 session reload failed");
    }

private:
    IComponent& component;
    IAudioProcessor& processor;
};
}

int main(int argc, char** argv) try {
    require(argc == 2 || (argc == 4 && std::string_view(argv[2]) == "--dump"),
            "Expected a VST3 module and optional --dump path");
    const auto* dump = argc == 4 ? argv[3] : nullptr;
    std::string error;
    auto module = VST3::Hosting::Module::create(argv[1], error);
    if (!module) throw std::runtime_error(error);
    auto host = owned(new HostApplication);
    const auto& factory = module->getFactory();
    factory.setHostContext(host.get());
    PluginContextFactory::instance().setPluginContext(host.get());
    struct Context {
        const VST3::Hosting::PluginFactory& factory;
        ~Context() {
            PluginContextFactory::instance().setPluginContext(nullptr);
            factory.setHostContext(nullptr);
        }
    } context{factory};

    for (const auto& info : factory.classInfos()) {
        if (info.category() != kVstAudioEffectClass) continue;
        PlugProvider provider(factory, info, true);
        require(provider.initialize(), "Could not initialize the JSFX VST3");
        auto component = provider.getComponentPtr();
        FUnknownPtr<IAudioProcessor> processor(component);
        require(processor, "Could not get the JSFX VST3 audio processor");
        SpeakerArrangement stereo = SpeakerArr::kStereo;
        require(processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk, "VST3 stereo setup failed");
        for (auto direction : {kInput, kOutput})
            require(component->activateBus(kAudio, direction, 0, true) == kResultOk &&
                    component->activateBus(kEvent, direction, 0, true) == kResultOk, "VST3 bus setup failed");
        ProcessSetup setup{kRealtime, kSample32, frames, sampleRate};
        require(processor->setupProcessing(setup) == kResultOk, "VST3 process setup failed");

        struct Activation {
            IComponent& component;
            IAudioProcessor& processor;
            bool active{}, processing{};
            ~Activation() {
                if (processing) processor.setProcessing(false);
                if (active) component.setActive(false);
            }
        } activation{*component, *processor};
        activation.active = component->setActive(true) == kResultOk;
        require(activation.active, "VST3 activation failed");
        activation.processing = processor->setProcessing(true) == kResultOk;
        require(activation.processing, "VST3 process start failed");
        Host fixture(*component, *processor);
        if (dump) checkBank(fixture, dump);
        else checkVelocity(fixture);
        std::cout << (dump ? "PASS: VST3 script SysEx bank and session round-trip\n" :
                                  "PASS: VST3 JSFX MIDI velocity and sample-aligned automation\n");
        return 0;
    }
    throw std::runtime_error("Missing VST3 audio effect");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
