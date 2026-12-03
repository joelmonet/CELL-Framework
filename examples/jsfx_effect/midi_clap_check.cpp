// Original Cell Framework implementation; see LICENSE.
#include <cell/dynamic_library.hpp>
#include <clap/clap.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool condition, const char* message) {
    if (!condition) throw std::runtime_error(message);
}

clap_event_midi_t midi(std::uint32_t frame, std::uint8_t status, std::uint8_t data1,
                      std::uint8_t data2, std::uint16_t port = 0) {
    return {{sizeof(clap_event_midi_t), frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0},
            port, {status, data1, data2}};
}

struct CapturedMidi {
    std::array<clap_event_midi_t, 16> events{};
    std::size_t count{};
};
}

int main(int argc, char** argv) try {
    require(argc == 3, "Expected the CLAP module and entry path");
    cell::DynamicLibrary library;
    require(library.open(argv[1]), "Could not load the JSFX CLAP module");
    const auto* entry = static_cast<const clap_plugin_entry_t*>(library.getFunction("clap_entry"));
    require(entry && entry->init(argv[2]), "Could not initialize the CLAP entry");
    struct EntryLifetime {
        const clap_plugin_entry_t* entry;
        ~EntryLifetime() { entry->deinit(); }
    } entryLifetime{entry};
    const auto* factory = static_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    require(factory && factory->get_plugin_count(factory) == 1, "Missing JSFX CLAP factory");
    const auto host = clap_host_t{CLAP_VERSION, nullptr, "CELL JSFX fixture host", "Cell", "", "1",
        [](const clap_host_t*, const char*) -> const void* { return nullptr; },
        [](const clap_host_t*) {}, [](const clap_host_t*) {}, [](const clap_host_t*) {}};
    const auto* plugin = factory->create_plugin(factory, &host, "org.cellframework.example.jsfx.midivelocity");
    require(plugin != nullptr, "The JSFX plug-in ID changed");
    struct PluginLifetime {
        const clap_plugin_t* plugin;
        bool active{}, processing{};
        ~PluginLifetime() {
            if (processing) plugin->stop_processing(plugin);
            if (active) plugin->deactivate(plugin);
            plugin->destroy(plugin);
        }
    } lifetime{plugin};
    require(plugin->init(plugin), "Could not initialize the JSFX processor");

    const auto* ports = static_cast<const clap_plugin_note_ports_t*>(
        plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS));
    clap_note_port_info_t port{};
    require(ports && ports->count(plugin, true) == 1 && ports->count(plugin, false) == 1 &&
            ports->get(plugin, 0, true, &port) && port.supported_dialects == CLAP_NOTE_DIALECT_MIDI &&
            ports->get(plugin, 0, false, &port) && port.supported_dialects == CLAP_NOTE_DIALECT_MIDI,
            "CLAP did not expose the JSFX MIDI input and output");

    lifetime.active = plugin->activate(plugin, 48000, 1, 64);
    require(lifetime.active, "Could not activate the JSFX processor");
    lifetime.processing = plugin->start_processing(plugin);
    require(lifetime.processing, "Could not start the JSFX processor");

    const auto first = midi(3, 0x92, 60, 93);
    const auto foreign = midi(5, 0x92, 64, 80, 1);
    const clap_event_param_value_t edit{
        {sizeof(clap_event_param_value_t), 16, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0},
        1, nullptr, -1, -1, -1, -1, 50};
    const auto second = midi(16, 0x92, 61, 93);
    const auto program = midi(19, 0xc2, 4, 0);
    const auto release = midi(19, 0x82, 60, 31);
    const auto zero = midi(40, 0x92, 61, 0);
    std::array incoming{&first.header, &foreign.header, &edit.header, &second.header,
                              &program.header, &release.header, &zero.header};
    const clap_input_events_t input{&incoming,
        [](const clap_input_events_t* list) -> std::uint32_t {
            return static_cast<const decltype(incoming)*>(list->ctx)->size();
        },
        [](const clap_input_events_t* list, std::uint32_t index) {
            return (*static_cast<const decltype(incoming)*>(list->ctx))[index];
        }};
    CapturedMidi captured;
    const clap_output_events_t output{&captured,
        [](const clap_output_events_t* list, const clap_event_header_t* header) {
            auto& result = *static_cast<CapturedMidi*>(list->ctx);
            if (header->space_id != CLAP_CORE_EVENT_SPACE_ID || header->type != CLAP_EVENT_MIDI ||
                header->size != sizeof(clap_event_midi_t) || result.count >= result.events.size()) return false;
            result.events[result.count++] = *reinterpret_cast<const clap_event_midi_t*>(header);
            return true;
        }};

    std::array<float, 64> left{}, right{}, renderedLeft{}, renderedRight{};
    left.fill(0.25f);
    right.fill(-0.5f);
    float* inChannels[]{left.data(), right.data()};
    float* outChannels[]{renderedLeft.data(), renderedRight.data()};
    const clap_audio_buffer_t in{inChannels, nullptr, 2};
    clap_audio_buffer_t out{outChannels, nullptr, 2};
    clap_process_t block{0, 64, nullptr, &in, &out, 1, 1, &input, &output};
    require(plugin->process(plugin, &block) != CLAP_PROCESS_ERROR, "Host processing failed");

    const std::array expected{first, midi(16, 0x92, 61, 47), program, release, zero};
    require(captured.count == expected.size(), "JSFX emitted an unexpected event count");
    for (std::size_t i = 0; i < expected.size(); ++i) {
        const auto& sent = captured.events[i];
        const auto& want = expected[i];
        require(sent.port_index == 0 && sent.header.time == want.header.time &&
                std::equal(sent.data, sent.data + 3, want.data),
                "JSFX changed MIDI bytes, ordering, or sample position");
    }
    require(renderedLeft == left && renderedRight == right, "The MIDI effect altered the audio");
    block.steady_time += block.frames_count;
    block.in_events = nullptr;
    captured.count = 0;
    require(plugin->process(plugin, &block) != CLAP_PROCESS_ERROR && captured.count == 0,
            "JSFX replayed MIDI from the previous block");
    std::cout << "PASS: JSFX MIDI velocity, note releases, port filtering, and sample-aligned automation over CLAP\n";
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
