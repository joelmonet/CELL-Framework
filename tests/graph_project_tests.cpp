// Original Cell Framework implementation; see LICENSE.
#include <cell/files.hpp>
#include <cell/graph_project.hpp>
#include <cell/hash.hpp>
#include <cell/json.hpp>
#include <cell/uuid.hpp>
#include <array>
#include <cfenv>
#include <iostream>
#include <thread>

namespace {
using namespace cell;

void check(bool ok, const char* message) {
    if (!ok)
        throw std::runtime_error(message);
}

template<class Action>
void rejects(Action action, std::string_view detail) {
    try {
        action();
    } catch (const std::runtime_error& error) {
        check(std::string_view(error.what()).find(detail) != std::string_view::npos, error.what());
        return;
    }
    throw std::runtime_error("Invalid graph project was accepted");
}

void test(const File& root) {
    const auto graph = graph::Document::parse(R"({
        "schema":"cell.graph.v3","sampleRate":48000,
        "nodes":[{"id":"gain","type":"gain","gainDb":0}],
        "connections":[{"from":"input","to":"gain"},{"from":"gain","to":"output"}],
        "intents":[{"id":"level","name":"Level","bindings":[
            {"node":"gain","parameter":"gainDb","atZero":-6,"atOne":0}]}],
        "automation":[{"sample":2,"intent":"level","value":1}]
    })");
    const auto wave = root.getChildFile("source.wav");
    audio::WaveFileOptions options;
    options.channels = 1;
    options.timeReferenceSamples = 128;
    std::array<float, 17003> original{};
    original[0] = .25f;
    original.back() = -.5f;
    const float* input[]{original.data()};
    {
        auto writer = audio::createWaveFile(wave, options);
        check(writer->write(input, 1, static_cast<int>(original.size())) && writer->finish().wasOk(),
              "Could not create source audio");
    }

    const auto first = root.getChildFile("first.cellgraph");
    const auto second = root.getChildFile("second.cellgraph");
    graph::saveProject(first, graph, wave);
    graph::saveProject(second, graph, wave);
    const auto bytes = files::readBounded(first.nativePath(), 128 * 1024);
    check(bytes == files::readBounded(second.nativePath(), 128 * 1024),
          "Identical project inputs produced different containers");

    rejects([&] { graph::saveProject(first, graph, wave); }, "");
    check(bytes == files::readBounded(first.nativePath(), 128 * 1024), "Failed save overwrote the project");
    const auto cancelled = root.getChildFile("cancelled.cellgraph");
    const auto filesBefore = root.findChildFiles(File::findFiles, false).size();
    rejects([&] {
        graph::saveProject(cancelled, graph, wave, [&] {
            if (root.findChildFiles(File::findFiles, false).size() > filesBefore)
                throw std::runtime_error("cancelled");
        });
    }, "cancelled");
    check(!cancelled.exists() && root.findChildFiles(File::findFiles, false).size() == filesBefore,
          "Cancelled save leaked a project or a temporary file");

    const auto waveBytes = files::readBounded(wave.nativePath(), 128 * 1024);
    const auto extracted = root.getChildFile("extracted.wav");
    graph::extractProjectWave(first, extracted);
    check(waveBytes == files::readBounded(extracted.nativePath(), 128 * 1024),
          "Extraction changed the original WAVE bytes");
    check(wave.deleteFile(), "Could not remove source fixture");
    const auto edited = graph.withIntent("level", .5, 32);
    const auto revised = root.getChildFile("revised.cellgraph");
    graph::saveProjectWithGraph(revised, first, edited);
    check(graph::openProject(revised).graph.serialize() == edited.serialize(),
          "Project revision lost the replacement graph");
    const auto revisedWave = root.getChildFile("revised.wav");
    graph::extractProjectWave(revised, revisedWave);
    check(waveBytes == files::readBounded(revisedWave.nativePath(), 128 * 1024),
          "Project revision changed the embedded WAVE bytes");
    rejects([&] { graph::saveProjectWithGraph(first, first, edited); }, "");
    check(bytes == files::readBounded(first.nativePath(), 128 * 1024),
          "Project revision modified its input archive");

    const auto failedRevision = root.getChildFile("failed-revision.cellgraph");
    auto wrongRate = edited.serialize();
    wrongRate.replace(wrongRate.find("48000"), 5, "96000");
    const auto incompatible = graph::Document::parse(wrongRate);
    rejects([&] { graph::saveProjectWithGraph(failedRevision, first, incompatible); }, "sample rate");
    rejects([&] {
        graph::saveProjectWithGraph(failedRevision, first, edited, [] { throw std::runtime_error("cancelled"); });
    }, "cancelled");
    check(!failedRevision.exists(), "Failed revision published an archive");
    const auto reopened = graph::openProject(first);
    check(reopened.graph.serialize() == graph.serialize() && reopened.graph.intents().size() == 1,
          "Project changed the editable graph");
    check(reopened.source->info().timeReferenceSamples == 128 &&
          reopened.source->info().frames == static_cast<std::int64_t>(original.size()),
          "Embedded WAVE metadata changed");

    std::array<float, 17003> decoded{};
    float* output[]{decoded.data()};
    check(reopened.source->read(output, 1, 0, static_cast<int>(decoded.size())) && decoded == original,
          "Embedded audio differs from the original");
    std::array<float, 1> last{};
    float* tail[]{last.data()};
    check(reopened.source->read(tail, 1, static_cast<std::int64_t>(original.size() - 1), 1) &&
          last.front() == original.back(), "Embedded WAVE could not seek backwards");

    const auto referenceFile = root.getChildFile("reference.wav");
    graph::renderProject(reopened, referenceFile);
    const auto reference = audio::openAudioFile(referenceFile);
    const auto exact = graph::compareProjectRender(reopened, *reference);
    check(exact.matches && !exact.firstDifference && exact.maximumError == 0 && exact.rmsError == 0,
          "Render did not match its reference");

    const auto alteredFile = root.getChildFile("altered.wav");
    decoded[513] = .125f;
    const float* altered[]{decoded.data()};
    {
        auto writer = audio::createWaveFile(alteredFile, options);
        check(writer->write(altered, 1, static_cast<int>(decoded.size())) && writer->finish().wasOk(),
              "Could not write comparison fixture");
    }
    auto alteredReader = audio::openAudioFile(alteredFile);
    const auto mismatch = graph::compareProjectRender(reopened, *alteredReader);
    check(!mismatch.matches && mismatch.firstDifference && mismatch.firstDifference->frame == 513 &&
          mismatch.firstDifference->channel == 0 && mismatch.maximumError == .125 &&
          std::abs(mismatch.rmsError - .125 / std::sqrt(double(decoded.size()))) < 1e-12,
          "Regression report missed the changed sample or measured the wrong error");
    const auto tolerated = graph::compareProjectRender(reopened, *alteredReader, .125);
    check(tolerated.matches && tolerated.firstDifference, "Tolerance hid or rejected a permitted difference");
    check(!graph::compareProjectRender(reopened, *alteredReader, .124).matches,
          "Tolerance allowed a sample above the limit");
    rejects([&] { (void)graph::compareProjectRender(reopened, *alteredReader, -1); }, "tolerance");

    const auto strictRmsFile = root.getChildFile("strict-rms.cellgraph");
    const std::array imperfectReference{graph::NamedAsset{"reference", alteredFile}};
    graph::saveProjectWithAssets(strictRmsFile, graph, extracted, {"", imperfectReference, {.125, .0001}});
    const auto strictRms = graph::compareProjectReference(graph::openProject(strictRmsFile));
    check(!strictRms.matches && strictRms.maximumError == .125 && strictRms.rmsError > .0001,
          "Archive acceptance ignored its RMS limit");
    rejects([&] {
        graph::saveProjectWithAssets(root.getChildFile("invalid-tolerance.cellgraph"), graph, extracted,
                                     {"", imperfectReference, {.1, .2}});
    }, "render tolerance");

    const auto shorter = root.getChildFile("shorter.wav");
    {
        auto writer = audio::createWaveFile(shorter, options);
        check(writer->write(altered, 1, 1) && writer->finish().wasOk(), "Could not write short reference");
    }
    auto wrongLength = audio::openAudioFile(shorter);
    rejects([&] { (void)graph::compareProjectRender(reopened, *wrongLength); }, "frame count");

    for (const auto blockFrames : {31u, 512u, 1024u}) {
        const auto profile = graph::profileProject(reopened, blockFrames);
        check(profile.frames == static_cast<std::int64_t>(original.size()) &&
              profile.blockFrames == blockFrames && profile.channels == 1 && profile.sampleRate == 48000 &&
              profile.latencyFrames == 0 && profile.blocks == (original.size() + blockFrames - 1) / blockFrames,
              "Incorrect profile frame or block accounting");
        check(profile.slowestBlock && profile.slowestBlock->frames > 0 &&
              profile.slowestBlock->frames <= blockFrames &&
              profile.slowestBlock->firstFrame % blockFrames == 0 &&
              profile.slowestBlock->firstFrame + profile.slowestBlock->frames <= profile.frames &&
              !profile.slowestBlock->parallelBatches && !profile.slowestBlock->workerNodes &&
              !profile.slowestBlock->slowJoins && profile.slowestBlock->joinWaitNanoseconds == 0 &&
              profile.overBudgetWithoutDispatch == profile.overBudgetBlocks &&
              !profile.overBudgetWithSlowJoins && !profile.overBudgetWithBusyFallbacks &&
              profile.slowestBlock->nanoseconds >= 0 &&
              profile.processingNanoseconds >= profile.slowestBlock->nanoseconds &&
              profile.overBudgetBlocks <= profile.blocks &&
              profile.peakBudgetPercent >= profile.averageBudgetPercent,
              "Invalid profile timing or deadline accounting");
    }
    rejects([&] { (void)graph::profileProject(reopened, 0); }, "Profile block size");
    rejects([&] {
        (void)graph::profileProject(reopened, 128, [] { throw std::runtime_error("cancelled"); });
    }, "cancelled");

    const auto corrupted = root.getChildFile("corrupt.cellgraph");
    auto changed = bytes;
    changed[changed.size() - 33] ^= std::byte{1};
    check(corrupted.replaceWithData(changed.data(), changed.size()), "Failed to create corrupted project");
    rejects([&] { (void)graph::openProject(corrupted); }, "SHA-256 mismatch");
    rejects([&] { graph::saveProjectWithGraph(failedRevision, corrupted, edited); }, "SHA-256 mismatch");
    check(!failedRevision.exists(), "Corrupt input published a revised project");
    const auto failedExtraction = root.getChildFile("failed.wav");
    rejects([&] { graph::extractProjectWave(corrupted, failedExtraction); }, "SHA-256 mismatch");
    check(!failedExtraction.exists(), "Corrupt project published an extracted wave");
    check(corrupted.replaceWithData(bytes.data(), bytes.size() - 1), "Failed to create truncated project");
    rejects([&] { (void)graph::openProject(corrupted); }, "payload sizes");
}

void pacedProject(const File& root) {
    const auto graph = graph::Document::parse(R"({
        "schema":"cell.graph.v2","sampleRate":48000,"automation":[],
        "nodes":[{"id":"a","type":"gain","gainDb":0},{"id":"b","type":"gain","gainDb":0},
                 {"id":"sum","type":"gain","gainDb":0},
                 {"id":"c","type":"gain","gainDb":0},{"id":"d","type":"gain","gainDb":0}],
        "connections":[{"from":"input","to":"a"},{"from":"input","to":"b"},
                       {"from":"a","to":"sum"},{"from":"b","to":"sum"},
                       {"from":"sum","to":"c"},{"from":"sum","to":"d"},
                       {"from":"c","to":"output"},{"from":"d","to":"output"}]
    })");
    const auto wave = root.getChildFile("pacing.wav");
    audio::WaveFileOptions options;
    options.channels = 1;
    {
        auto writer = audio::createWaveFile(wave, options);
        std::array<float, 4 * 48> samples{};
        const float* data[]{samples.data()};
        check(writer->write(data, 1, static_cast<int>(samples.size())) && writer->finish().wasOk(),
              "Could not write pacing fixture");
    }
    graph::Project project{graph, audio::openAudioFile(wave)};
    auto pool = std::make_shared<graph::RenderPool>(2, 1);
    graph::PacedProfile cadence;
    // Each block lasts 1 ms. Force late reads outside the measured process
    // interval. Even a fast process cannot restore the original deadline.
    const auto profile = graph::profileProject(project, 48, [] {
        std::this_thread::sleep_for(std::chrono::milliseconds(6));
    }, pool, std::chrono::microseconds(0), nullptr, &cadence);
    check(profile.blocks == 4 && cadence.expiredAtEntry == 3 && cadence.deadlineMisses >= 3 &&
          cadence.deadlineMisses == profile.overBudgetBlocks + cadence.lateStartOnly &&
          cadence.longestMissRun == cadence.deadlineMisses && cadence.missesWithoutDispatch >= 3 &&
          profile.scheduling.deadlineFallbacks >= 6 && profile.scheduling.parallelBatches <= 2 &&
          profile.scheduling.parallelBatches + profile.scheduling.deadlineFallbacks == 8 &&
          cadence.worstMiss && !cadence.worstMiss->callerCpuNanoseconds &&
          cadence.worstMiss->block.firstFrame == 144 && cadence.worstMiss->lateNanoseconds > 0,
          "Paced deadlines rebased after a late read or dispatched expired work");

    graph::SerialBlockProfile serial;
    serial.blocks = 99;
    rejects([&] {
        (void)graph::profileProject(project, 48, [] { throw std::runtime_error("cancelled"); },
                                    pool, {}, &serial, &cadence);
    }, "cancelled");
    check(cadence.expiredAtEntry == 3 && serial.blocks == 99, "Cancelled run replaced pacing diagnostics");
}

void archivalProject(const File& root) {
    const auto graph = graph::Document::parse(R"({
        "schema":"cell.graph.v2","sampleRate":48000,
        "nodes":[{"id":"z","type":"delay","frames":3,"capabilityVersion":1},
                 {"id":"a","type":"gain","gainDb":-5.25}],
        "connections":[{"from":"input","to":"z"},{"from":"z","to":"a"},{"from":"a","to":"output"}],
        "automation":[{"sample":509,"node":"a","parameter":"gainDb","value":-2.25}]
    })");
    const auto wave = root.getChildFile("extracted.wav");
    const auto reference = root.getChildFile("archive-reference.wav");
    graph::renderProject({graph, audio::openAudioFile(wave)}, reference);
    const auto note = root.getChildFile("note.txt");
    const std::string noteText = "Original recording setup";
    check(note.replaceWithData(noteText.data(), noteText.size()), "Could not write archival note");
    const auto archive = root.getChildFile("archival.cellgraph");
    const std::array extras{graph::NamedAsset{"note", note}, graph::NamedAsset{"note-copy", note},
                            graph::NamedAsset{"reference", reference}, graph::NamedAsset{"source-copy", wave}};
    graph::saveProjectWithAssets(archive, graph, wave, {"fixture/portability", extras, {1e-6, 1e-7}});
    const auto project = graph::openProject(archive);
    const auto meta = json::read(project.manifest());
    const auto* capabilities = meta["nodeCapabilities"].array();
    check(meta["producerRevision"].text() == "fixture/portability" &&
          capabilities && capabilities->size() == 2 && (*capabilities)[0]["id"].text() == "a" &&
          (*capabilities)[1]["type"].text() == "delay" && *(*capabilities)[1]["version"].unsignedInteger() == 1 &&
          meta["assets"].object()->size() == 3 && project.assetDigest("note") == project.assetDigest("note-copy") &&
          project.assetDigest("source") == project.assetDigest("source-copy") &&
          *meta["render"]["blockFrames"].unsignedInteger() == 512 &&
          *meta["render"]["frames"].unsignedInteger() == 17006 &&
          *meta["render"]["timeReferenceSamples"].unsignedInteger() == 128 &&
          meta["render"]["referenceSha256"].text() == project.assetDigest("reference") &&
          project.renderTolerance().maximumAbsolute == 1e-6 && project.renderTolerance().maximumRms == 1e-7,
          "Archival manifest lost its recipe, acceptance criteria or deduplication");
    Sha256 noteHash;
    noteHash.update(std::as_bytes(std::span(noteText.data(), noteText.size())));
    check(noteHash.hex() == project.assetDigest("note"), "Asset digest is not the original content hash");
    check(!project.openAsset("missing"), "Missing digest exposed an asset");
    const auto extracted = root.getChildFile("notes-extracted.txt");
    graph::extractProjectAsset(archive, project.assetDigest("note-copy"), extracted);
    check(files::readBounded(note.nativePath(), 100) == files::readBounded(extracted.nativePath(), 100),
          "Asset extraction modified the original");
    const auto expected = audio::openWaveStream(project.openAsset(project.assetDigest("reference")));
    check(graph::compareProjectReference(project).matches, "Embedded render differs");
    const auto callerMode = std::fegetround();
    check(std::fesetround(FE_DOWNWARD) == 0, "Could not set host rounding mode");
    const auto comparison = graph::compareProjectRender(project, *expected);
    const auto modeAfterRender = std::fegetround();
    std::fesetround(callerMode);
    check(comparison.matches && modeAfterRender == FE_DOWNWARD, "Offline renderer used or changed host rounding");

    const auto unchanged = root.getChildFile("archival-copy.cellgraph");
    graph::saveProjectWithGraph(unchanged, archive, project.graph);
    const auto bytes = files::readBounded(archive.nativePath(), 512 * 1024);
    check(bytes == files::readBounded(unchanged.nativePath(), 512 * 1024), "Unchanged revision modified the archive");
    const auto revised = root.getChildFile("archival-edit.cellgraph");
    const std::array points{graph::AutomationPoint{"a", "gainDb", 512, -3}};
    graph::saveProjectWithGraph(revised, archive, graph.withAutomation(points));
    const auto edit = graph::openProject(revised);
    check(edit.assetDigest("reference").empty() && !edit.openAsset(project.assetDigest("reference")) &&
          edit.assetDigest("note") == project.assetDigest("note") &&
          edit.assetDigest("source") == project.assetDigest("source") &&
          edit.renderTolerance().maximumAbsolute == 1e-6, "Edit retained a stale reference or lost assets");
    rejects([&] { (void)graph::compareProjectReference(edit); }, "no embedded render reference");

    std::string badGraph = graph.serialize();
    const auto pin = badGraph.find("\"capabilityVersion\":1");
    check(pin != std::string::npos, "Explicit capability pin was lost");
    badGraph[pin + std::string_view("\"capabilityVersion\":").size()] = '2';
    try {
        (void)graph::Document::parse(badGraph);
        throw std::runtime_error("Unknown node version was accepted");
    } catch (const std::invalid_argument& error) {
        check(std::string_view(error.what()).find("capability version for z") != std::string_view::npos,
              "Wrong node capability diagnostic");
    }

    const auto tampered = root.getChildFile("archival-tampered.cellgraph");
    auto changed = bytes;
    const std::string_view text(reinterpret_cast<const char*>(changed.data()), changed.size());
    const auto block = text.find("\"blockFrames\":512");
    check(block != std::string_view::npos, "Stored render block size was lost");
    changed[block + std::string_view("\"blockFrames\":").size()] = std::byte{'6'};
    // Re-sign the container checksum to exercise the independent recipe check.
    Sha256 hash;
    hash.update(std::span(changed).first(changed.size() - 32));
    const auto checksum = hash.finish();
    std::copy(checksum.begin(), checksum.end(), changed.end() - 32);
    check(tampered.replaceWithData(changed.data(), changed.size()), "Could not create tampered recipe");
    rejects([&] { graph::openProject(tampered); }, "manifest does not match");
}

void legacyProject(const File& root) {
    const auto text = R"({"schema":"cell.graph.v1","sampleRate":48000,
        "nodes":[{"id":"echo","type":"gain","gainDb":0}],
        "connections":[{"from":"input","to":"echo"},{"from":"echo","to":"output"}],"automation":[]})";
    const auto wav = files::readBounded(root.getChildFile("extracted.wav").nativePath(), 128 * 1024);
    std::vector<std::byte> bytes;
    const auto append = [&](std::string_view string) {
        const auto raw = std::as_bytes(std::span(string.data(), string.size()));
        bytes.insert(bytes.end(), raw.begin(), raw.end());
    };
    const auto size = [&](std::uint64_t value) {
        for (unsigned i = 0; i < 64; i += 8)
            bytes.push_back(std::byte((value >> i) & 0xff));
    };
    append("CELLGP01");
    size(std::string_view(text).size());
    size(wav.size());
    append(text);
    bytes.insert(bytes.end(), wav.begin(), wav.end());
    Sha256 hash;
    hash.update(bytes);
    const auto digest = hash.finish();
    bytes.insert(bytes.end(), digest.begin(), digest.end());
    const auto legacy = root.getChildFile("legacy-v1.cellgraph");
    files::atomicWrite(legacy.nativePath(), bytes);
    const auto project = graph::openProject(legacy);
    check(project.assetDigest("source").size() == 64 &&
          audio::openWaveStream(project.openAsset(project.assetDigest("source")))->info().frames == 17003 &&
          project.graph.nodeCapabilities().front().version == 1, "Legacy archive did not migrate its asset identity");
    const auto revised = root.getChildFile("legacy-upgraded.cellgraph");
    graph::saveProjectWithGraph(revised, legacy, project.graph);
    check(graph::openProject(revised).assetDigest("source") == project.assetDigest("source"),
          "Legacy upgrade changed the asset identity");
}

void multichannelProject(const File& root) {
    const auto graph = graph::Document::parse(R"({
        "schema":"cell.graph.v2","sampleRate":48000,
        "nodes":[{"id":"layout","type":"channelMap","sources":[1,0,2,null,4,5]}],
        "connections":[{"from":"input","to":"layout"},{"from":"layout","to":"output"}],
        "automation":[]
    })");
    const auto input = root.getChildFile("surround.wav");
    const auto project = root.getChildFile("surround.cellgraph");
    const auto output = root.getChildFile("surround-render.wav");
    audio::WaveFileOptions options;
    options.channels = 6;
    options.channelMask = 0x3f;
    options.timeReferenceSamples = 48;
    const std::array<float, 6> source{.125f, .25f, .375f, .5f, .625f, .75f};
    std::array<const float*, 6> inputs;
    for (std::size_t c = 0; c < inputs.size(); ++c)
        inputs[c] = &source[c];
    {
        auto writer = audio::createWaveFile(input, options);
        check(writer->write(inputs.data(), 6, 1) && writer->finish().wasOk(), "Could not write surround source");
    }
    graph::saveProject(project, graph, input);
    const auto restored = graph::openProject(project);
    graph::renderProject(restored, output);
    const auto render = audio::openAudioFile(output);
    check(render->info().channels == 6 && render->info().channelMask == options.channelMask &&
          render->info().timeReferenceSamples == options.timeReferenceSamples,
          "Surround render lost channel layout or time reference");
    std::array<float, 6> decoded{};
    std::array<float*, 6> channels;
    for (std::size_t c = 0; c < channels.size(); ++c)
        channels[c] = &decoded[c];
    check(render->read(channels.data(), 6, 0, 1) &&
          decoded == std::array<float, 6>{.25f, .125f, .375f, 0, .625f, .75f},
          "Surround project lane order changed");
    check(graph::compareProjectRender(restored, *render).matches, "Surround render failed its own reference check");
}

} // namespace

int main() {
    File root;
    try {
        root = File::getSpecialLocation(File::tempDirectory).getChildFile("cell-project-" + Uuid().toString());
        check(root.createDirectory().wasOk(), "Could not create private project test workspace");
        test(root);
        pacedProject(root);
        archivalProject(root);
        legacyProject(root);
        multichannelProject(root);
        check(root.deleteRecursively(), "Could not clean up project test workspace");
    } catch (const std::exception& error) {
        if (root.exists())
            root.deleteRecursively();
        std::cerr << error.what() << '\n';
        return 1;
    }
}
