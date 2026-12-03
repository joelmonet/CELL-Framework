// SPDX-License-Identifier: Apache-2.0
#include "midi_fixture.hpp"
#include <cell/dynamic_library.hpp>
#include <clap/clap.h>

#include <algorithm>
#include <cstring>
#include <iostream>
#include <variant>

namespace {
using namespace cell::jsfx::test;

class Host {
public:
    explicit Host(const clap_plugin_t& instance) : plugin(instance) {}

    Block render(std::initializer_list<Event> events, std::optional<Automation> edit = {}) {
        using Input = std::variant<clap_event_midi_t, clap_event_midi_sysex_t, clap_event_param_value_t>;
        std::vector<Input> stored;
        stored.reserve(events.size() + (edit ? 1 : 0));
        if (edit)
            stored.emplace_back(clap_event_param_value_t{
                {sizeof(clap_event_param_value_t), edit->frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0},
                1, nullptr, -1, -1, -1, -1, edit->plain});
        for (const auto& event : events) {
            if (event.bytes.front() == 0xf0) {
                stored.emplace_back(clap_event_midi_sysex_t{
                    {sizeof(clap_event_midi_sysex_t), event.frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI_SYSEX, 0},
                    event.port, event.bytes.data(), static_cast<std::uint32_t>(event.bytes.size())});
            } else {
                clap_event_midi_t midi{
                    {sizeof(clap_event_midi_t), event.frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0},
                    event.port, {}};
                std::ranges::copy(event.bytes, midi.data);
                stored.emplace_back(midi);
            }
        }
        std::vector<const clap_event_header_t*> headers;
        for (const auto& event : stored)
            headers.push_back(std::visit([](const auto& e) { return &e.header; }, event));
        std::stable_sort(headers.begin(), headers.end(), [](auto* l, auto* r) { return l->time < r->time; });

        const clap_input_events_t input{&headers,
            [](const clap_input_events_t* list) -> std::uint32_t {
                return static_cast<const decltype(headers)*>(list->ctx)->size();
            },
            [](const clap_input_events_t* list, std::uint32_t index) {
                return (*static_cast<const decltype(headers)*>(list->ctx))[index];
            }};
        Block result;
        const clap_output_events_t output{&result,
            [](const clap_output_events_t* list, const clap_event_header_t* header) {
                if (header->space_id != CLAP_CORE_EVENT_SPACE_ID) return false;
                auto& captured = static_cast<Block*>(list->ctx)->events;
                try {
                    if (header->type == CLAP_EVENT_MIDI && header->size == sizeof(clap_event_midi_t)) {
                        const auto& midi = *reinterpret_cast<const clap_event_midi_t*>(header);
                        const auto size = (midi.data[0] & 0xe0) == 0xc0 ? 2 : 3;
                        Event event{header->time, {midi.data, midi.data + size}, midi.port_index};
                        if ((event.bytes[0] & 0xf0) == 0x90 && event.bytes[2] == 0) event.bytes[0] ^= 0x10;
                        captured.push_back(std::move(event));
                    } else if (header->type == CLAP_EVENT_MIDI_SYSEX && header->size == sizeof(clap_event_midi_sysex_t)) {
                        const auto& midi = *reinterpret_cast<const clap_event_midi_sysex_t*>(header);
                        captured.push_back({header->time, {midi.buffer, midi.buffer + midi.size}, midi.port_index});
                    } else return false;
                    return true;
                } catch (...) { return false; }
            }};

        std::array<float, frames> left{}, right{};
        left.fill(0.25f);
        right.fill(-0.5f);
        float* inChannels[]{left.data(), right.data()};
        float* outChannels[]{result.left.data(), result.right.data()};
        const clap_audio_buffer_t in{inChannels, nullptr, 2};
        clap_audio_buffer_t out{outChannels, nullptr, 2};
        clap_process_t block{steadyTime, frames, nullptr, &in, &out, 1, 1, &input, &output};
        require(plugin.process(&plugin, &block) != CLAP_PROCESS_ERROR, "CLAP processing failed");
        steadyTime += frames;
        return result;
    }

    std::vector<std::uint8_t> save() {
        auto* state = static_cast<const clap_plugin_state_t*>(plugin.get_extension(&plugin, CLAP_EXT_STATE));
        require(state, "CLAP session state extension is missing");
        std::vector<std::uint8_t> bytes;
        const clap_ostream_t stream{&bytes,
            [](const clap_ostream_t* s, const void* data, std::uint64_t size) -> std::int64_t {
                auto& buffer = *static_cast<decltype(bytes)*>(s->ctx);
                const auto* first = static_cast<const std::uint8_t*>(data);
                try { buffer.insert(buffer.end(), first, first + size); }
                catch (...) { return -1; }
                return static_cast<std::int64_t>(size);
            }};
        require(state->save(&plugin, &stream) && !bytes.empty(), "CLAP session save failed");
        return bytes;
    }

    void load(std::span<const std::uint8_t> bytes) {
        auto* state = static_cast<const clap_plugin_state_t*>(plugin.get_extension(&plugin, CLAP_EXT_STATE));
        const clap_istream_t stream{&bytes,
            [](const clap_istream_t* s, void* data, std::uint64_t size) -> std::int64_t {
                auto& remaining = *static_cast<decltype(bytes)*>(s->ctx);
                const auto count = std::min<std::uint64_t>(remaining.size(), size);
                if (count) std::memcpy(data, remaining.data(), count);
                remaining = remaining.subspan(count);
                return static_cast<std::int64_t>(count);
            }};
        require(state && state->load(&plugin, &stream), "CLAP session reload failed");
    }

private:
    const clap_plugin_t& plugin;
    std::int64_t steadyTime{};
};
}

int main(int argc, char** argv) try {
    require(argc == 3 || ((argc == 5 || argc == 6) && std::string_view(argv[3]) == "--dump" &&
            (argc != 6 || std::string_view(argv[5]) == "--lua")),
            "Expected a CLAP module, entry path, and optional --dump path [--lua]");
    const auto* dump = argc >= 5 ? argv[4] : nullptr;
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
    const auto* plugin = factory->create_plugin(factory, &host, (argc == 6 ? luaBankId : dump ? bankId : velocityId));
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


    Host fixture(*plugin);
    if (dump) checkBank(fixture, dump);
    else {
        checkVelocity(fixture);
        require(fixture.render({{11, {0xc2, 4}}}).events == std::vector<Event>{{11, {0xc2, 4}}},
                "CLAP changed the JSFX program change");
    }
    std::cout << (dump ? "PASS: CLAP script SysEx bank and session round-trip\n" :
                               "PASS: CLAP JSFX MIDI velocity and sample-aligned automation\n");
} catch (const std::exception& error) {
    std::cerr << error.what() << '\n';
    return 1;
}
