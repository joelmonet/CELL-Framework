// SPDX-License-Identifier: Apache-2.0
#include "gain.hpp"

#include "pluginterfaces/base/ustring.h"
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstunits.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <iostream>
#include <stdexcept>

namespace {
using namespace Steinberg;
using namespace Steinberg::Vst;

constexpr auto gainId = cell::example::gainId;
constexpr int32 frames = 1024;
constexpr std::array<uint8, 8> recall{0xf0, 0x7d, 0x43, 0x47, 1, 1, 2, 0xf7};
constexpr std::array<uint8, 7> query{0xf0, 0x7d, 0x43, 0x47, 2, 1, 0xf7};
constexpr std::array<uint8, 13> dump{0xf0, 0x7d, 0x43, 0x47, 3, 1, 12, 14, 16, 18, 20, 22, 0xf7};

void require(bool ok, const char* message) {
    if (!ok) throw std::runtime_error(message);
}

struct Audio {
    std::array<float, frames> left{}, right{};
};

class Host {
public:
    Host(IComponent& component, IAudioProcessor& audio) : component_(component), audio_(audio) {
        SpeakerArrangement stereo = SpeakerArr::kStereo;
        require(audio_.setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk, "VST3 stereo setup failed");
        for (auto direction : {kInput, kOutput})
            require(component_.activateBus(kAudio, direction, 0, true) == kResultOk &&
                    component_.activateBus(kEvent, direction, 0, true) == kResultOk, "VST3 bus setup failed");
        ProcessSetup setup{kRealtime, kSample32, frames, 48000};
        require(audio_.setupProcessing(setup) == kResultOk, "VST3 process setup failed");
        require(component_.setActive(true) == kResultOk, "VST3 activation failed");
        if (audio_.setProcessing(true) != kResultOk) {
            component_.setActive(false);
            throw std::runtime_error("VST3 process start failed");
        }
    }

    ~Host() { audio_.setProcessing(false); component_.setActive(false); }

    Audio render(ParameterChanges* edits = nullptr, EventList* events = nullptr, EventList* replies = nullptr) {
        Audio dry, wet;
        dry.left.fill(.25f);
        dry.right.fill(-.5f);
        float* in[]{dry.left.data(), dry.right.data()};
        float* out[]{wet.left.data(), wet.right.data()};
        AudioBusBuffers input{}, output{};
        input.numChannels = output.numChannels = 2;
        input.channelBuffers32 = in;
        output.channelBuffers32 = out;
        ProcessData data{};
        data.processMode = kRealtime;
        data.symbolicSampleSize = kSample32;
        data.numSamples = frames;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &input;
        data.outputs = &output;
        data.inputParameterChanges = edits;
        data.inputEvents = events;
        data.outputEvents = replies;
        require(audio_.process(data) == kResultOk, "VST3 processing failed");
        return wet;
    }

private:
    IComponent& component_;
    IAudioProcessor& audio_;
};

void edit(ParameterChanges& changes, ParamID parameter, int32 frame, double value) {
    int32 queue{}, index{};
    auto* points = changes.addParameterData(parameter, queue);
    require(points && points->addPoint(frame, value, index) == kResultOk, "Could not queue a VST3 parameter edit");
}

void sysEx(EventList& list, int32 frame, std::span<const uint8> bytes) {
    Event event{};
    event.type = Event::kDataEvent;
    event.sampleOffset = frame;
    event.data = {static_cast<uint32>(bytes.size()), DataEvent::kMidiSysEx, bytes.data()};
    require(list.addEvent(event) == kResultOk, "Could not queue a VST3 SysEx event");
}

void expectGain(const Audio& block, double db) {
    const double amplitude = std::pow(10., db / 20.);
    require(std::abs(block.left.back() - .25 * amplitude) < 1e-7 &&
            std::abs(block.right.back() + .5 * amplitude) < 1e-7, "Banked VST3 rendered the wrong gain");
}

void check(const VST3::Hosting::PluginFactory& factory, const VST3::Hosting::ClassInfo& info) {
    PlugProvider provider(factory, info, true);
    require(provider.initialize(), "Could not initialize BankedTrim VST3");
    auto component = provider.getComponentPtr();
    auto controller = provider.getControllerPtr();
    FUnknownPtr<IAudioProcessor> audio(component);
    FUnknownPtr<IUnitInfo> units(controller);
    require(audio && units, "Missing BankedTrim VST3 audio processor or program interface");

    ParameterInfo program{}, gain{};
    for (int32 index = 0; index < controller->getParameterCount(); ++index) {
        ParameterInfo field{};
        if (controller->getParameterInfo(index, field) != kResultOk) continue;
        if (field.id == gainId) gain = field;
        if (field.flags & ParameterInfo::kIsProgramChange) program = field;
    }
    require(gain.id == gainId && (gain.flags & ParameterInfo::kCanAutomate), "Gain identity or automation changed");
    ProgramListInfo list{};
    UnitInfo root{};
    require(units->getUnitCount() == 1 && units->getUnitInfo(0, root) == kResultOk &&
            units->getProgramListCount() == 1 && units->getProgramListInfo(0, list) == kResultOk &&
            root.programListId == list.id && program.id == static_cast<ParamID>(list.id) &&
            program.stepCount == 35 && list.programCount == 36, "Missing 36 BankedTrim factory programs");
    require(std::abs(program.defaultNormalizedValue - 30. / 35.) < 1e-8,
            "Factory selector default does not match default gain");
    for (int32 index = 0; index < list.programCount; ++index) {
        String128 text{};
        char name[128]{};
        const auto expected = std::string("Bank ") + char('A' + index / 6) + " / " +
                              std::to_string(-60 + 2 * index) + " dB Trim";
        require(units->getProgramName(list.id, index, text) == kResultOk, "Could not read a factory program name");
        UString(text, 128).toAscii(name, 128);
        require(name == expected, "Unexpected factory program bank or slot");
    }

    auto state = owned(new MemoryStream);
    {
        Host fixture(*component, *audio);
        ParameterChanges select(1);
        edit(select, program.id, 0, 16. / 35.);
        expectGain(fixture.render(&select), -28.);
        require(component->getState(state) == kResultOk && state->getSize() > 0, "Could not save recalled preset");

        EventList input(3), output(3);
        auto foreign = recall;
        foreign[1] = 0x7e;
        sysEx(input, 4, foreign);
        expectGain(fixture.render(nullptr, &input, &output), -28.);
        require(output.getEventCount() == 0, "Foreign SysEx triggered a BankedTrim reply");
        input.clear();
        sysEx(input, 7, recall);
        sysEx(input, 19, query);
        expectGain(fixture.render(nullptr, &input, &output), -44.);
        Event reply{};
        require(output.getEventCount() == 1 && output.getEvent(0, reply) == kResultOk &&
                reply.type == Event::kDataEvent && reply.data.type == DataEvent::kMidiSysEx &&
                reply.busIndex == 0 && reply.sampleOffset == 19 && reply.data.size == dump.size() &&
                reply.data.bytes && std::equal(dump.begin(), dump.end(), reply.data.bytes),
                "BankedTrim VST3 SysEx output differs in bytes, port or sample offset");

        ParameterChanges automation(2);
        edit(automation, gainId, 8, (60. - 6.) / 72.);
        edit(automation, program.id, 8, 16. / 35.);
        auto block = fixture.render(&automation);
        require(block.left[0] == block.left[7] && block.left[8] > block.left[7],
                "Gain automation arrived outside its VST3 sample offset");
        expectGain(block, -6.);
    }

    require(state->seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk &&
            component->setState(state) == kResultOk &&
            state->seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk &&
            controller->setComponentState(state) == kResultOk, "Could not restore saved factory preset");
    require(std::abs(controller->getParamNormalized(program.id) - 16. / 35.) < 1e-8,
            "The VST3 controller did not restore the selected factory preset");
    Host reopened(*component, *audio);
    expectGain(reopened.render(), -28.);
}
}

int main(int argc, char** argv) try {
    require(argc == 2, "Expected a BankedTrim .vst3 bundle");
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
        check(factory, info);
        std::cout << "PASS: 36 VST3 factory programs, preset recall and state restore, "
                     "sample-aligned gain automation, SysEx recall and exact bank dump\n";
        return 0;
    }
    throw std::runtime_error("Missing BankedTrim VST3 audio effect");
} catch (const std::exception& failure) {
    std::cerr << failure.what() << '\n';
    return 1;
}
