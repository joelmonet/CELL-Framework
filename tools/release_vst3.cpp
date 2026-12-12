// SPDX-License-Identifier: Apache-2.0
#include <cell/audio_file.hpp>
#include <cell/files.hpp>
#include <cell/json.hpp>
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivsteditcontroller.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "pluginterfaces/vst/ivstunits.h"
#include "public.sdk/source/common/memorystream.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#include "public.sdk/source/vst/utility/stringconvert.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <filesystem>
#include <iostream>
#include <optional>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace {
namespace fs = std::filesystem;
namespace json = cell::json;
namespace hosting = VST3::Hosting;
using namespace Steinberg;
using namespace Steinberg::Vst;
using V = json::Value;
using O = V::Object;
using A = V::Array;
using cell::File;
constexpr ParamID gainId = cell::stableId("gain");
constexpr int32 blockFrames = 128;
constexpr unsigned slotsPerBank = 6, programCount = slotsPerBank * slotsPerBank;
constexpr char schema[] = "cell.vst3-release-baseline.v1";
constexpr std::size_t maxStateBytes = 128 * 1024 * 1024;

void require(bool condition, std::string_view reason) {
    if (!condition) throw std::runtime_error(std::string(reason));
}

V readJson(const File& path) {
    const auto bytes = cell::files::readBounded(path.nativePath(), 8 * 1024 * 1024);
    return json::read({reinterpret_cast<const char*>(bytes.data()), bytes.size()});
}

void writeJson(const File& path, const V& data) {
    const auto text = json::write(data);
    cell::files::atomicWrite(path.nativePath(), std::as_bytes(std::span(text)));
}

std::string utf8Path(const fs::path& path) {
    const auto text = path.u8string();
    return {reinterpret_cast<const char*>(text.data()), text.size()};
}

class Module {
public:
    Module(const fs::path& binary, const fs::path& bundle) : host(owned(new HostApplication)) {
        require(fs::is_regular_file(binary), "The release VST3 module does not exist");
        require(!bundle.empty(), "The release VST3 bundle path is missing");
        std::string error;
        module = hosting::Module::create(utf8Path(bundle), error);
        require(bool(module), error.empty() ? "Could not load the release VST3 bundle" : error);
        auto classes = factory().classInfos();
        const auto effect = std::ranges::find(classes, kVstAudioEffectClass, &hosting::ClassInfo::category);
        require(effect != classes.end() &&
                std::ranges::count(classes, kVstAudioEffectClass, &hosting::ClassInfo::category) == 1,
                "The BankedTrim release host needs exactly one VST3 audio effect class");
        processor = *effect;
        for (const auto& item : classes)
            require(classIds.emplace(item.ID().toString(), V(item.category())).second,
                    "VST3 factory returned duplicate class IDs");
        factory().setHostContext(host.get());
        PluginContextFactory::instance().setPluginContext(host.get());
    }

    Module(const Module&) = delete;
    Module& operator=(const Module&) = delete;

    ~Module() {
        PluginContextFactory::instance().setPluginContext(nullptr);
        factory().setHostContext(nullptr);
    }

    const hosting::PluginFactory& factory() const { return module->getFactory(); }

    IPtr<HostApplication> host;
    hosting::Module::Ptr module;
    hosting::ClassInfo processor;
    O classIds;
};

struct Plugin {
    explicit Plugin(const Module& module) : provider(module.factory(), module.processor, true) {
        require(provider.initialize(), "Could not initialize the VST3 processor and controller");
        component = provider.getComponentPtr();
        controller = provider.getControllerPtr();
        processor = FUnknownPtr<IAudioProcessor>(component);
        units = FUnknownPtr<IUnitInfo>(controller);
        require(component && controller && processor && units, "BankedTrim VST3 needs a separate program controller");
    }

    void load(const File& path) const {
        auto bytes = cell::files::readBounded(path.nativePath(), maxStateBytes);
        require(!bytes.empty(), "The released VST3 component state is empty");
        auto stream = owned(new MemoryStream(bytes.data(), static_cast<TSize>(bytes.size())));
        require(component->setState(stream) == kResultOk, "VST3 processor rejected the released state");
        require(stream->seek(0, IBStream::kIBSeekSet, nullptr) == kResultOk &&
                controller->setComponentState(stream) == kResultOk,
                "VST3 controller rejected the released component state");
    }

    void save(const File& path) const {
        auto stream = owned(new MemoryStream);
        require(component->getState(stream) == kResultOk &&
                stream->getSize() > 0 && stream->getSize() <= static_cast<TSize>(maxStateBytes),
                "Could not save a bounded VST3 component state");
        cell::files::atomicWrite(path.nativePath(), std::as_bytes(std::span(
            stream->getData(), static_cast<std::size_t>(stream->getSize()))));
    }

    PlugProvider provider;
    IPtr<IComponent> component;
    IPtr<IEditController> controller;
    FUnknownPtr<IAudioProcessor> processor;
    FUnknownPtr<IUnitInfo> units;
};

std::string controllerId(const Module& module, const Plugin& plugin) {
    TUID cid{};
    require(plugin.component->getControllerClassId(cid) == kResultOk, "VST3 controller class ID is missing");
    const auto id = VST3::UID::fromTUID(cid).toString();
    require(module.classIds.contains(id) && module.classIds.at(id).text() == kVstComponentControllerClass,
            "VST3 processor points outside the factory controller classes");
    return id;
}

V parameterInfo(const ParameterInfo& field, const IPtr<IEditController>& controller) {
    return V(O{{"title", V(StringConvert::convert(field.title, 128))},
               {"unit", V(StringConvert::convert(field.units, 128))}, {"flags", V(field.flags)},
               {"unit_id", V(field.unitId)}, {"step_count", V(field.stepCount)},
               {"default_normalized", V(field.defaultNormalizedValue)},
               {"plain_minimum", V(controller->normalizedParamToPlain(field.id, 0.))},
               {"plain_maximum", V(controller->normalizedParamToPlain(field.id, 1.))}});
}

struct Parameters {
    ParamID program{};
    V mapping;
    V catalog;
};

Parameters parameters(const Plugin& plugin) {
    O mapping, catalog;
    std::optional<ParameterInfo> program;
    const auto count = plugin.controller->getParameterCount();
    require(count > 0 && count <= 4096, "Invalid VST3 parameter count");
    std::set<ParamID> ids;
    for (int32 index = 0; index < count; ++index) {
        ParameterInfo field{};
        require(plugin.controller->getParameterInfo(index, field) == kResultOk &&
                ids.insert(field.id).second, "Could not enumerate unique VST3 parameters");
        if (field.flags & ParameterInfo::kIsHidden) continue;
        if (field.flags & ParameterInfo::kIsProgramChange) {
            require(!program, "VST3 exposes more than one visible program parameter");
            program = field;
        }
        mapping.emplace(std::to_string(field.id), parameterInfo(field, plugin.controller));
    }
    const auto gain = mapping.find(std::to_string(gainId));
    require(program && program->id != gainId && gain != mapping.end() &&
            (static_cast<int32>(*gain->second["flags"].number()) & ParameterInfo::kCanAutomate) &&
            !(static_cast<int32>(*gain->second["flags"].number()) & ParameterInfo::kIsReadOnly) &&
            *gain->second["plain_minimum"].number() == -60. && *gain->second["plain_maximum"].number() == 12.,
            "The VST3 release host requires BankedTrim's visible gain and program parameters");
    ProgramListInfo list{};
    UnitInfo root{};
    require(plugin.units->getUnitCount() == 1 && plugin.units->getUnitInfo(0, root) == kResultOk &&
            plugin.units->getProgramListCount() == 1 && plugin.units->getProgramListInfo(0, list) == kResultOk &&
            root.programListId == list.id && program->id == static_cast<ParamID>(list.id) &&
            program->stepCount == programCount - 1 && list.programCount == programCount,
            "The VST3 release host requires BankedTrim's 36-slot factory list");
    for (unsigned index = 0; index < programCount; ++index) {
        String128 name{};
        require(plugin.units->getProgramName(list.id, static_cast<int32>(index), name) == kResultOk,
                "Could not read the VST3 factory program name");
        const auto key = std::to_string(index / slotsPerBank) + ":" + std::to_string(index % slotsPerBank);
        catalog.emplace(key, V(O{{"name", V(StringConvert::convert(name, 128))}, {"index", V(index)},
                                 {"list_id", V(list.id)}, {"list_name", V(StringConvert::convert(list.name, 128))}}));
    }
    return {program->id, V(std::move(mapping)), V(std::move(catalog))};
}

V describeBuses(const Plugin& plugin) {
    O ports;
    for (auto media : {kAudio, kEvent}) {
        for (auto direction : {kInput, kOutput}) {
            BusInfo bus{};
            require(plugin.component->getBusCount(media, direction) == 1 &&
                    plugin.component->getBusInfo(media, direction, 0, bus) == kResultOk &&
                    bus.busType == kMain && (media != kAudio || bus.channelCount == 2),
                    "The VST3 release host requires BankedTrim's single stereo and event buses");
            const auto name = std::string(media == kAudio ? "audio_" : "event_") +
                              (direction == kInput ? "in" : "out");
            ports.emplace(name, V(O{{"name", V(StringConvert::convert(bus.name, 128))},
                                    {"channels", V(bus.channelCount)}, {"flags", V(bus.flags)}}));
        }
    }
    return V(std::move(ports));
}

struct Audio {
    unsigned rate;
    int32 frames;
    std::array<std::vector<float>, 2> samples;

    Audio(unsigned sampleRate, int32 length) : rate(sampleRate), frames(length),
        samples{std::vector<float>(length), std::vector<float>(length)} {}
};

Audio readAudio(const File& path) {
    const auto reader = cell::audio::openAudioFile(path);
    require(bool(reader), "Could not open the released WAVE");
    const auto& info = reader->info();
    require(info.channels == 2 && info.frames > 0 && info.frames <= 4 * 1024 * 1024 &&
            info.sampleRate >= 1000 && info.sampleRate <= 768000 && std::trunc(info.sampleRate) == info.sampleRate,
            "The VST3 release fixture must be a bounded stereo WAVE");
    Audio audio(static_cast<unsigned>(info.sampleRate), static_cast<int32>(info.frames));
    const std::array planes{audio.samples[0].data(), audio.samples[1].data()};
    require(reader->read(planes.data(), planes.size(), 0, audio.frames), "Could not read the released WAVE");
    for (const auto& plane : audio.samples)
        require(std::ranges::all_of(plane, [](float sample) { return std::isfinite(sample); }),
                "The released WAVE contains non-finite samples");
    return audio;
}

void writeAudio(const File& path, const Audio& audio) {
    const auto writer = cell::audio::createWaveFile(path, {static_cast<double>(audio.rate), 2, 32, true});
    const std::array planes{static_cast<const float*>(audio.samples[0].data()),
                            static_cast<const float*>(audio.samples[1].data())};
    require(writer && writer->write(planes.data(), planes.size(), audio.frames) && writer->finish().wasOk(),
            "Could not write the VST3 release WAVE");
}

Audio stimulus() {
    Audio result(48000, 4097);
    for (int32 frame = 0; frame < result.frames; ++frame) {
        result.samples[0][frame] = static_cast<float>(frame % 127 - 63) / 128.f;
        result.samples[1][frame] = static_cast<float>(frame % 53 - 26) / 64.f;
    }
    return result;
}

class Processing {
public:
    Processing(const Plugin& plugin, unsigned rate) : plugin(plugin) {
        SpeakerArrangement stereo = SpeakerArr::kStereo;
        require(plugin.processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk &&
                plugin.processor->canProcessSampleSize(kSample32) == kResultOk,
                "Could not configure VST3 stereo float processing");
        for (auto direction : {kInput, kOutput})
            require(plugin.component->activateBus(kAudio, direction, 0, true) == kResultOk &&
                    plugin.component->activateBus(kEvent, direction, 0, true) == kResultOk,
                    "Could not activate the VST3 audio and event buses");
        ProcessSetup setup{kOffline, kSample32, blockFrames, static_cast<double>(rate)};
        require(plugin.processor->setupProcessing(setup) == kResultOk &&
                plugin.component->setActive(true) == kResultOk, "Could not activate VST3 offline processing");
        if (plugin.processor->setProcessing(true) != kResultOk) {
            plugin.component->setActive(false);
            throw std::runtime_error("Could not start VST3 offline processing");
        }
    }

    Processing(const Processing&) = delete;
    Processing& operator=(const Processing&) = delete;

    ~Processing() {
        plugin.processor->setProcessing(false);
        plugin.component->setActive(false);
    }

    void process(Audio& input, Audio& output, int32 offset, int32 count, ParameterChanges& edits) const {
        std::array in{input.samples[0].data() + offset, input.samples[1].data() + offset};
        std::array out{output.samples[0].data() + offset, output.samples[1].data() + offset};
        AudioBusBuffers inBus{}, outBus{};
        inBus.numChannels = outBus.numChannels = 2;
        inBus.channelBuffers32 = in.data();
        outBus.channelBuffers32 = out.data();
        ProcessContext transport{};
        transport.sampleRate = input.rate;
        transport.projectTimeSamples = offset;
        transport.state = ProcessContext::kPlaying;
        ProcessData data{};
        data.processMode = kOffline;
        data.symbolicSampleSize = kSample32;
        data.numSamples = count;
        data.numInputs = data.numOutputs = 1;
        data.inputs = &inBus;
        data.outputs = &outBus;
        data.inputParameterChanges = &edits;
        data.processContext = &transport;
        require(plugin.processor->process(data) == kResultOk, "VST3 offline processing failed");
    }

private:
    const Plugin& plugin;
};

void edit(ParameterChanges& edits, ParamID id, int32 sample, double normalized) {
    int32 queue{}, point{};
    auto* lane = edits.addParameterData(id, queue);
    require(lane && lane->addPoint(sample, normalized, point) == kResultOk, "Could not queue VST3 automation");
}

struct Point {
    int32 sample;
    double plain;
};

std::vector<Point> automation(const V& config, const Audio& input) {
    std::vector<Point> points;
    if (config.isNull()) {
        require(input.frames > 275, "Default VST3 automation needs at least 276 input frames");
        return {{19, 12.}, {275, -60.}};
    }
    const auto* events = config.array();
    require(events && !events->empty() && events->size() <= 4096, "Expected 1 to 4096 VST3 automation points");
    for (const auto& event : *events) {
        const auto* parameter = event["parameter"].number();
        const auto* sample = event["sample"].number();
        const auto* value = event["value"].number();
        require(parameter && *parameter == gainId && sample && *sample >= 0 && *sample < input.frames &&
                std::trunc(*sample) == *sample && (points.empty() || *sample > points.back().sample) &&
                value && *value >= -60. && *value <= 12.,
                "VST3 automation needs increasing samples on BankedTrim gain, expressed in dB");
        points.push_back({static_cast<int32>(*sample), *value});
    }
    return points;
}

V automationJson(const std::vector<Point>& points) {
    A output;
    for (const auto& point : points)
        output.emplace_back(O{{"parameter", V(gainId)}, {"sample", V(point.sample)}, {"value", V(point.plain)}});
    return V(std::move(output));
}

Audio render(const Plugin& plugin, Audio source, const std::vector<Point>& points, bool split = false) {
    Audio result(source.rate, source.frames);
    Processing processing(plugin, source.rate);
    std::size_t point = 0;
    for (int32 first = 0; first < source.frames;) {
        auto end = std::min(first + blockFrames, source.frames);
        ParameterChanges edits(1);
        while (point < points.size() && points[point].sample < end) {
            const auto& next = points[point];
            if (split && next.sample > first) {
                end = next.sample;
                break;
            }
            edit(edits, gainId, next.sample - first, plugin.controller->plainParamToNormalized(gainId, next.plain));
            ++point;
        }
        processing.process(source, result, first, end - first, edits);
        first = end;
    }
    return result;
}

void set(const Plugin& plugin, ParamID parameter, double normalized) {
    require(plugin.controller->setParamNormalized(parameter, normalized) == kResultOk,
            "Could not edit the VST3 controller parameter");
    Audio source(48000, 1), result(48000, 1);
    Processing processing(plugin, source.rate);
    ParameterChanges edits(1);
    edit(edits, parameter, 0, normalized);
    processing.process(source, result, 0, source.frames, edits);
}

V values(const Plugin& plugin, const Parameters& params) {
    const auto gain = plugin.controller->getParamNormalized(gainId);
    return V(O{{"gain_db", V(plugin.controller->normalizedParamToPlain(gainId, gain))},
               {"program_normalized", V(plugin.controller->getParamNormalized(params.program))}});
}

void preserveValues(const V& expected, const V& observed) {
    for (const auto* field : {"gain_db", "program_normalized"}) {
        const auto* previous = expected[field].number();
        const auto* current = observed[field].number();
        require(previous && current && std::abs(*previous - *current) < 1e-8,
                std::string("VST3 restored value changed: ") + field);
    }
}

void preserve(const V& expected, const V& actual, std::string_view surface) {
    require(expected.object() && actual.object(), "Invalid released VST3 identity map");
    for (const auto& [key, value] : *expected.object())
        require(json::write(value) == json::write(actual[key]), std::string(surface) + " changed: " + key);
}

struct Limits {
    double peak, rms;
};

Limits limits(const V& value) {
    const auto* peak = value["peak"].number();
    const auto* rms = value["rms"].number();
    require(peak && *peak >= 0 && rms && *rms >= 0, "Invalid VST3 render tolerances");
    return {*peak, *rms};
}

V measure(const Audio& actual, const Audio& expected, Limits limit) {
    require(actual.frames == expected.frames && actual.rate == expected.rate, "VST3 render dimensions changed");
    double peak = 0, sum = 0;
    for (std::size_t channel = 0; channel < actual.samples.size(); ++channel) {
        for (int32 frame = 0; frame < actual.frames; ++frame) {
            const auto sample = actual.samples[channel][frame];
            require(std::isfinite(sample), "VST3 offline render contains non-finite audio");
            const auto error = std::abs(static_cast<double>(sample) - expected.samples[channel][frame]);
            peak = std::max(peak, error);
            sum += error * error;
        }
    }
    const auto rms = std::sqrt(sum / (actual.frames * actual.samples.size()));
    return V(O{{"peak_absolute_error", V(peak)}, {"rms_error", V(rms)}, {"frames", V(actual.frames)},
               {"sample_rate", V(actual.rate)}, {"channels", V(actual.samples.size())},
               {"within_tolerance", V(peak <= limit.peak && rms <= limit.rms)}});
}

File stateFile(const File& root, std::size_t index) {
    return root.getChildFile("state-" + std::to_string(index) + ".bin");
}

File renderFile(const File& root, std::size_t index) {
    return root.getChildFile("render-" + std::to_string(index) + ".wav");
}

void recall(const Plugin& plugin, const Parameters& params, std::string_view key) {
    require(params.catalog[key]["index"].number(), "Unknown VST3 factory bank and slot");
    const auto index = *params.catalog[key]["index"].number();
    set(plugin, params.program, index / (programCount - 1));
}

void verifyAutomation(const Module& module, const File& state, const Audio& source,
                      const std::vector<Point>& points, const Audio& rendered) {
    Plugin split(module);
    split.load(state);
    const auto atBlockBoundaries = render(split, source, points, true);
    const auto comparison = measure(rendered, atBlockBoundaries, {1e-7, 1e-8});
    require(*comparison["within_tolerance"].boolean(),
            "VST3 automation at intra-block offsets differs from the same edits at block boundaries");
    Plugin unedited(module);
    unedited.load(state);
    const auto unchanged = render(unedited, source, {});
    require(!*measure(rendered, unchanged, {1e-7, 1e-8})["within_tolerance"].boolean(),
            "Released VST3 automation did not produce an audible change in the fixture");
}

A factoryKeys(const V& fixture) {
    const auto& config = fixture["factory_presets"];
    if (config.isNull()) return {V("2:4"), V("5:3")};
    const auto* keys = config.array();
    require(keys && !keys->empty() && keys->size() <= 32, "Declare 1 to 32 VST3 factory bank:slot keys");
    return *keys;
}

V capture(const Module& module, const File& root, const V& config) {
    Plugin identity(module);
    const auto params = parameters(identity);
    limits(config["tolerances"]);
    const auto wave = root.getChildFile("input.wav");
    if (!wave.existsAsFile()) writeAudio(wave, stimulus());
    const auto input = readAudio(wave);
    const auto points = automation(config["automation"], input);
    const auto factoryKeysToRender = factoryKeys(config);
    A cases;

    const auto save = [&](const char* kind, const char* provided, bool playAutomation) {
        Plugin original(module);
        const auto source = root.getChildFile(provided);
        if (source.existsAsFile()) original.load(source);
        else if (playAutomation)
            recall(original, params, "3:3");
        else
            recall(original, params, factoryKeysToRender.front().text());
        const auto index = cases.size();
        const auto state = stateFile(root, index);
        original.save(state);
        Plugin restored(module);
        restored.load(state);
        const auto observed = values(restored, params);
        preserveValues(values(original, params), observed);
        const auto audio = render(restored, input, playAutomation ? points : std::vector<Point>{});
        if (playAutomation) verifyAutomation(module, state, input, points, audio);
        writeAudio(renderFile(root, index), audio);
        cases.emplace_back(O{{"kind", V(kind)}, {"values", observed}});
    };
    save("session", "provided-session.bin", true);
    save("saved-preset", "provided-preset.bin", false);

    std::set<std::string> seen;
    for (const auto& value : factoryKeysToRender) {
        const std::string key(value.text());
        require(seen.insert(key).second, "Duplicate VST3 factory bank and slot");
        Plugin plugin(module);
        recall(plugin, params, key);
        writeAudio(renderFile(root, cases.size()), render(plugin, input, {}));
        cases.emplace_back(O{{"kind", V("factory-preset")}, {"key", V(key)}, {"values", values(plugin, params)}});
    }

    return V(O{{"schema", V(schema)}, {"id", V(module.processor.ID().toString())},
               {"controller_id", V(controllerId(module, identity))}, {"factory_classes", V(module.classIds)},
               {"version", V(module.processor.version())}, {"mapping", params.mapping},
               {"ports", describeBuses(identity)}, {"factory_catalog", params.catalog},
               {"automation", automationJson(points)}, {"cases", V(std::move(cases))},
               {"tolerances", config["tolerances"]}});
}

bool verify(const Module& module, const File& root, O& report) {
    const auto baseline = readJson(root.getChildFile("session.json"));
    require(baseline["schema"].text() == schema, "Invalid VST3 release session baseline");
    const auto tolerance = limits(baseline["tolerances"]);
    A checks;
    const auto passed = [&](const char* name, std::size_t count) {
        checks.emplace_back(O{{"name", V(name)}, {"status", V("passed")}, {"count", V(count)}});
        report["checks"] = V(checks);
    };

    Plugin identity(module);
    report["plugin_id"] = V(module.processor.ID().toString());
    report["controller_id"] = V(controllerId(module, identity));
    report["previous_version"] = baseline["version"];
    report["candidate_version"] = V(module.processor.version());
    report["tolerances"] = baseline["tolerances"];
    require(baseline["id"].text() == report["plugin_id"].text() &&
            baseline["controller_id"].text() == report["controller_id"].text(),
            "Released VST3 processor or controller class ID changed");
    preserve(baseline["factory_classes"], V(module.classIds), "Released VST3 factory class");
    passed("plug-in-id", 2);
    const auto params = parameters(identity);
    preserve(baseline["mapping"], params.mapping, "Released VST3 parameter mapping");
    passed("parameter-mappings", baseline["mapping"].object()->size());
    require(json::write(baseline["ports"]) == json::write(describeBuses(identity)), "Released VST3 bus layout changed");
    passed("audio-layout", 1);
    preserve(baseline["factory_catalog"], params.catalog, "Released VST3 factory catalog");
    passed("factory-catalog", baseline["factory_catalog"].object()->size());

    const auto input = readAudio(root.getChildFile("input.wav"));
    const auto points = automation(baseline["automation"], input);
    const auto* cases = baseline["cases"].array();
    require(cases && cases->size() >= 3 && cases->size() <= 34 &&
            cases->at(0)["kind"].text() == "session" && cases->at(1)["kind"].text() == "saved-preset",
            "Invalid VST3 release render cases");

    bool success = true;
    A results;
    for (std::size_t index = 0; index < cases->size(); ++index) {
        Plugin plugin(module);
        const auto& fixture = (*cases)[index];
        const auto kind = fixture["kind"].text();
        if (index < 2) plugin.load(stateFile(root, index));
        else {
            require(kind == "factory-preset", "Invalid VST3 factory preset case");
            recall(plugin, params, fixture["key"].text());
        }
        preserveValues(fixture["values"], values(plugin, params));
        const auto audio = render(plugin, input, index == 0 ? points : std::vector<Point>{});
        if (index == 0) {
            verifyAutomation(module, stateFile(root, index), input, points, audio);
            passed("automation", points.size());
        }
        auto result = *measure(audio, readAudio(renderFile(root, index)), tolerance).object();
        success &= *result.at("within_tolerance").boolean();
        result.emplace("kind", V(std::string(kind)));
        if (index >= 2) result.emplace("factory_key", fixture["key"]);
        results.emplace_back(std::move(result));
        report["renders"] = V(results);
    }
    passed("saved-session", 1);
    passed("preset-recall", cases->size() - 1);
    return success;
}

int run(const std::vector<fs::path>& args) try {
    require(args.size() == 6 && (args[1] == "capture" || args[1] == "verify"),
            "Usage: cell-release-vst3 capture|verify MODULE BUNDLE BASELINE FIXTURE_OR_REPORT");
    const File root(args[4]);
    if (args[1] == "capture") {
        const Module module(args[2], args[3]);
        writeJson(root.getChildFile("session.json"), capture(module, root, readJson(File(args[5]))));
        return 0;
    }

    O report;
    bool success = false;
    try {
        const Module module(args[2], args[3]);
        success = verify(module, root, report);
        if (!success) report["error"] = V("Offline VST3 render exceeds the released tolerances");
    } catch (const std::exception& error) {
        report["error"] = V(error.what());
    }
    report["status"] = V(success ? "passed" : "failed");
    writeJson(File(args[5]), V(std::move(report)));
    return success ? 0 : 1;
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
} // namespace

#if defined(_WIN32)
int wmain(int argc, wchar_t** argv) {
#else
int main(int argc, char** argv) {
#endif
    return run(std::vector<fs::path>(argv, argv + argc));
}
