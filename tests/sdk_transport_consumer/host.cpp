// SPDX-License-Identifier: Apache-2.0
#include <algorithm>
#include <array>
#include <bit>
#include <cstdint>
#include <cmath>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>
#include "../expressive_performance.hpp"
#if CELL_TRANSPORT_CLAP
#include <clap/clap.h>
#include <clap/ext/preset-load.h>
#include <clap/factory/preset-discovery.h>
#include <cell/realtime.hpp>
#include <cstring>
#if defined(_WIN32)
#include <windows.h>
#else
#include <dlfcn.h>
#endif
#else
#include "pluginterfaces/vst/ivstaudioprocessor.h"
#include "pluginterfaces/vst/ivstprocesscontext.h"
#include "public.sdk/source/vst/hosting/eventlist.h"
#include "public.sdk/source/vst/hosting/hostclasses.h"
#include "public.sdk/source/vst/hosting/module.h"
#include "public.sdk/source/vst/hosting/parameterchanges.h"
#include "public.sdk/source/vst/hosting/plugprovider.h"
#endif
namespace {
void check(bool b, const char *why) {
  if (!b)
    throw std::runtime_error(why);
}
using Channels = std::array<std::array<float, 64>, 2>;
void output(const Channels &values, bool valid) {
  for (unsigned n = 0; n < 64; ++n)
    check(
        values[0][n] == (valid ? 137.5f : 120.f) &&
            values[1][n] == (valid ? 1.f : 0.f),
        "Actual adapter lost tempo validity, fallback or segment propagation");
}
const std::array bpms{137.5, 0., -10., std::numeric_limits<double>::quiet_NaN(),
                      std::numeric_limits<double>::infinity()};
constexpr std::uint32_t sysExFrame = 23;
constexpr auto sysExPayload = [] {
  std::array<std::uint8_t, 4099> bytes{};
  bytes.front() = 0xf0;
  bytes[1] = 0x7d;
  for (std::size_t i = 2; i < bytes.size() - 1; ++i) bytes[i] = std::uint8_t(i % 128);
  bytes.back() = 0xf7;
  return bytes;
}();

template<class Verify>
void verifyDump(const char *path, Verify verify) {
  if (!path) return;
  std::ifstream stream(path, std::ios::binary);
  if (!stream) throw std::runtime_error(std::string("Cannot open SysEx dump: ") + path);
  std::vector<std::uint8_t> message;
  std::size_t count{}, total{};
  char byte{};
  while (stream.get(byte)) {
    const auto offset = total;
    const auto invalid = [offset](std::string_view reason) {
      throw std::runtime_error("SysEx dump at byte " + std::to_string(offset) + ": " + std::string(reason));
    };
    if (static_cast<std::uint8_t>(byte) != 0xf0) invalid("expected a raw F0-framed message");
    message.assign(1, 0xf0);
    for (;;) {
      if (!stream.get(byte)) invalid(stream.eof() ? "missing F7 terminator" : "read failed");
      if (message.size() == cell::midi::sysExByteCapacity) invalid("message exceeds the 256 KiB ABI limit");
      const auto data = static_cast<std::uint8_t>(byte);
      message.push_back(data);
      if (data == 0xf7) break;
      if (data >= 0x80) invalid("unexpected MIDI status inside message");
    }
    verify(std::span<const std::uint8_t>(message));
    total += message.size();
    ++count;
  }
  if (!stream.eof()) throw std::runtime_error("Could not finish reading SysEx dump");
  check(count != 0, "SysEx dump is empty");
  std::cout << "PASS: --dump delivered " << count << " SysEx message(s), " << total
            << " bytes, to the processor at frame " << sysExFrame << " with byte-exact output\n";
}

#if CELL_TRANSPORT_CLAP
void run(const char *path, const char *dumpPath) {
#if defined(_WIN32)
  auto library = LoadLibraryA(path);
  auto *entry = library ? reinterpret_cast<const clap_plugin_entry_t *>(
                              GetProcAddress(library, "clap_entry"))
                        : nullptr;
#else
  auto *library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
  auto *entry = library ? static_cast<const clap_plugin_entry_t *>(
                              dlsym(library, "clap_entry"))
                        : nullptr;
#endif
  check(entry && entry->init(path), "Transport CLAP load failed");
  struct TimingObservation {
    const clap_plugin_t *plugin{};
    const clap_plugin_latency_t *extension{};
    std::uint32_t observed{};
    unsigned changes{}, restarts{}, callbacks{}, rescans{};
    clap_param_rescan_flags rescanFlags{};
    const clap_plugin_tail_t *tail{};
    std::uint32_t observedTail{};
    unsigned tailChanges{};
  } latency;
  static const clap_host_latency_t hostLatency{[](const clap_host_t *host) {
    auto &state = *static_cast<TimingObservation *>(host->host_data);
    ++state.changes;
    state.observed = state.extension->get(state.plugin);
  }};
  static const clap_host_tail_t hostTail{[](const clap_host_t *host) {
    auto &state = *static_cast<TimingObservation *>(host->host_data);
    ++state.tailChanges;
    state.observedTail = state.tail->get(state.plugin);
  }};
  static const clap_host_params_t hostParams{
      [](const clap_host_t *host, clap_param_rescan_flags flags) {
        auto &probe = *static_cast<TimingObservation *>(host->host_data);
        ++probe.rescans;
        probe.rescanFlags = flags;
      }, nullptr, [](const clap_host_t *) {}};
  const clap_host_t host{
      CLAP_VERSION,
      &latency,
      "Cell transport host",
      "Cell",
      "",
      "1",
      [](const clap_host_t *, const char *id) -> const void * {
        if (std::strcmp(id, CLAP_EXT_LATENCY) == 0)
          return &hostLatency;
        if (std::strcmp(id, CLAP_EXT_TAIL) == 0)
          return &hostTail;
        if (std::strcmp(id, CLAP_EXT_PARAMS) == 0)
          return &hostParams;
        return nullptr;
      },
      [](const clap_host_t *host) {
        ++static_cast<TimingObservation *>(host->host_data)->restarts;
      },
      [](const clap_host_t *) {},
      [](const clap_host_t *host) { ++static_cast<TimingObservation *>(host->host_data)->callbacks; }};
  auto *factory = static_cast<const clap_plugin_factory_t *>(
      entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
  check(factory && factory->get_plugin_count(factory) == 1,
        "Transport CLAP factory missing");
  auto *plugin = factory->create_plugin(
      factory, &host, factory->get_plugin_descriptor(factory, 0)->id);
  check(plugin && plugin->init(plugin), "Transport CLAP init failed");
  const auto* params = static_cast<const clap_plugin_params_t*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
  check(params && params->count(plugin) == 92, "CLAP omitted hidden fixed lanes");
  unsigned hidden{};
  for (std::uint32_t index = 0; index < params->count(plugin); ++index) {
    clap_param_info_t info{};
    check(params->get_info(plugin, index, &info), "CLAP lost parameter information");
    hidden += bool(info.flags & CLAP_PARAM_IS_HIDDEN);
    if (info.id == 20) check((info.flags & CLAP_PARAM_IS_READONLY) && !(info.flags & CLAP_PARAM_IS_AUTOMATABLE),
                            "CLAP exported a read-only lane as automatable");
  }
  check(hidden == 76, "CLAP failed to expose the expected 16 of 92 lanes");
  char label[64]{};
  double parsed{}, actual{};
  for (unsigned index = 0; index < 4; ++index) {
    check(params->value_to_text(plugin, 18, index, label, sizeof(label)) &&
          params->text_to_value(plugin, 18, label, &parsed) && parsed == index,
          "A CLAP choice did not round-trip through text");
  }
  check(params->text_to_value(plugin, 18, "  syMPhonic ", &parsed) && parsed == 2,
        "CLAP rejected a case-insensitive choice");
  clap_event_param_gesture_t begin{}, end{};
  begin.header = {sizeof(begin), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_GESTURE_BEGIN, 0};
  begin.param_id = 18;
  end = begin;
  end.header.type = CLAP_EVENT_PARAM_GESTURE_END;
  clap_event_param_value_t flush{};
  flush.header = {sizeof(flush), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0};
  flush.param_id = 18;
  flush.note_id = flush.port_index = flush.channel = flush.key = -1;
  flush.value = 2;
  auto invalidFlush = flush;
  invalidFlush.note_id = 23;
  invalidFlush.value = 3;
  std::vector<const clap_event_header_t*> flushed{&begin.header, &flush.header, &end.header, &invalidFlush.header};
  clap_input_events_t flushInput{
      &flushed, [](const clap_input_events_t* input) { return static_cast<std::uint32_t>(
          static_cast<const std::vector<const clap_event_header_t*>*>(input->ctx)->size()); },
      [](const clap_input_events_t* input, std::uint32_t index) {
          return (*static_cast<const std::vector<const clap_event_header_t*>*>(input->ctx))[index]; }};
  params->flush(plugin, &flushInput, nullptr);
  check(params->get_value(plugin, 18, &actual) && actual == 2,
        "CLAP flush changed the host value or applied a note-scoped change");
  latency.plugin = plugin;
  latency.extension = static_cast<const clap_plugin_latency_t *>(plugin->get_extension(plugin, CLAP_EXT_LATENCY));
  latency.tail = static_cast<const clap_plugin_tail_t *>(plugin->get_extension(plugin, CLAP_EXT_TAIL));
  check(latency.extension && latency.tail && plugin->activate(plugin, 48000, 1, 64) &&
            plugin->start_processing(plugin),
        "Transport CLAP lifecycle failed");
  check(latency.changes == 1 && latency.observed == 32, "Host did not see prepared CLAP latency");
  check(latency.tailChanges == 0 && latency.tail->get(plugin) == 128,
        "CLAP activation did not publish the initial tail without a callback");
  Channels input{}, values{};
  std::array<float *, 2> ins{input[0].data(), input[1].data()},
      outs{values[0].data(), values[1].data()};
  clap_audio_buffer_t in{}, out{};
  in.data32 = ins.data();
  out.data32 = outs.data();
  in.channel_count = out.channel_count = 2;
  clap_event_param_value_t event{};
  event.header = {sizeof(event), 17, CLAP_CORE_EVENT_SPACE_ID,
                  CLAP_EVENT_PARAM_VALUE, 0};
  event.param_id = 17;
  event.note_id = -1;
  event.channel = event.key = -1;
  event.value = .5;
  clap_input_events_t events{
      &event, [](const clap_input_events_t *) -> std::uint32_t { return 1; },
      [](const clap_input_events_t *e,
         std::uint32_t n) -> const clap_event_header_t * {
        return n ? nullptr
                 : &static_cast<const clap_event_param_value_t *>(e->ctx)
                        ->header;
      }};
  clap_process_t process{};
  process.frames_count = 64;
  process.audio_inputs = &in;
  process.audio_outputs = &out;
  process.audio_inputs_count = process.audio_outputs_count = 1;
  process.in_events = &events;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && values[1][1] == 3.f,
        "Flushed gesture and value did not reach the processor in order");
  for (bool flag : {false, true})
    for (double bpm : bpms) {
      clap_event_transport_t transport{};
      transport.flags = flag ? CLAP_TRANSPORT_HAS_TEMPO : 0;
      transport.tempo = bpm;
      process.transport = &transport;
      check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR,
            "Transport CLAP render failed");
      output(values, flag && std::isfinite(bpm) && bpm > 0);
    }
  {
    clap_event_transport_t transport{};
    transport.tempo = 137.5;
    transport.flags = CLAP_TRANSPORT_HAS_TEMPO;
    transport.song_pos_beats = -CLAP_BEATTIME_FACTOR / 4;
    process.transport = &transport;
    check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && values[0][0] == 137.5f,
          "CLAP used a beat position without a valid host timeline");
    transport.flags |= CLAP_TRANSPORT_HAS_BEATS_TIMELINE;
    check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && values[0][0] == -.25f,
          "CLAP did not pass a valid negative beat position");
    process.transport = nullptr;
  }
  {
    clap_event_transport_t opening{};
    opening.flags = CLAP_TRANSPORT_HAS_TEMPO | CLAP_TRANSPORT_HAS_BEATS_TIMELINE |
                    CLAP_TRANSPORT_HAS_SECONDS_TIMELINE | CLAP_TRANSPORT_HAS_TIME_SIGNATURE |
                    CLAP_TRANSPORT_IS_PLAYING | CLAP_TRANSPORT_IS_LOOP_ACTIVE;
    opening.tempo = 120;
    opening.tempo_inc = .25;
    opening.song_pos_beats = 5 * CLAP_BEATTIME_FACTOR;
    opening.song_pos_seconds = static_cast<clap_sectime>(-.01 * CLAP_SECTIME_FACTOR);
    opening.bar_start = 4 * CLAP_BEATTIME_FACTOR;
    opening.bar_number = 1;
    opening.loop_start_beats = 2 * CLAP_BEATTIME_FACTOR;
    opening.loop_end_beats = 6 * CLAP_BEATTIME_FACTOR;
    opening.tsig_num = opening.tsig_denom = 4;
    auto change = opening;
    change.header = {sizeof(change), 31, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_TRANSPORT, 0};
    change.tempo = 90;
    change.tempo_inc = -.125;
    change.song_pos_beats = change.bar_start = 2 * CLAP_BEATTIME_FACTOR;
    change.song_pos_seconds = 0;
    change.bar_number = 0;
    change.tsig_num = 7;
    change.tsig_denom = 8;
    auto superseded = change;
    superseded.tempo = 101;
    auto truncated = change;
    truncated.header.time = 24;
    truncated.header.size = sizeof(clap_event_header_t);
    auto automation = event;
    automation.value = .625;
    auto atBoundary = automation;
    atBoundary.header.time = 31;
    auto afterBoundary = automation;
    afterBoundary.header.time = 47;
    auto end = event;
    end.header.time = process.frames_count;
    using Entries = std::array<const clap_event_header_t*, 7>;
    Entries entries{&automation.header, &truncated.header, &atBoundary.header,
                    &superseded.header, &change.header, &afterBoundary.header, &end.header};
    const clap_input_events_t timed{
        &entries, [](const clap_input_events_t*) -> std::uint32_t { return Entries{}.size(); },
        [](const clap_input_events_t* e, std::uint32_t n) { return (*static_cast<const Entries*>(e->ctx))[n]; }};
    process.transport = &opening;
    process.in_events = &timed;
    check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR, "Timed CLAP transport render failed");
    const auto rampBeat = [](double anchor, double bpm, double slope, unsigned frames) {
      return float(anchor + frames * (bpm + slope * frames / 2) / (48000 * 60));
    };
    check(values[0][16] == 120.f && std::abs(values[0][17] - rampBeat(5, 120, .25, 17)) < 1e-6f &&
          values[0][18] == 124.25f && values[0][24] == 124.25f &&
          values[1][17] == 404.f && values[1][18] == -463.f &&
          values[1][19] == 1.f && values[1][20] == 4.f,
          "CLAP did not advance the ramp and pre-roll start through automation");
    check(values[0][31] == 2.f && values[0][32] == 90.f &&
          values[1][31] == 708.f && values[1][32] == 0.f &&
          values[1][33] == 0.f && values[1][34] == 4.f &&
          std::abs(values[0][47] - rampBeat(2, 90, -.125, 16)) < 1e-6f && values[0][48] == 88.f,
          "CLAP did not apply the last timed loop and meter update at the shared frame");
    process.transport = nullptr;
    process.in_events = &events;
  }
  const auto *notePorts = static_cast<const clap_plugin_note_ports_t *>(
      plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS));
  clap_note_port_info_t midiPort{};
  check(notePorts && notePorts->count(plugin, false) == 1 &&
            notePorts->get(plugin, 0, false, &midiPort) &&
            midiPort.preferred_dialect == CLAP_NOTE_DIALECT_MIDI2 &&
            (midiPort.supported_dialects & CLAP_NOTE_DIALECT_MIDI),
        "CLAP MIDI port didn't advertise MIDI 2.0 and MIDI 1.0");
  clap_event_midi_t note{};
  note.header = {sizeof(note), 31, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, 0};
  note.data[0] = 0x92;
  note.data[1] = 60;
  note.data[2] = 100;
  constexpr std::array<std::uint8_t, 3> malformed{0xf0, 0x80, 0xf7};
  clap_event_midi_sysex_t sysEx{};
  sysEx.header = {sizeof(sysEx), sysExFrame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI_SYSEX, 0};
  sysEx.buffer = sysExPayload.data();
  sysEx.size = sysExPayload.size();
  auto badSysEx = sysEx;
  badSysEx.header.time = 45;
  badSysEx.buffer = malformed.data();
  badSysEx.size = malformed.size();
  using Incoming = std::array<const clap_event_header_t *, cell::test::expressivePerformance.size() + 1>;
  Incoming incoming{};
  const clap_input_events_t midiInput{
      &incoming,
      [](const clap_input_events_t *list) -> std::uint32_t {
        const auto &items = *static_cast<const Incoming *>(list->ctx);
        return static_cast<std::uint32_t>(std::find(items.begin(), items.end(), nullptr) - items.begin());
      },
      [](const clap_input_events_t *list, std::uint32_t index) {
        const auto &items = *static_cast<const Incoming *>(list->ctx);
        return items[index];
      }};
  struct CapturedMidi {
    std::array<clap_event_midi_t, 49> events{};
    unsigned count{};
    unsigned limit{49};
    std::span<std::uint8_t> sysEx;
    unsigned sysExCount{}, sysExFrame{};
    std::array<clap_event_midi2_t, cell::test::expressivePerformance.size()> ump{};
    unsigned umpEvents{};
  } captured;
  const clap_output_events_t midiOutput{&captured,
      [](const clap_output_events_t *list, const clap_event_header_t *header) {
        auto &capture = *static_cast<CapturedMidi *>(list->ctx);
        if (header->type == CLAP_EVENT_MIDI2) {
          if (capture.umpEvents < capture.ump.size())
            capture.ump[capture.umpEvents] = *reinterpret_cast<const clap_event_midi2_t *>(header);
          ++capture.umpEvents;
          return true;
        }
        if (header->type == CLAP_EVENT_MIDI_SYSEX) {
          const auto& message = *reinterpret_cast<const clap_event_midi_sysex_t *>(header);
          if (message.size != capture.sysEx.size() || message.port_index != 0 || !message.buffer)
            return false;
          ++capture.sysExCount;
          capture.sysExFrame = header->time;
          std::copy_n(message.buffer, message.size, capture.sysEx.begin());
          return true;
        }
        if (header->type != CLAP_EVENT_MIDI) return true;
        if (capture.count == capture.limit) return false;
        capture.events[capture.count++] = *reinterpret_cast<const clap_event_midi_t *>(header);
        return true;
      }};
  process.transport = nullptr;
  process.in_events = &midiInput;
  process.out_events = &midiOutput;
  const auto fixtureEvent = sysEx;
  std::vector<std::uint8_t> dumpEcho;
  verifyDump(dumpPath, [&](std::span<const std::uint8_t> message) {
    sysEx.buffer = message.data();
    sysEx.size = static_cast<std::uint32_t>(message.size());
    incoming = {&sysEx.header, nullptr, nullptr, nullptr};
    dumpEcho.resize(message.size());
    captured.sysEx = dumpEcho;
    captured.sysExCount = 0;
    check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR &&
              values[1][sysExFrame] == static_cast<float>(message.size()),
          "CLAP dump did not reach the processor at the expected offset");
    check(captured.sysExCount == 1 && captured.sysExFrame == sysExFrame &&
              std::ranges::equal(dumpEcho, message),
          "CLAP did not return the exact dump bytes at the expected offset");
  });
  sysEx = fixtureEvent;
  incoming = {&event.header, &sysEx.header, &note.header, &badSysEx.header};
  std::array<std::uint8_t, sysExPayload.size()> fixtureEcho{};
  captured = {};
  captured.sysEx = fixtureEcho;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && captured.count == 1 &&
            captured.events[0].header.time == 31 && captured.events[0].port_index == 0 &&
            std::equal(note.data, note.data + 3, captured.events[0].data),
        "CLAP lost the routed MIDI event or its block-relative sample offset");
  check(values[1][sysExFrame] == static_cast<float>(sysExPayload.size()) && values[1][45] == 0.f,
        "CLAP failed to deliver valid SysEx to the processor or delivered malformed SysEx");
  check(captured.sysExCount == 1 && captured.sysExFrame == sysExFrame && fixtureEcho == sysExPayload,
        "CLAP changed a SysEx payload or timestamp, or forwarded malformed SysEx");
  incoming = {&event.header, &note.header, nullptr, nullptr};
  // Reject a note-off after the previous note-on reached the host.
  note.data[0] = 0x82;
  note.data[2] = 0;
  captured.count = captured.limit = 0;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && captured.count == 0,
        "CLAP MIDI backpressure interrupted audio processing");

  const auto checkCleanup = [&](unsigned first, unsigned count) {
    static constexpr std::array controls{64, 120, 123};
    for (unsigned n = 0; n < count; ++n) {
      const auto &message = captured.events[n];
      const auto index = first + n;
      check(message.header.time == 0 && message.port_index == 0 &&
                message.data[0] == (0xb0 | (index / 3)) &&
                message.data[1] == controls[index % 3] && message.data[2] == 0,
            "CLAP MIDI cleanup was lost, duplicated, or reordered");
    }
  };
  note.data[0] = 0x92;
  note.data[2] = 100;
  captured.limit = 7;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && captured.count == 7,
        "CLAP did not fill the bounded host queue with cleanup events");
  checkCleanup(0, 7);

  captured.count = 0;
  captured.limit = 49;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && captured.count == 42,
        "CLAP did not resume cleanup and deliver the next note");
  checkCleanup(7, 41);
  check(captured.events[41].header.time == 31 &&
            std::equal(note.data, note.data + 3, captured.events[41].data),
        "CLAP changed the next note or delivered it before cleanup");
  clap_event_midi2_t expression{};
  expression.header = {sizeof(expression), 27, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI2, 0};
  expression.data[0] = 0x43653c00; // Group 3, channel 5, per-note pitch bend for note 60.
  expression.data[1] = 0xf1234567;
  auto reserved = expression;
  reserved.header.time = 28;
  reserved.data[0] = 0x60000000;
  incoming = {&event.header, &expression.header, &reserved.header, nullptr};
  captured = {};
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR && captured.umpEvents == 1 &&
        captured.ump[0].header.time == 27 && captured.ump[0].port_index == 0 &&
        std::ranges::equal(captured.ump[0].data, expression.data) && values[1][27] == 188.f && values[1][28] == 0.f,
        "CLAP lost per-note expression, precision, or its offset across an automation split");
  process.in_events = &events;
  process.out_events = nullptr;
  process.transport = nullptr;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR,
        "Transport CLAP missing context render failed");
  output(values, false);
  event.value = .75;
  for (unsigned block = 0; block < 2; ++block)
    check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR, "CLAP latency-change render failed");
  check(latency.restarts == 1 && latency.changes == 1 && latency.extension->get(plugin) == 32,
        "Active CLAP latency changed or requested more than one restart");
  check(latency.tailChanges == 1 && latency.observedTail == 256,
        "CLAP tail change was missing, repeated, or published after notification");
  plugin->reset(plugin);
  check(latency.tailChanges == 2 && latency.observedTail == 0,
        "CLAP reset did not publish the changed tail");
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR &&
            latency.tailChanges == 3 && latency.observedTail == 256,
        "CLAP processing did not restore tail reporting after reset");
  plugin->stop_processing(plugin);
  plugin->deactivate(plugin);
  check(plugin->activate(plugin, 48000, 1, 64), "CLAP reactivation failed");
  check(latency.changes == 2 && latency.observed == 64 && latency.extension->get(plugin) == 64,
        "CLAP reactivation did not publish new latency");
  check(latency.tailChanges == 3 && latency.tail->get(plugin) == 0,
        "CLAP reactivation failed to refresh the tail without a callback");
  plugin->deactivate(plugin);
  const auto *config = static_cast<const clap_plugin_audio_ports_config_t *>(
      plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS_CONFIG));
  const auto *ports = static_cast<const clap_plugin_audio_ports_t *>(
      plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS));
  const auto *configInfo = static_cast<const clap_plugin_audio_ports_config_info_t *>(
      plugin->get_extension(plugin, CLAP_EXT_AUDIO_PORTS_CONFIG_INFO));
  clap_audio_port_info_t preview{};
  clap_audio_port_info_t selected{};
  check(configInfo && configInfo->current_config(plugin) == 0 && ports &&
            configInfo->get(plugin, 1, 0, false, &preview) && preview.channel_count == 6 &&
            preview.id == 1 && preview.in_place_pair == 0 &&
            (preview.flags & CLAP_AUDIO_PORT_IS_MAIN) != 0 &&
            ports->get(plugin, 0, false, &selected) && selected.channel_count == 2 &&
            configInfo->current_config(plugin) == 0,
        "CLAP port preview returned incorrect metadata or changed the active selection");
  check(!configInfo->get(plugin, CLAP_INVALID_ID, 0, false, &preview) &&
            !configInfo->get(plugin, 0, 1, false, &preview) &&
            !configInfo->get(plugin, 0, 0, false, nullptr),
        "CLAP port preview accepted an invalid request");
  clap_audio_ports_config_t surround{};
  check(config && ports && config->count(plugin) == 5 &&
            config->get(plugin, 1, &surround) &&
            surround.main_input_channel_count == 6 && surround.main_output_channel_count == 6 &&
            surround.main_input_port_type && surround.main_output_port_type &&
            std::strcmp(surround.main_input_port_type, CLAP_PORT_SURROUND) == 0 &&
            std::strcmp(surround.main_output_port_type, CLAP_PORT_SURROUND) == 0 &&
            config->select(plugin, surround.id) && configInfo->current_config(plugin) == surround.id,
        "CLAP did not expose the declared six-channel configuration");
  clap_audio_port_info_t port{};
  check(ports->get(plugin, 0, false, &port) && port.channel_count == 6 && port.port_type &&
            std::strcmp(port.port_type, CLAP_PORT_SURROUND) == 0,
        "CLAP advertised the wrong selected output port");
  const auto *mapping = static_cast<const clap_plugin_surround_t *>(
      plugin->get_extension(plugin, CLAP_EXT_SURROUND));
  const std::array<std::uint8_t, 6> expected{
      CLAP_SURROUND_FL, CLAP_SURROUND_FR, CLAP_SURROUND_FC,
      CLAP_SURROUND_LFE, CLAP_SURROUND_BL, CLAP_SURROUND_BR};
  std::uint64_t mask{};
  for (const auto speaker : expected)
    mask |= std::uint64_t{1} << speaker;
  std::array<std::uint8_t, 6> map{};
  check(mapping && mapping->is_channel_mask_supported(plugin, mask) &&
            !mapping->is_channel_mask_supported(plugin, mask ^ 1),
        "CLAP surround mask support did not match the named layout");
  for (bool inputPort : {false, true}) {
    map.fill(0xff);
    check(mapping->get_channel_map(plugin, inputPort, 0, map.data(), 5) == 0 &&
              map.front() == 0xff &&
              mapping->get_channel_map(plugin, inputPort, 0, map.data(), 6) == 6 &&
              map == expected,
          "CLAP surround map was incorrect or ignored buffer capacity");
  }
  check(plugin->activate(plugin, 48000, 1, 64) && plugin->start_processing(plugin) &&
            !config->select(plugin, 0), "CLAP six-channel lifecycle failed");
  std::array<std::array<float, 65>, 6> wideInput{}, wideOutput{};
  std::array<float *, 6> wideIns{}, wideOuts{};
  for (unsigned c = 0; c < 6; ++c) {
    wideInput[c].fill(float(c));
    wideIns[c] = wideInput[c].data();
    wideOuts[c] = wideOutput[c].data();
  }
  in.data32 = wideIns.data();
  out.data32 = wideOuts.data();
  in.channel_count = out.channel_count = 6;
  process.frames_count = 65;
  check(plugin->process(plugin, &process) == CLAP_PROCESS_ERROR && wideOutput[5].back() == 0,
        "CLAP accepted a block larger than the activated capacity or copied the extra frame");
  process.frames_count = 64;
  wideOuts[5] = nullptr;
  check(plugin->process(plugin, &process) == CLAP_PROCESS_ERROR && wideOutput[4].front() == 0,
        "CLAP wrote to an output before checking all channel pointers");
  wideOutput[4].fill(-1);
  for (unsigned offset : {0u, 1u}) {
    wideOuts[5] = wideOuts[4] + offset;
    check(plugin->process(plugin, &process) == CLAP_PROCESS_ERROR &&
              std::all_of(wideOutput[4].begin(), wideOutput[4].end(),
                          [](float value) { return value == -1; }),
          "CLAP accepted overlapping outputs or wrote to them before rejection");
  }
  wideOuts[5] = wideOutput[5].data();
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR &&
            std::equal(wideOutput[5].begin(), wideOutput[5].begin() + 64, wideInput[5].begin()) &&
            wideOutput[5].back() == 0,
        "CLAP did not render the sixth channel");
  // Reuse the input buffers for a three-channel cycle.
  wideOuts[3] = wideIns[4];
  wideOuts[4] = wideIns[5];
  wideOuts[5] = wideIns[3];
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR, "CLAP rejected reused channel buffers");
  for (unsigned c = 3; c < 6; ++c)
    check(std::all_of(wideOuts[c], wideOuts[c] + 64, [c](float value) { return value == float(c); }),
          "CLAP overwrote a channel before reading its input");
  for (unsigned n = 0; n < 65; ++n) {
    wideInput[4][n] = float(n + 100);
    wideInput[5][n] = float(n + 200);
  }
  wideOuts[3] = wideOutput[3].data();
  wideOuts[4] = wideIns[5] + 1;
  wideOuts[5] = wideIns[4] + 1;
  check(plugin->process(plugin, &process) != CLAP_PROCESS_ERROR,
        "CLAP rejected partially overlapping main channel buffers");
  for (unsigned n = 0; n < 64; ++n)
    check(wideOuts[4][n] == float(n + 100) && wideOuts[5][n] == float(n + 200),
          "CLAP lost input samples during a shifted channel swap");
  std::array<float,65> keyLeft{}, keyRight{};
  keyLeft.fill(10);
  keyRight.fill(20);
  std::array<float*,2> key{keyLeft.data(),keyRight.data()};
  std::array<clap_audio_buffer_t,2> buses{in,{}};
  buses[1].data32=key.data();
  buses[1].channel_count=2;
  process.audio_inputs=buses.data();
  process.audio_inputs_count=2;
  for (unsigned c = 0; c < 6; ++c) {
    wideInput[c].fill(float(c));
    wideOuts[c] = wideOutput[c].data();
  }
  // The destination overlaps the first key channel by 63 samples.
  wideOuts[5]=keyLeft.data()+1;
  check(plugin->process(plugin,&process)!=CLAP_PROCESS_ERROR &&
            keyLeft.front()==10 &&
            std::all_of(keyLeft.begin()+1,keyLeft.end(),[](float sample){return sample==35;}) &&
            std::all_of(keyRight.begin(),keyRight.end(),[](float sample){return sample==20;}),
        "CLAP output overwrote sidechain samples before the processor could read them");
#if CELL_HAS_SSE_CONTROL
  // Both key samples are subnormal. Their sum would be normal without DAZ,
  // so output-only flushing cannot make this test pass.
  constexpr auto subnormal = std::bit_cast<float>(std::uint32_t{0x00400000});
  keyLeft.fill(subnormal);
  keyRight.fill(subnormal);
  wideInput[5].fill(0);
  wideOuts[5] = wideOutput[5].data();
  struct RestoreMxcsr {
    unsigned saved = _mm_getcsr();
    ~RestoreMxcsr() { _mm_setcsr(saved); }
  };
  {
    const RestoreMxcsr restore;
    constexpr unsigned denormalFlags = 0x8040u;
    const auto hostFlags = restore.saved & ~denormalFlags;
    _mm_setcsr(hostFlags);
    const auto status = plugin->process(plugin, &process);
    const auto flagsAfter = _mm_getcsr();
    check(status != CLAP_PROCESS_ERROR, "CLAP rejected a subnormal input block");
    check(flagsAfter == hostFlags, "CLAP changed host MXCSR settings");
  }
  check(std::all_of(wideOuts[5], wideOuts[5] + 64, [](float sample) {
          return std::bit_cast<std::uint32_t>(sample) == 0;
        }), "CLAP processor did not flush subnormal sidechain inputs");
  check(std::bit_cast<std::uint32_t>(keyLeft.front()) == 0x00400000u &&
            std::bit_cast<std::uint32_t>(keyRight.front()) == 0x00400000u,
        "CLAP modified out-of-place sidechain inputs");
#endif
  plugin->stop_processing(plugin);
  plugin->deactivate(plugin);
  const std::array<std::uint8_t, 8> bed{
      CLAP_SURROUND_FL, CLAP_SURROUND_FR, CLAP_SURROUND_FC, CLAP_SURROUND_LFE,
      CLAP_SURROUND_BL, CLAP_SURROUND_BR, CLAP_SURROUND_SL, CLAP_SURROUND_SR};
  std::array<std::uint8_t, 16> heightMap{};
  check(config->select(plugin, 2) &&
            mapping->get_channel_map(plugin, false, 0, heightMap.data(), heightMap.size()) == 10 &&
            std::equal(bed.begin(), bed.end(), heightMap.begin()) &&
            heightMap[8] == CLAP_SURROUND_TSL && heightMap[9] == CLAP_SURROUND_TSR,
        "CLAP 7.1.2 speaker order was incorrect");
  check(config->select(plugin, 3) &&
            mapping->get_channel_map(plugin, false, 0, heightMap.data(), heightMap.size()) == 12 &&
            std::equal(bed.begin(), bed.end(), heightMap.begin()) &&
            heightMap[8] == CLAP_SURROUND_TFL && heightMap[9] == CLAP_SURROUND_TFR &&
            heightMap[10] == CLAP_SURROUND_TBL && heightMap[11] == CLAP_SURROUND_TBR,
        "CLAP 7.1.4 speaker order was incorrect");
  check(config->select(plugin, 4) && ports->get(plugin, 0, false, &port) &&
            port.channel_count == 16 && !port.port_type &&
            mapping->get_channel_map(plugin, false, 0, heightMap.data(), heightMap.size()) == 0,
        "CLAP 9.1.6 should retain width without a speaker map");
  const auto *configurable = static_cast<const clap_plugin_configurable_audio_ports_t *>(
      plugin->get_extension(plugin, CLAP_EXT_CONFIGURABLE_AUDIO_PORTS));
  std::array<clap_audio_port_configuration_request_t, 2> requests{{
      {true, 0, 6, CLAP_PORT_SURROUND, expected.data()},
      {false, 0, 6, CLAP_PORT_SURROUND, expected.data()}}};
  check(configurable && configurable->can_apply_configuration(plugin, requests.data(), 2) &&
            configInfo->current_config(plugin) == 4 &&
            !configurable->apply_configuration(plugin, requests.data(), 1) &&
            configInfo->current_config(plugin) == 4,
        "CLAP layout preflight changed the selection or accepted a partial change");
  auto wrongOrder = expected;
  std::swap(wrongOrder[0], wrongOrder[1]);
  requests[1].port_details = wrongOrder.data();
  check(!configurable->apply_configuration(plugin, requests.data(), 2) &&
            configInfo->current_config(plugin) == 4,
        "CLAP accepted a different speaker order or committed part of a rejected request");
  requests[1] = requests[0];
  check(!configurable->can_apply_configuration(plugin, requests.data(), 2),
        "CLAP accepted duplicate port requests");
  requests[1].is_input = false;
  check(configurable->apply_configuration(plugin, requests.data(), 2) &&
            configInfo->current_config(plugin) == 1 &&
            plugin->activate(plugin, 48000, 1, 64),
        "CLAP failed to apply the requested 5.1 layout");
  check(!configurable->can_apply_configuration(plugin, requests.data(), 2) &&
            !configurable->apply_configuration(plugin, requests.data(), 2),
        "CLAP accepted a configuration request while active");
  const auto beforeRestart = latency.restarts;
  const auto beforeRescan = latency.rescans;
  flush.param_id = 19;
  flush.value = 1;
  flushed = {&flush.header};
  params->flush(plugin, &flushInput, nullptr);
  plugin->on_main_thread(plugin);
  constexpr auto infoFlags = CLAP_PARAM_RESCAN_VALUES | CLAP_PARAM_RESCAN_TEXT | CLAP_PARAM_RESCAN_INFO;
  clap_param_info_t revised{};
  check(latency.restarts == beforeRestart + 1 && latency.rescans == beforeRescan + 1 &&
        latency.rescanFlags == infoFlags && params->get_info(plugin, 1, &revised) &&
        std::string_view(revised.name) == "Recalled output" && revised.max_value == 3,
        "Active CLAP presentation did not rescan text/name or defer the range change");
  plugin->on_main_thread(plugin);
  check(latency.rescans == beforeRescan + 1, "Unchanged CLAP presentation caused an idle rescan");
  plugin->deactivate(plugin);
  check((latency.rescanFlags & CLAP_PARAM_RESCAN_ALL) && params->get_info(plugin, 1, &revised) &&
        revised.max_value == 12 && params->get_value(plugin, 18, &actual) && actual == 8,
        "CLAP did not publish the new range and corresponding value after deactivation");
  flush.param_id = 33;
  flush.value = .5;
  params->flush(plugin, &flushInput, nullptr);
  check(params->get_value(plugin, 33, &actual) && actual == .5, "A hidden CLAP lane lost automation");
  const auto* state = static_cast<const clap_plugin_state_t*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
  std::vector<std::uint8_t> bytes;
  const clap_ostream_t save{&bytes, [](const clap_ostream_t* stream, const void* source, std::uint64_t count) {
      auto& bytes = *static_cast<std::vector<std::uint8_t>*>(stream->ctx);
      const auto* first = static_cast<const std::uint8_t*>(source);
      bytes.insert(bytes.end(), first, first + count);
      return static_cast<std::int64_t>(count);
  }};
  std::span<const std::uint8_t> pending;
  const clap_istream_t load{&pending, [](const clap_istream_t* stream, void* dest, std::uint64_t count) {
      auto& pending = *static_cast<std::span<const std::uint8_t>*>(stream->ctx);
      const auto used = std::min<std::uint64_t>(count, pending.size());
      if (used) std::memcpy(dest, pending.data(), used);
      pending = pending.subspan(used);
      return static_cast<std::int64_t>(used);
  }};
  check(state && state->save(plugin, &save), "Could not save CLAP fixture state");
  pending = bytes;
  const auto beforeLoad = latency.rescans;
  check(state->load(plugin, &load) && latency.rescans == beforeLoad + 1 && latency.rescanFlags == infoFlags,
        "CLAP state restore did not rescan values, text and metadata");
  const auto* presets = static_cast<const clap_preset_discovery_factory_t*>(entry->get_factory(CLAP_PRESET_DISCOVERY_FACTORY_ID));
  clap_preset_discovery_indexer_t indexer{};
  indexer.clap_version = CLAP_VERSION;
  indexer.declare_location = [](const clap_preset_discovery_indexer_t*, const clap_preset_discovery_location_t* location) {
      return location && location->kind == CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN && !location->location;
  };
  const auto* provider = presets && presets->count(presets) == 1
      ? presets->create(presets, &indexer, factory->get_plugin_descriptor(factory, 0)->id) : nullptr;
  check(provider && provider->init(provider), "Could not index the CLAP program catalog");
  std::vector<std::pair<std::string, std::string>> indexed;
  clap_preset_discovery_metadata_receiver_t receiver{};
  receiver.receiver_data = &indexed;
  receiver.begin_preset = [](const clap_preset_discovery_metadata_receiver_t* out, const char* name, const char* key) {
      static_cast<decltype(indexed)*>(out->receiver_data)->emplace_back(name, key);
      return true;
  };
  receiver.add_plugin_id = [](const clap_preset_discovery_metadata_receiver_t*, const clap_universal_plugin_id_t*) {};
  check(provider->get_metadata(provider, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, &receiver) &&
        indexed.size() == 198 && indexed[37].first == "P37" && indexed[37].second == "0:37",
        "CLAP program catalog failed discovery or used unstable keys");
  provider->destroy(provider);
  const auto* presetLoad = static_cast<const clap_plugin_preset_load_t*>(plugin->get_extension(plugin, CLAP_EXT_PRESET_LOAD));
  check(presetLoad && !presetLoad->from_location(plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "0:999") &&
        presetLoad->from_location(plugin, CLAP_PRESET_DISCOVERY_LOCATION_PLUGIN, nullptr, "0:37") &&
        params->get_value(plugin, 18, &actual) && actual == 2, "CLAP failed to recall P37");
  check(config->select(plugin, 0) && plugin->activate(plugin, 48000, 1, 64) && plugin->start_processing(plugin),
        "Could not reactivate for the control-thread SysEx probe");
  in.channel_count = out.channel_count = 2;
  in.data32 = ins.data();
  out.data32 = outs.data();
  clap_process_t queued{};
  queued.frames_count = 64;
  queued.audio_inputs = &in;
  queued.audio_outputs = &out;
  queued.audio_inputs_count = queued.audio_outputs_count = 1;
  check(plugin->process(plugin, &queued) != CLAP_PROCESS_ERROR,
        "A missing MIDI output prevented processing");
  std::array<std::uint8_t,5> fromControl{};
  captured = {};
  captured.sysEx = fromControl;
  queued.out_events = &midiOutput;
  check(plugin->process(plugin, &queued) != CLAP_PROCESS_ERROR && captured.sysExCount == 1 &&
        captured.sysExFrame == 0 && fromControl == std::array<std::uint8_t,5>{0xf0,0x7d,37,1,0xf7},
        "Control-thread SysEx did not arrive byte-exact at frame zero");
  check(plugin->process(plugin, &queued) != CLAP_PROCESS_ERROR && captured.sysExCount == 1,
        "A consumed SysEx message was emitted twice");
  std::array<clap_event_midi2_t, cell::test::expressivePerformance.size()> take{};
  std::array<cell::MidiEvent, take.size()> received{};
  for (std::size_t index = 0; index < take.size(); ++index) {
    const auto& event = cell::test::expressivePerformance[index];
    auto& staged = take[index];
    staged.header = {sizeof(staged), event.frame, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI2, 0};
    staged.data[0] = event.first;
    staged.data[1] = event.second;
    incoming[index] = &staged.header;
  }
  captured = {};
  queued.in_events = &midiInput;
  check(plugin->process(plugin, &queued) != CLAP_PROCESS_ERROR && captured.umpEvents == take.size(),
        "CLAP lost events from the shared expressive take");
  for (std::size_t index = 0; index < take.size(); ++index) {
    const auto& event = captured.ump[index];
    check(event.port_index == 0, "CLAP changed the take's MIDI port");
    received[index] = cell::MidiEvent::universalPacket(event.header.time, std::span(event.data).first(2));
    if (const auto pitchOrPressure = cell::midi::perNoteExpression(received[index]))
      check(values[1][event.header.time] == 128.f + pitchOrPressure->note,
            "CLAP did not deliver the take's expression to the processor");
  }
  check(cell::test::matchesExpressivePerformance(received), "CLAP changed the shared expressive take");
  std::cout << "PASS: CLAP UMP shared expressive take\n";

  plugin->stop_processing(plugin);
  plugin->deactivate(plugin);
  plugin->destroy(plugin);
  entry->deinit();
#if defined(_WIN32)
  FreeLibrary(library);
#else
  dlclose(library);
#endif
}
#else
void run(const char *path, const char *dumpPath) {
  using namespace Steinberg;
  using namespace Steinberg::Vst;
  std::string error;
  auto module = VST3::Hosting::Module::create(path, error);
  if (!module)
    throw std::runtime_error(error);
  auto host = owned(new HostApplication);
  auto *context = static_cast<IHostApplication *>(host.get());
  const auto &factory = module->getFactory();
  factory.setHostContext(context);
  PluginContextFactory::instance().setPluginContext(context);
  struct Cleanup {
    const VST3::Hosting::PluginFactory &factory;
    ~Cleanup() {
      factory.setHostContext(nullptr);
      PluginContextFactory::instance().setPluginContext(nullptr);
    }
  } cleanup{factory};
  unsigned count = 0;
  for (const auto &info : factory.classInfos())
    if (info.category() == kVstAudioEffectClass) {
      ++count;
      PlugProvider provider(factory, info, true);
      check(provider.initialize(), "Transport VST3 init failed");
      auto component = provider.getComponentPtr();
      FUnknownPtr<IAudioProcessor> processor(component);
      check(processor != nullptr, "Transport VST3 processor missing");
      SpeakerArrangement stereo = SpeakerArr::kStereo;
      check(processor->setBusArrangements(&stereo, 1, &stereo, 1) == kResultOk,
            "Transport VST3 buses failed");
      component->activateBus(kAudio, kInput, 0, true);
      component->activateBus(kAudio, kOutput, 0, true);
      check(component->activateBus(kEvent, kInput, 0, true) == kResultOk &&
            component->activateBus(kEvent, kOutput, 0, true) == kResultOk,
            "VST3 event buses could not activate");
      ProcessSetup setup{kRealtime, kSample32, 64, 48000};
      check(processor->setupProcessing(setup) == kResultOk &&
                component->setActive(true) == kResultOk &&
                processor->setProcessing(true) == kResultOk,
            "Transport VST3 lifecycle failed");
      Channels input{}, values{};
      std::array<float *, 2> ins{input[0].data(), input[1].data()},
          outs{values[0].data(), values[1].data()};
      AudioBusBuffers in{}, out{};
      in.numChannels = out.numChannels = 2;
      in.channelBuffers32 = ins.data();
      out.channelBuffers32 = outs.data();
      ParameterChanges changes(1);
      int32 index{}, point{};
      ParamID id = 17;
      auto *queue = changes.addParameterData(id, index);
      check(queue && queue->addPoint(17, .5, point) == kResultOk,
            "Transport VST3 split event failed");
      ProcessData data{};
      data.processMode = kRealtime;
      data.symbolicSampleSize = kSample32;
      data.numSamples = 64;
      data.numInputs = data.numOutputs = 1;
      data.inputs = &in;
      data.outputs = &out;
      data.inputParameterChanges = &changes;
      for (bool flag : {false, true})
        for (double bpm : bpms) {
          ProcessContext transport{};
          transport.sampleRate = 48000;
          transport.state = flag ? ProcessContext::kTempoValid : 0;
          transport.tempo = bpm;
          data.processContext = &transport;
          check(processor->process(data) == kResultOk,
                "Transport VST3 render failed");
          output(values, flag && std::isfinite(bpm) && bpm > 0);
        }
      ProcessContext beat{};
      beat.sampleRate = 48000;
      beat.tempo = 137.5;
      beat.state = ProcessContext::kTempoValid;
      beat.projectTimeMusic = -.25;
      data.processContext = &beat;
      check(processor->process(data) == kResultOk && values[0][0] == 137.5f,
            "VST3 used a beat position without a valid host timeline");
      beat.state |= ProcessContext::kProjectTimeMusicValid;
      check(processor->process(data) == kResultOk && values[0][0] == -.25f,
            "VST3 did not pass a valid negative beat position");
      beat.state |= ProcessContext::kTimeSigValid;
      beat.timeSigNumerator = 7;
      beat.timeSigDenominator = 8;
      check(queue->addPoint(0, .625, point) == kResultOk &&
                processor->process(data) == kResultOk && values[1][0] == 708.f,
            "VST3 did not pass a reported time signature");
      beat.state &= ~ProcessContext::kTimeSigValid;
      check(processor->process(data) == kResultOk && values[1][0] == -1.f,
            "VST3 used a time signature without the host availability flag");
      check(queue->addPoint(0, .5, point) == kResultOk, "Could not restore VST3 probe automation");
      data.processContext = nullptr;
      check(processor->process(data) == kResultOk,
            "Transport VST3 missing context render failed");
      output(values, false);
      const int32 midiCapacity = int32(cell::test::expressivePerformance.size());
      EventList eventInputs(midiCapacity), eventOutputs(midiCapacity);
      auto bytes = sysExPayload;
      Event sysex{};
      sysex.type = Event::kDataEvent;
      sysex.sampleOffset = sysExFrame;
      sysex.data = {uint32(bytes.size()), DataEvent::kMidiSysEx, bytes.data()};
      Event note{};
      note.type = Event::kNoteOnEvent;
      note.sampleOffset = 31;
      note.noteOn.pitch = 60;
      note.noteOn.velocity = 1.f;
      const std::array<std::uint8_t, 3> malformed{0xf0, 0x80, 0xf7};
      Event invalid = sysex;
      invalid.sampleOffset = 40;
      invalid.data = {uint32(malformed.size()), DataEvent::kMidiSysEx, malformed.data()};
      data.inputEvents = &eventInputs;
      data.outputEvents = &eventOutputs;
      std::vector<std::uint8_t> dumpBytes;
      verifyDump(dumpPath, [&](std::span<const std::uint8_t> message) {
        dumpBytes.assign(message.begin(), message.end());
        auto inputEvent = sysex;
        inputEvent.data = {static_cast<uint32>(dumpBytes.size()), DataEvent::kMidiSysEx, dumpBytes.data()};
        check(eventInputs.addEvent(inputEvent) == kResultOk, "Could not stage the VST3 dump");
        check(processor->process(data) == kResultOk &&
                  values[1][sysExFrame] == static_cast<float>(message.size()),
              "VST3 dump did not reach the processor at the expected offset");
        std::ranges::fill(dumpBytes, 0);
        Event echoed{};
        check(eventOutputs.getEventCount() == 1 && eventOutputs.getEvent(0, echoed) == kResultOk &&
                  echoed.type == Event::kDataEvent && echoed.sampleOffset == sysExFrame &&
                  echoed.busIndex == 0 && echoed.data.type == DataEvent::kMidiSysEx &&
                  echoed.data.size == message.size() && echoed.data.bytes &&
                  std::equal(message.begin(), message.end(), echoed.data.bytes),
              "VST3 did not return owned, exact dump bytes at the expected offset");
        eventInputs.clear();
        eventOutputs.clear();
      });
      check(eventInputs.addEvent(sysex) == kResultOk && eventInputs.addEvent(note) == kResultOk &&
            eventInputs.addEvent(invalid) == kResultOk, "Could not stage the VST3 SysEx fixture");
      check(processor->process(data) == kResultOk && eventOutputs.getEventCount() == 2,
            "VST3 dropped a valid event or returned malformed SysEx");
      check(values[1][sysExFrame] == static_cast<float>(sysExPayload.size()) && values[1][40] == 0.f,
            "VST3 failed to deliver valid SysEx to the processor or delivered malformed SysEx");
      bytes.fill(0);
      Event copied{}, forwardedNote{};
      check(eventOutputs.getEvent(0, copied) == kResultOk && copied.type == Event::kDataEvent &&
            copied.sampleOffset == sysExFrame && copied.data.type == DataEvent::kMidiSysEx &&
            copied.data.size == sysExPayload.size() && copied.data.bytes &&
            std::equal(sysExPayload.begin(), sysExPayload.end(), copied.data.bytes),
            "VST3 lost SysEx data ownership or the sample offset");
      check(eventOutputs.getEvent(1, forwardedNote) == kResultOk &&
            forwardedNote.type == Event::kNoteOnEvent && forwardedNote.sampleOffset == 31,
            "VST3 reordered SysEx and channel MIDI");
      eventInputs.clear();
      eventOutputs.clear();
      constexpr int overlapping = 68, original = 29;
      note.noteOn.noteId = original;
      note.sampleOffset = 2;
      check(eventInputs.addEvent(note) == kResultOk, "Could not stage first voice");
      note.noteOn.noteId = overlapping;
      note.sampleOffset = 3;
      check(eventInputs.addEvent(note) == kResultOk, "Could not stage overlapping voice");
      check(processor->process(data) == kResultOk && eventOutputs.getEventCount() == 2,
            "VST3 did not forward overlapping note-ons");
      eventInputs.clear();
      eventOutputs.clear();
      Event expression{};
      expression.type = Event::kNoteExpressionValueEvent;
      expression.sampleOffset = 13;
      constexpr double exactValue = 0x9ab01234u / 4294967295.0;
      expression.noteExpressionValue = {201074, overlapping, exactValue};
      check(eventInputs.addEvent(expression) == kResultOk, "Could not stage assignable per-note control");
      expression.sampleOffset = 16;
      expression.noteExpressionValue = {kTuningTypeID, original, .5};
      check(eventInputs.addEvent(expression) == kResultOk, "Could not stage per-note tuning");
      expression.sampleOffset = 21;
      expression.noteExpressionValue.noteId = 1001;
      check(eventInputs.addEvent(expression) == kResultOk, "Could not stage stale note expression");
      check(processor->process(data) == kResultOk && eventOutputs.getEventCount() == 2 &&
            values[1][13] == 188.f && values[1][16] == 188.f && values[1][21] == 0.f,
            "VST3 lost the expression at the processor or forwarded the unknown voice");
      Event sent{};
      check(eventOutputs.getEvent(0, sent) == kResultOk && sent.type == Event::kNoteExpressionValueEvent &&
            sent.sampleOffset == 13 && sent.noteExpressionValue.noteId == overlapping &&
            sent.noteExpressionValue.typeId == 201074 && sent.noteExpressionValue.value == exactValue,
            "VST3 changed the note identity, timing or 32-bit controller value");
      check(eventOutputs.getEvent(1, sent) == kResultOk && sent.sampleOffset == 16 &&
            sent.noteExpressionValue.noteId == original && sent.noteExpressionValue.typeId == kTuningTypeID &&
            std::abs(sent.noteExpressionValue.value - .5) < 1e-9,
            "VST3 redirected the first voice's tuning to the overlapping note");
      eventInputs.clear();
      eventOutputs.clear();
      Event release{};
      release.type = Event::kNoteOffEvent;
      release.sampleOffset = 8;
      release.noteOff = {0, 60, .25f, original, 0};
      check(eventInputs.addEvent(release) == kResultOk, "Could not stage a VST3 voice release");
      expression.noteExpressionValue = {kTuningTypeID, original, .75};
      check(eventInputs.addEvent(expression) == kResultOk, "Could not stage an expression after voice release");
      check(processor->process(data) == kResultOk && eventOutputs.getEventCount() == 1 &&
            eventOutputs.getEvent(0, sent) == kResultOk && sent.type == Event::kNoteOffEvent &&
            sent.noteOff.noteId == original && values[1][21] == 0.f,
            "VST3 retained a released voice in its expression mapping");
      eventInputs.clear();
      eventOutputs.clear();
      Event stalePressure{};
      stalePressure.type = Event::kPolyPressureEvent;
      stalePressure.sampleOffset = 17;
      stalePressure.polyPressure = {0, 60, .75f, original};
      check(eventInputs.addEvent(stalePressure) == kResultOk, "Could not stage pressure after note release");
      check(processor->process(data) == kResultOk && eventOutputs.getEventCount() == 0 && values[1][17] == 0.f,
            "VST3 forwarded pressure to a released voice");

      eventInputs.clear();
      eventOutputs.clear();
      constexpr double valueMax = 4294967295.0;
      for (const auto& item : cell::test::expressivePerformance) {
        Event staged{};
        staged.sampleOffset = item.frame;
        const int16 channel = (item.first >> 16) & 15;
        const int16 pitch = (item.first >> 8) & 127;
        const auto velocity = float(item.second >> 16) / 65535.f;
        switch ((item.first >> 20) & 15) {
          case 9: staged.type = Event::kNoteOnEvent;
            staged.noteOn = {channel, pitch, 0, velocity, 0, item.voice}; break;
          case 8: staged.type = Event::kNoteOffEvent;
            staged.noteOff = {channel, pitch, velocity, item.voice, 0}; break;
          case 6: staged.type = Event::kNoteExpressionValueEvent;
            staged.noteExpressionValue = {kTuningTypeID, item.voice, item.second / valueMax}; break;
          case 10: staged.type = Event::kPolyPressureEvent;
            staged.polyPressure = {channel, pitch, float(item.second / valueMax), item.voice}; break;
          default: check(false, "Unsupported event in expressive take");
        }
        check(eventInputs.addEvent(staged) == kResultOk, "Could not stage the shared expressive take in VST3");
      }
      const auto& take = cell::test::expressivePerformance;
      check(processor->process(data) == kResultOk && eventOutputs.getEventCount() == int32(take.size()),
            "VST3 lost events from the shared expressive take");
      for (std::size_t index = 0; index < take.size(); ++index) {
        Event expected{}, actual{};
        check(eventInputs.getEvent(int32(index), expected) == kResultOk &&
              eventOutputs.getEvent(int32(index), actual) == kResultOk &&
              actual.sampleOffset == expected.sampleOffset && actual.type == expected.type,
              "VST3 changed the take's event type or timing");
        const auto frame = actual.sampleOffset;
        switch (actual.type) {
          case Event::kNoteOnEvent:
            check(actual.noteOn.noteId == expected.noteOn.noteId && actual.noteOn.channel == expected.noteOn.channel &&
                  actual.noteOn.pitch == expected.noteOn.pitch && actual.noteOn.velocity == expected.noteOn.velocity,
                  "VST3 changed a note-on"); break;
          case Event::kNoteOffEvent:
            check(actual.noteOff.noteId == expected.noteOff.noteId && actual.noteOff.channel == expected.noteOff.channel &&
                  actual.noteOff.pitch == expected.noteOff.pitch && actual.noteOff.velocity == expected.noteOff.velocity,
                  "VST3 changed a release or its velocity"); break;
          case Event::kPolyPressureEvent:
            check(actual.polyPressure.noteId == expected.polyPressure.noteId && actual.polyPressure.channel == expected.polyPressure.channel &&
                  actual.polyPressure.pitch == expected.polyPressure.pitch && actual.polyPressure.pressure == expected.polyPressure.pressure &&
                  values[1][frame] == 128.f + actual.polyPressure.pitch, "VST3 changed per-note pressure"); break;
          case Event::kNoteExpressionValueEvent:
            check(actual.noteExpressionValue.noteId == expected.noteExpressionValue.noteId &&
                  actual.noteExpressionValue.typeId == kTuningTypeID &&
                  actual.noteExpressionValue.value == expected.noteExpressionValue.value &&
                  values[1][frame] == 128.f + ((take[index].first >> 8) & 127), "VST3 changed per-note pitch"); break;
          default: check(false, "Unexpected event returned for expressive take");
        }
      }
      std::cout << "PASS: VST3 shared expressive take\n";
      processor->setProcessing(false);
      component->setActive(false);
    }
  check(count == 1, "Transport VST3 factory did not expose one component");
}
#endif
} // namespace
int main(int argc, char **argv) {
  try {
    if (argc == 2 && std::string_view(argv[1]) == "--help") {
      std::cout << "Usage: " << argv[0] << " <transport-fixture-plugin> [--dump <bank.syx>]\n";
      return 0;
    }
    check((argc == 2 || (argc == 4 && std::string_view(argv[2]) == "--dump")) &&
              !std::string_view(argv[1]).starts_with("--"),
          "Usage: <transport-fixture-plugin> [--dump <bank.syx>]");
    run(argv[1], argc == 4 ? argv[3] : nullptr);
    std::cout << "PASS: real adapter valid/missing/NaN/infinite/nonpositive "
                 "tempo and parameter segmentation\n";
  } catch (const std::exception &e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
