// Original Cell Framework implementation; see LICENSE.
#include <cell/files.hpp>
#include <cell/graph_project.hpp>
#include <cell/midi_tools.hpp>
#include <cell/smf.hpp>
#include <cell/uuid.hpp>
#include "allocation_watch.hpp"
#include <iostream>

namespace {
using namespace cell;
constexpr unsigned boundary = 76800;

void check(bool value, const char* why) {
    if (!value) throw std::runtime_error(why);
}

void timelineContract(const MusicalTimeline& timeline) {
    check(timeline.bpmAt(0) == 120 && timeline.bpmAt(38400) == 150 && timeline.bpmAt(boundary) == 180,
          "Tempo ramp did not interpolate in sample time");
    check(std::abs(timeline.quarterAt(38400) - 1.8) < 1e-12 && timeline.quarterAt(boundary) == 4 &&
          timeline.sampleAtQuarter(1.8) == 38400 && timeline.sampleAtQuarter(4) == boundary &&
          !timeline.sampleAtQuarter(-1), "Beat and sample conversions disagree");
    const auto atChange = timeline.meterPositionAt(boundary);
    const auto nextGroup = timeline.meterPositionAt(boundary + 16000);
    const auto finalGroup = timeline.meterPositionAt(boundary + 32000);
    const auto nextBar = timeline.meterPositionAt(boundary + 56000);
    check(timeline.meterAt(boundary - 1)->numerator == 4 &&
          timeline.meterAt(boundary)->denominator == 8 && atChange->bar == 2 && atChange->unitInBar == 0 &&
          nextGroup->accentGroup == 1 && finalGroup->accentGroup == 2 && nextBar->bar == 3,
          "The 2+2+3 accent grouping or bar anchor moved");
    const auto start = timeline.transportAt(0, true);
    const auto mid = advanceTransport(start, timeline.sampleRate(), 38400);
    const auto change = timeline.transportAt(boundary, true);
    check(timeline.nextChangeAfter(0) == boundary && !timeline.nextChangeAfter(boundary) &&
          start.playing && start.tempoValid && start.beatPositionValid && start.samplePositionValid &&
          start.timeSignatureValid && start.numerator == 4 && start.key && start.key->scale == 2741 &&
          mid.samplePosition == 38400 && mid.tempo == 150 && std::abs(mid.beatPosition - 1.8) < 1e-12 &&
          change.barPositionValid && change.barNumber == 2 && change.barStartBeat == 4 &&
          change.numerator == 7 && change.denominator == 8 && change.key && change.key->scale == 1453,
          "A DAW transport snapshot disagrees with the authored tempo, meter or key");
    const MusicalTimeline pickup(48000, {{0, 120}}, {{0, 0, 4, 4, {2, 2}, 1}});
    check(pickup.meterPositionAt(0)->unitInBar == 3 && pickup.meterPositionAt(24000)->bar == 1,
          "Pickup did not lead to the next downbeat");
    const MusicalTimeline slowing(48000, {{0, 180, true}, {boundary, 120}});
    check(slowing.bpmAt(38400) == 150 && slowing.sampleAtQuarter(slowing.quarterAt(63991)) == 63991,
          "Inverse conversion failed on a falling tempo ramp");
    const MusicalTimeline lanes(48000, {{0, 120}, {96, 180}}, {{64, 0, 7, 8}}, {{32, 3, 1453}});
    const auto stopped = lanes.transportAt(32, false);
    check(lanes.nextChangeAfter(0) == 32 && lanes.nextChangeAfter(32) == 64 &&
          lanes.nextChangeAfter(64) == 96 && !lanes.nextChangeAfter(96) &&
          !lanes.transportAt(0, false).key && !lanes.transportAt(0, false).timeSignatureValid &&
          !stopped.playing && stopped.key && stopped.key->tonic == 3,
          "The host scheduler did not find independent meter and tonal changes");
    try {
        (void)MusicalTimeline(48000, {{0, 120}}, {{0, 1, 7, 8, {2, 2, 2}}});
        throw std::runtime_error("Invalid accent grouping was accepted");
    } catch (const std::invalid_argument&) {}
}

void graphClock(const graph::Document& document) {
    constexpr unsigned count = boundary + 500;
    const auto render = [&](unsigned size, bool useHost = false) {
        graph::Player player(document, {48000, size, 1});
        std::vector<float> audio(count, 1.f);
        const auto& timeline = *document.musicalTimeline();
        cell_test::allocations = cell_test::deletions = 0;
        cell_test::audio = true;
        bool ok = true;
        for (unsigned offset = 0; offset < count;) {
            float* channel[]{audio.data() + offset};
            auto frames = std::min(size, count - offset);
            if (useHost) {
                if (const auto next = timeline.nextChangeAfter(offset); next && *next - offset < frames)
                    frames = static_cast<unsigned>(*next - offset);
                ok &= player.process({channel, 1, frames}, timeline.transportAt(offset, true));
            } else {
                ok &= player.process({channel, 1, frames});
            }
            offset += frames;
        }
        cell_test::audio = false;
        check(ok && cell_test::allocations == 0 && cell_test::deletions == 0, "Ramp allocated on the audio thread");
        return audio;
    };
    const auto a = render(257);
    check(a == render(113), "Block partitioning changed the ramp phase");
    const auto hostRender = render(257, true);
    const auto reblockedHost = render(113, true);
    for (std::size_t n = 0; n < a.size(); ++n)
        check(std::abs(hostRender[n] - a[n]) < 1e-6f && std::abs(reblockedHost[n] - hostRender[n]) < 1e-6f,
              "The host-driven modulation disagrees with the authored ramp or changes with block size");
    check(std::abs(a[38400] - dbToGain(-4.8f)) < 1e-6f && std::abs(a[boundary] - 1) < 1e-6f &&
          a[boundary - 1] < a[boundary] && a[boundary] < a[boundary + 1],
          "LFO phase did not integrate the ramp through its boundary");

    graph::Player loop(document, {48000, 16, 1});
    Transport host;
    host.tempo = 180;
    host.tempoValid = host.beatPositionValid = host.playing = true;
    host.looping = true;
    std::array<float, 16> first, crossed, repeated;
    first.fill(1); crossed.fill(1); repeated.fill(1);
    float* out[]{first.data()};
    host.beatPosition = 3.75;
    check(loop.process({out, 1, 16}, host), "Host loop start failed");
    out[0] = crossed.data();
    host.beatPosition = 4.25;
    check(loop.process({out, 1, 16}, host) && first != crossed, "Host phase did not cross the meter boundary");
    out[0] = repeated.data();
    host.beatPosition = 3.75;
    check(loop.process({out, 1, 16}, host) && first == repeated, "Host loop did not reanchor phase");
}

void midiKey(const MusicalTimeline& timeline) {
    midi::Tools tools;
    midi::Buffer output;
    output.prepare();
    // E stays E in C major and maps to E-flat in C minor. The first
    // note-off must still go to the original E after the key change.
    const std::array<MidiEvent, 4> events{{
        {1, {0x90, 64, 90}}, {2, {0x90, 64, 91}},
        {3, {0x80, 64, 24}}, {4, {0x80, 64, 25}}
    }};
    check(tools.processInKey(8, events, output, timeline, boundary - 2) && output.events().size() == 4 &&
          output.events()[0].data[1] == 64 && output.events()[1].data[1] == 63 &&
          output.events()[2].data == std::array<std::uint8_t, 3>{0x80, 64, 24} &&
          output.events()[3].data == std::array<std::uint8_t, 3>{0x80, 63, 25} &&
          tools.stats().held == 0, "Key change changed the address or velocity of a held note's release");
}

void midiImport() {
    using midi::Message;
    const std::array<std::uint8_t, 4> four{4, 2, 24, 8}, seven{7, 3, 24, 8};
    const std::array<std::uint8_t, 2> zero{0, 0}, minor{255, 1};
    const midi::SmfFile midiFile{1, 480, {
        {{0, Message::metaEvent(0x58, four)}, {0, Message::metaEvent(0x59, zero)},
         {1920, Message::metaEvent(0x58, seven)}},
        {{1920, Message::metaEvent(0x59, minor)}, {1920, Message::tempoMetaEvent(400000)}}}};
    const auto timeline = midi::importMusicalTimeline(midiFile, 48000);
    check(timeline.bpmAt(0) == 120 && timeline.bpmAt(96000) == 150 &&
          timeline.meterAt(96000)->bar == 2 &&
          timeline.meterAt(96000)->numerator == 7 && timeline.keyAt(95999)->tonic == 0 &&
          timeline.keyAt(96000)->tonic == 2 && timeline.keyAt(96000)->scale == 1453,
          "MIDI key and meter changes were not imported at the correct PPQ time");
}

void archive(const graph::Document& document) {
    const auto folder = File::getSpecialLocation(File::tempDirectory).getChildFile("cell-music-" + Uuid().toString());
    check(folder.createDirectory().wasOk(), "Could not create archive test directory");
    struct Cleanup { File folder; ~Cleanup() { folder.deleteRecursively(); } } cleanup{folder};
    const auto wave = folder.getChildFile("source.wav"), file = folder.getChildFile("project.cellgraph");
    auto writer = audio::createWaveFile(wave, {48000, 1, 32, true});
    const float value = .5f;
    const float* channel[]{&value};
    check(writer->write(channel, 1, 1) && writer->finish().wasOk(), "Could not write test WAVE");
    writer.reset();
    graph::saveProject(file, document, wave);
    check(wave.deleteFile(), "Archive fixture still needs its loose source");
    const auto restored = graph::openProject(file);
    check(restored.graph.musicalTimeline() && restored.graph.serialize() == document.serialize(),
          "Archive lost its musical timeline");
    timelineContract(*restored.graph.musicalTimeline());
}
} // namespace

int main(int argc, char** argv) {
    try {
        check(argc == 2, "Expected the musical timeline fixture path");
        const auto raw = files::readBounded(std::filesystem::path(argv[1]), 8192);
        const auto graph = graph::Document::parse({reinterpret_cast<const char*>(raw.data()), raw.size()});
        check(graph.musicalTimeline(), "Graph fixture lost its timeline");
        timelineContract(*graph.musicalTimeline());
        const auto attached = graph.withMusicalTimeline(*graph.musicalTimeline());
        graphClock(attached);
        midiKey(*graph.musicalTimeline());
        midiImport();
        archive(graph);
        std::cout << "PASS tempo ramps, grouped meter, pickup, MIDI import, key-aware release, reopen and loop phase\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
