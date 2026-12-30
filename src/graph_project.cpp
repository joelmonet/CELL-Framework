// Original Cell Framework implementation; see LICENSE.
#include <cell/graph_project.hpp>
#include <cell/files.hpp>
#include <cell/hash.hpp>
#include <cell/json.hpp>
#include <cell/realtime.hpp>
#include <cell/uuid.hpp>
#include <array>
#include <bit>
#include <chrono>
#include <cfenv>
#include <cstring>
#include <mutex>
#include <thread>
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#else
#include <time.h>
#endif

namespace cell::graph {
namespace {

using json::Value;
constexpr std::string_view legacyMagic = "CELLGP01", projectMagic = "CELLGP02";
constexpr std::size_t legacyHeaderSize = 24, headerSize = 32, digestSize = 32;
constexpr std::size_t graphLimit = 8u * 1024 * 1024, manifestLimit = 128u * 1024, aliasLimit = 65;
constexpr std::uint32_t renderBlockFrames = 512;

void require(bool condition, const char* message) {
    if (!condition)
        throw std::runtime_error(message);
}

void putSize(std::span<std::byte, 8> field, std::uint64_t value) {
    for (auto& b : field) {
        b = std::byte(value & 0xff);
        value >>= 8;
    }
}

std::uint64_t getSize(std::span<const std::byte, 8> field) {
    std::uint64_t value{};
    for (std::size_t i = field.size(); i-- > 0;)
        value = (value << 8) | std::to_integer<unsigned>(field[i]);
    return value;
}

struct AssetFile {
    explicit AssetFile(std::unique_ptr<FileInputStream> input) : stream(std::move(input)) {}
    std::unique_ptr<FileInputStream> stream;
    std::mutex mutex;
};

struct AssetRange {
    std::shared_ptr<AssetFile> file;
    std::int64_t offset, length;
};

// Verified ranges retain the original open handle. A decoder and attachment
// readers can seek independently, even when reading on different workers.
class AssetSlice final : public InputStream {
public:
    explicit AssetSlice(AssetRange range) : range_(std::move(range)) {}
    int read(void* data, int count) override {
        if (count <= 0 || position_ == range_.length)
            return 0;
        const auto size = static_cast<int>(std::min<std::int64_t>(count, range_.length - position_));
        std::lock_guard lock(range_.file->mutex);
        auto& stream = *range_.file->stream;
        if (!stream.setPosition(range_.offset + position_))
            return 0;
        const auto actual = stream.read(data, size);
        if (actual > 0)
            position_ += actual;
        return actual;
    }
    std::int64_t getPosition() const override { return position_; }
    std::int64_t getTotalLength() const override { return range_.length; }
    bool setPosition(std::int64_t position) override {
        if (position < 0 || position > range_.length)
            return false;
        position_ = position;
        return true;
    }
    bool isExhausted() const override { return position_ == range_.length; }
private:
    AssetRange range_;
    std::int64_t position_{};
};

using Aliases = std::map<std::string, std::string, std::less<>>;
using Blobs = std::map<std::string, AssetRange, std::less<>>;

void checkSource(const Document& graph, const audio::AudioFileInfo& info) {
    require(info.sampleRate == graph.sampleRate() && info.channels >= 1 && info.channels <= 64,
            "Graph project needs 1–64 WAVE channels at the graph sample rate");
    require(graph.requiredChannels() == 0 || info.channels == graph.requiredChannels(),
            "WAVE channel count does not match the graph width");
}

std::string transfer(InputStream& stream, std::uint64_t remaining, const audio::FileWorkCheck& check,
                     Sha256* archiveHash = nullptr, files::AtomicWriter* destination = nullptr) {
    Sha256 assetHash;
    std::array<std::byte, 65536> buffer{};
    while (remaining) {
        if (check)
            check();
        const auto bytes = std::span(buffer).first(
            static_cast<std::size_t>(std::min<std::uint64_t>(remaining, buffer.size())));
        require(stream.readFully(bytes), "Graph project asset ended early");
        assetHash.update(bytes);
        if (archiveHash)
            archiveHash->update(bytes);
        if (destination)
            destination->write(bytes);
        remaining -= bytes.size();
    }
    return assetHash.hex();
}

std::string hashText(std::string_view text) {
    Sha256 hash;
    hash.update(std::as_bytes(std::span(text.data(), text.size())));
    return hash.hex();
}

bool validAlias(std::string_view name) {
    return !name.empty() && name.size() <= 64 && name != "." && name != ".." &&
           name.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-") == name.npos;
}

bool validDigest(std::string_view digest) {
    return digest.size() == 64 && digest.find_first_not_of("0123456789abcdef") == digest.npos;
}

bool validRevision(std::string_view revision) {
    return revision.size() <= 128 && revision.find_first_not_of(
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789._-+/") == revision.npos;
}

bool validTolerance(RenderTolerance tolerance) noexcept {
    return std::isfinite(tolerance.maximumAbsolute) && tolerance.maximumAbsolute >= 0 &&
           std::isfinite(tolerance.maximumRms) && tolerance.maximumRms >= 0 &&
           tolerance.maximumRms <= tolerance.maximumAbsolute;
}

std::string buildManifest(const Document& graph, std::string_view graphText, const audio::AudioFileInfo& info,
                          const Aliases& aliases, const Blobs& blobs, const std::string& producerRevision,
                          std::optional<RenderTolerance> tolerance) {
    Value::Array nodes;
    for (const auto& capability : graph.nodeCapabilities())
        nodes.emplace_back(Value::Object{{"id", Value(capability.id)},
            {"type", Value(std::string(capability.type))}, {"version", Value(capability.version)}});
    Value::Object assetNames;
    for (const auto& [name, digest] : aliases)
        assetNames.emplace(name, Value(digest));
    Value::Object assetSizes;
    for (const auto& [digest, asset] : blobs)
        assetSizes.emplace(digest, Value(asset.length));
    require(info.frames >= 0 && info.frames <= INT64_MAX - graph.renderFlushFrames(),
            "Graph project render length exceeds signed file addressing");
    Value::Object render{
        {"recipe", Value("cell.graph.offline.v1")}, {"format", Value("wave-float32")},
        {"blockFrames", Value(renderBlockFrames)}, {"sampleRate", Value(graph.sampleRate())},
        {"sourceFrames", Value(info.frames)}, {"channels", Value(info.channels)},
        {"channelMask", Value(info.channelMask)}, {"latencyFrames", Value(graph.latency())},
        {"tailFrames", Value(graph.tail())}, {"frames", Value(info.frames + graph.renderFlushFrames())}};
    if (tolerance) {
        render.emplace("tolerance", Value(Value::Object{
            {"maximumAbsolute", Value(tolerance->maximumAbsolute)}, {"maximumRms", Value(tolerance->maximumRms)}}));
        render.emplace("timeReferenceSamples", info.timeReferenceSamples ? Value(*info.timeReferenceSamples) : Value{});
        if (const auto reference = aliases.find("reference"); reference != aliases.end())
            render.emplace("referenceSha256", Value(reference->second));
    }
    return json::write(Value(Value::Object{
        {"schema", Value("cell.graph-project.v2")},
        {"producerRevision", Value(producerRevision)},
        {"graphSha256", Value(hashText(graphText))},
        {"nodeCapabilities", Value(std::move(nodes))},
        {"aliases", Value(std::move(assetNames))},
        {"assets", Value(std::move(assetSizes))},
        {"render", Value(std::move(render))}
    }));
}

std::shared_ptr<audio::AudioFileReader> openSource(const Document& graph, const Aliases& aliases,
                                                  const Blobs& blobs, const audio::FileWorkCheck& check) {
    const auto& bytes = blobs.at(aliases.at("source"));
    require(bytes.length >= 12, "Cannot open graph project source WAVE");
    auto wave = audio::openWaveStream(std::make_unique<AssetSlice>(bytes), check);
    checkSource(graph, wave->info());
    return wave;
}

void checkReference(const Document& graph, const audio::AudioFileInfo& source, const Aliases& aliases,
                    const Blobs& blobs, const audio::FileWorkCheck& check) {
    const auto entry = aliases.find("reference");
    if (entry == aliases.end())
        return;
    const auto reference = audio::openWaveStream(std::make_unique<AssetSlice>(blobs.at(entry->second)), check);
    const auto& info = reference->info();
    require(info.sampleRate == source.sampleRate && info.channels == source.channels &&
            source.frames >= 0 && source.frames <= INT64_MAX - graph.renderFlushFrames() &&
            info.frames == source.frames + graph.renderFlushFrames(),
            "Embedded reference sample rate, channels or frame count differs from the project render");
}

void writeArchive(const File& destination, const Document& graph, const Aliases& aliases,
                  const Blobs& blobs, const std::string& producerRevision, RenderTolerance tolerance,
                  const audio::FileWorkCheck& check) {
    require(validTolerance(tolerance), "Invalid graph project render tolerance");
    const auto& graphText = graph.serialize();
    require(!graphText.empty() && graphText.size() <= graphLimit, "Invalid graph project document size");
    const auto source = openSource(graph, aliases, blobs, check);
    checkReference(graph, source->info(), aliases, blobs, check);
    const auto manifest = buildManifest(graph, graphText, source->info(), aliases, blobs, producerRevision, tolerance);
    require(manifest.size() <= manifestLimit, "Graph project manifest is too large");

    std::uint64_t assetBytes{};
    const auto budget = static_cast<std::uint64_t>(INT64_MAX) -
                        headerSize - digestSize - graphText.size() - manifest.size();
    for (const auto& [digest, asset] : blobs) {
        require(static_cast<std::uint64_t>(asset.length) <= budget - assetBytes,
                "Graph project exceeds signed file addressing");
        assetBytes += static_cast<std::uint64_t>(asset.length);
    }
    std::array<std::byte, headerSize> header{};
    std::memcpy(header.data(), projectMagic.data(), projectMagic.size());
    putSize(std::span(header).subspan<8, 8>(), graphText.size());
    putSize(std::span(header).subspan<16, 8>(), assetBytes);
    putSize(std::span(header).subspan<24, 8>(), manifest.size());
    files::AtomicWriter output(destination.nativePath());
    Sha256 hash;
    const auto write = [&](std::span<const std::byte> bytes) {
        hash.update(bytes);
        output.write(bytes);
    };
    write(header);
    write(std::as_bytes(std::span(graphText.data(), graphText.size())));
    write(std::as_bytes(std::span(manifest.data(), manifest.size())));
    for (const auto& [digest, asset] : blobs) {
        AssetSlice stream(asset);
        require(transfer(stream, asset.length, check, &hash, &output) == digest,
                "Graph project asset changed while packing");
    }
    output.write(hash.finish());
    if (check)
        check();
    output.commit();
}

} // namespace

class ProjectArchive {
public:
    std::string manifest, producerRevision;
    std::optional<RenderTolerance> tolerance;
    Aliases aliases;
    Blobs blobs;
};

Project::Project(Document document, std::shared_ptr<audio::AudioFileReader> input,
                 std::shared_ptr<const ProjectArchive> archive)
    : graph(std::move(document)), source(std::move(input)), archive_(std::move(archive)) {}

std::string_view Project::manifest() const noexcept {
    return archive_ ? std::string_view(archive_->manifest) : std::string_view{};
}

RenderTolerance Project::renderTolerance() const noexcept {
    return archive_ ? archive_->tolerance.value_or(RenderTolerance{}) : RenderTolerance{};
}

std::string_view Project::assetDigest(std::string_view name) const noexcept {
    if (!archive_)
        return {};
    const auto it = archive_->aliases.find(name);
    return it == archive_->aliases.end() ? std::string_view{} : std::string_view(it->second);
}

std::unique_ptr<InputStream> Project::openAsset(std::string_view sha256) const {
    if (!archive_)
        return {};
    const auto it = archive_->blobs.find(sha256);
    return it == archive_->blobs.end() ? nullptr : std::make_unique<AssetSlice>(it->second);
}

void saveProject(const File& destination, const Document& graph, const File& wave,
                 const audio::FileWorkCheck& check) {
    saveProjectWithAssets(destination, graph, wave, {}, check);
}

void saveProjectWithAssets(const File& destination, const Document& graph, const File& wave,
                           const ProjectOptions& options, const audio::FileWorkCheck& check) {
    require(options.assets.size() < aliasLimit, "Too many graph project asset names");
    require(validTolerance(options.tolerance), "Invalid graph project render tolerance");
    require(validRevision(options.producerRevision), "Invalid graph project producer revision");
    Aliases aliases;
    Blobs blobs;
    const auto add = [&](const std::string& name, const File& path) {
        require(validAlias(name) && !aliases.contains(name), "Invalid or duplicate graph project asset name");
        auto input = path.createInputStream();
        require(input && input->getTotalLength() >= 0, "Cannot open graph project asset");
        const auto length = input->getTotalLength();
        const auto digest = transfer(*input, length, check);
        if (!blobs.contains(digest))
            blobs.emplace(digest, AssetRange{std::make_shared<AssetFile>(std::move(input)), 0, length});
        aliases.emplace(name, digest);
    };
    add("source", wave);
    for (const auto& asset : options.assets)
        add(asset.name, asset.file);
    writeArchive(destination, graph, aliases, blobs, options.producerRevision, options.tolerance, check);
}

Project openProject(const File& file, const audio::FileWorkCheck& check) {
    auto input = file.createInputStream();
    require(input && input->getTotalLength() >= static_cast<std::int64_t>(legacyHeaderSize + digestSize),
            "Cannot read graph project header");
    auto backing = std::make_shared<AssetFile>(std::move(input));
    auto& stream = *backing->stream;
    std::array<std::byte, headerSize> header{};
    require(stream.readFully(std::span(header).first(legacyHeaderSize)), "Cannot read graph project header");
    const std::string_view version(reinterpret_cast<const char*>(header.data()), projectMagic.size());
    const bool legacy = version == legacyMagic;
    require(legacy || version == projectMagic, "Unsupported graph project header");
    const auto headerBytes = legacy ? legacyHeaderSize : headerSize;
    if (!legacy)
        require(stream.readFully(std::span(header).subspan(legacyHeaderSize)), "Cannot read graph project header");
    const auto graphBytes = getSize(std::span(header).subspan<8, 8>());
    const auto assetBytes = getSize(std::span(header).subspan<16, 8>());
    const auto manifestBytes = getSize(std::span(header).subspan<24, 8>());
    require(stream.getTotalLength() >= static_cast<std::int64_t>(headerBytes + digestSize),
            "Cannot read graph project header");
    const auto payload = static_cast<std::uint64_t>(stream.getTotalLength()) - headerBytes - digestSize;
    require(graphBytes > 0 && graphBytes <= graphLimit && graphBytes <= payload &&
            manifestBytes <= manifestLimit && manifestBytes <= payload - graphBytes &&
            (legacy || manifestBytes > 0) && assetBytes >= 12 &&
            assetBytes == payload - graphBytes - manifestBytes, "Invalid graph project payload sizes");

    Sha256 hash;
    hash.update(std::span(header).first(headerBytes));
    const auto readText = [&](std::size_t length) {
        std::string text(length, '\0');
        const auto data = std::as_writable_bytes(std::span(text.data(), text.size()));
        require(stream.readFully(data), "Graph project metadata ended early");
        hash.update(data);
        return text;
    };
    const auto graphText = readText(static_cast<std::size_t>(graphBytes));
    const auto manifest = readText(static_cast<std::size_t>(manifestBytes));
    auto archive = std::make_shared<ProjectArchive>();
    if (legacy) {
        const auto start = stream.getPosition();
        const auto digest = transfer(stream, assetBytes, check, &hash);
        archive->aliases.emplace("source", digest);
        archive->blobs.emplace(digest, AssetRange{backing, start, static_cast<std::int64_t>(assetBytes)});
    } else {
        const auto metadata = json::read(manifest, {manifestLimit, 1024, manifestLimit, 8});
        require(metadata["schema"].text() == "cell.graph-project.v2", "Unsupported graph project manifest");
        require(metadata["render"]["recipe"].text() == "cell.graph.offline.v1", "Unsupported graph render recipe");
        const auto* revision = metadata["producerRevision"].string();
        require(revision && validRevision(*revision), "Invalid graph project producer revision");
        archive->producerRevision = *revision;
        if (metadata["render"].object()->contains("tolerance")) {
            const auto& saved = metadata["render"]["tolerance"];
            const auto* peak = saved["maximumAbsolute"].number();
            const auto* rms = saved["maximumRms"].number();
            require(peak && rms && validTolerance({*peak, *rms}), "Invalid graph project render tolerance");
            archive->tolerance = RenderTolerance{*peak, *rms};
        }
        const auto* aliases = metadata["aliases"].object();
        const auto* blobs = metadata["assets"].object();
        require(aliases && aliases->size() <= aliasLimit && aliases->contains("source") &&
                blobs && blobs->size() <= aliases->size(), "Invalid graph project asset index");
        for (const auto& [name, digest] : *aliases) {
            require(validAlias(name) && validDigest(digest.text()) && blobs->contains(digest.text()),
                    "Invalid graph project asset alias");
            archive->aliases.emplace(name, digest.text());
        }
        std::uint64_t remaining = assetBytes;
        for (const auto& [digest, value] : *blobs) {
            const auto* length = value.unsignedInteger();
            require(length && *length <= remaining && std::any_of(archive->aliases.begin(), archive->aliases.end(),
                [&](const auto& alias) { return alias.second == digest; }), "Invalid graph project asset size or digest");
            const auto start = stream.getPosition();
            require(transfer(stream, *length, check, &hash) == digest, "Graph project asset SHA-256 mismatch");
            archive->blobs.emplace(digest, AssetRange{backing, start, static_cast<std::int64_t>(*length)});
            remaining -= *length;
        }
        require(remaining == 0, "Graph project asset sizes do not exhaust the payload");
    }
    std::array<std::byte, digestSize> storedDigest{};
    require(stream.readFully(storedDigest) && storedDigest == hash.finish(), "Graph project SHA-256 mismatch");

    auto graph = Document::parse(graphText);
    auto source = openSource(graph, archive->aliases, archive->blobs, check);
    checkReference(graph, source->info(), archive->aliases, archive->blobs, check);
    archive->manifest = buildManifest(graph, graphText, source->info(), archive->aliases,
                                      archive->blobs, archive->producerRevision, archive->tolerance);
    require(legacy || manifest == archive->manifest, "Graph project manifest does not match verified content");
    return {std::move(graph), std::move(source), std::move(archive)};
}

void verifyProjectManifest(const Project& project, std::string_view trustedManifest) {
    constexpr json::Limits limits{manifestLimit + 1, 1024, manifestLimit, 8};
    require(!project.manifest().empty(), "Graph project has no verified manifest");
    require(json::read(trustedManifest, limits) == json::read(project.manifest(), limits),
            "Graph project differs from the trusted manifest");
}

namespace {

void extractAsset(const Project& project, std::string_view digest, const File& destination,
                  const audio::FileWorkCheck& check) {
    auto asset = project.openAsset(digest);
    require(bool(asset), "Graph project asset digest not found");
    files::AtomicWriter output(destination.nativePath());
    require(transfer(*asset, asset->getTotalLength(), check, nullptr, &output) == digest,
            "Graph project asset changed while extracting");
    if (check)
        check();
    output.commit();
}

} // namespace

void extractProjectAsset(const File& file, std::string_view digest, const File& destination,
                         const audio::FileWorkCheck& check) {
    extractAsset(openProject(file, check), digest, destination, check);
}

void extractProjectWave(const File& file, const File& destination, const audio::FileWorkCheck& check) {
    const auto project = openProject(file, check);
    extractAsset(project, project.assetDigest("source"), destination, check);
}

void saveProjectWithGraph(const File& destination, const File& file, const Document& replacement,
                          const audio::FileWorkCheck& check) {
    const auto project = openProject(file, check);
    const auto& archive = *project.archive_;
    auto aliases = archive.aliases;
    auto blobs = archive.blobs;
    if (replacement.serialize() != project.graph.serialize()) {
        if (auto reference = aliases.extract("reference"); reference &&
            std::none_of(aliases.begin(), aliases.end(), [&](const auto& alias) {
                return alias.second == reference.mapped();
            }))
            blobs.erase(reference.mapped());
    }
    writeArchive(destination, replacement, aliases, blobs, archive.producerRevision, project.renderTolerance(), check);
}

namespace {

const audio::AudioFileInfo& sourceInfo(const Project& project) {
    require(bool(project.source), "Graph project source is missing");
    const auto& info = project.source->info();
    checkSource(project.graph, info);
    return info;
}

std::int64_t renderLength(const Project& project, const audio::AudioFileInfo& info) {
    require(info.frames >= 0 && info.frames <= INT64_MAX - project.graph.renderFlushFrames(),
            "Graph project render length exceeds signed file addressing");
    return info.frames + project.graph.renderFlushFrames();
}

class OfflineFloatEnvironment {
public:
    OfflineFloatEnvironment() {
        require(std::feholdexcept(&caller_) == 0, "Cannot save offline floating-point environment");
        if (std::fesetround(FE_TONEAREST) != 0) {
            std::fesetenv(&caller_);
            throw std::runtime_error("Cannot set offline round-to-nearest");
        }
    }
    ~OfflineFloatEnvironment() { std::fesetenv(&caller_); }
    OfflineFloatEnvironment(const OfflineFloatEnvironment&) = delete;
    OfflineFloatEnvironment& operator=(const OfflineFloatEnvironment&) = delete;
private:
    std::fenv_t caller_{};
};

// Fixed memory regardless of project length. Keep the six highest bits of
// each integral nanosecond duration (at most 1/32 relative bin width).
struct BlockTimes {
    std::array<std::uint64_t, 60 * 32> counts{};
    void add(double nanoseconds) noexcept {
        const auto ns = static_cast<std::uint64_t>(std::ceil(nanoseconds));
        const auto shift = std::max(6u, static_cast<unsigned>(std::bit_width(ns))) - 6;
        ++counts[shift * 32 + (ns >> shift)];
    }
    double upperBound(std::uint64_t rank, double peak) const noexcept {
        for (std::size_t i = 0; i < counts.size(); ++i) {
            if (rank <= counts[i]) {
                const auto shift = i < 64 ? 0 : i / 32 - 1;
                return std::min(peak, std::ldexp(double(i - 32 * shift + 1), int(shift)) - 1);
            }
            rank -= counts[i];
        }
        return peak;
    }
};

// Read outside the elapsed-time interval. Never substitute process time,
// which would count workers and unrelated threads in the same host.
std::uint64_t threadCpuNanoseconds() {
#if defined(_WIN32)
    FILETIME created{}, exited{}, kernel{}, user{};
    if (GetThreadTimes(GetCurrentThread(), &created, &exited, &kernel, &user)) {
        const auto ticks = [](FILETIME v) {
            return (std::uint64_t(v.dwHighDateTime) << 32) | v.dwLowDateTime;
        };
        return (ticks(kernel) + ticks(user)) * 100;
    }
#elif defined(CLOCK_THREAD_CPUTIME_ID) && !defined(__EMSCRIPTEN__)
    timespec t{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t) == 0)
        return std::uint64_t(t.tv_sec) * 1000000000 + t.tv_nsec;
#endif
    throw std::runtime_error("Graph profiling requires a working per-thread CPU clock for --serial-cpu");
}

template<bool Measure = false, class Sink>
RenderStats renderBlocks(const Project& project, const audio::AudioFileInfo& info, std::int64_t frames,
                  const audio::FileWorkCheck& check, Sink sink,
                  std::uint32_t blockFrames = renderBlockFrames, std::shared_ptr<RenderPool> pool = {},
                  std::optional<std::chrono::microseconds> reserve = {}, bool measureCpu = false,
                  bool paced = false) {
    const OfflineFloatEnvironment floatEnvironment;
    const ScopedNoDenormals noDenormals;
    const ProcessSpec spec{info.sampleRate, blockFrames, info.channels};
    Player player(project.graph, spec, std::move(pool));
    AudioBuffer<float> buffer(spec.channels, spec.maxFrames);
    using Clock = std::chrono::steady_clock;
    [[maybe_unused]] Clock::time_point origin{};
    for (std::int64_t offset = 0; offset < frames;) {
        if (check)
            check();
        const auto remaining = (offset < info.frames ? info.frames : frames) - offset;
        const auto count = static_cast<int>(std::min<std::int64_t>(spec.maxFrames, remaining));
        const auto block = buffer.block().slice(0, static_cast<unsigned>(count));
        if (offset < info.frames) {
            if (!project.source->read(buffer.getArrayOfWritePointers(), spec.channels, offset, count, check))
                throw std::runtime_error(project.source->status().getErrorMessage().toStdString());
        } else {
            block.clear();
        }
        if constexpr (Measure) {
            Clock::time_point release{};
            if (paced && offset) {
                // Convert the absolute frame position once per block. Rounding
                // each interval separately would accumulate clock drift.
                release = origin + std::chrono::duration_cast<Clock::duration>(
                    std::chrono::duration<double>(double(offset) / spec.sampleRate));
                if (check) {
                    while (release - Clock::now() > std::chrono::milliseconds(50)) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                        check();
                    }
                }
                std::this_thread::sleep_until(release);
            }
            const auto budget = std::chrono::duration<double>(double(count) / spec.sampleRate);
            const auto allowance = reserve ? std::chrono::duration_cast<Clock::duration>(
                std::max(std::chrono::duration<double>::zero(), budget - std::chrono::duration<double>(*reserve))) : Clock::duration::zero();
            const auto cpuStart = measureCpu ? threadCpuNanoseconds() : 0;
            const auto start = Clock::now();
            if (!paced || !offset)
                release = start;
            const bool processed = player.process(block, {}, reserve ? release + allowance : DispatchCutoff::max());
            const auto end = Clock::now();
            const auto cpuEnd = measureCpu ? threadCpuNanoseconds() : 0;
            require(cpuEnd >= cpuStart, "Thread CPU clock moved backwards");
            require(processed, "Graph player rejected its render block");
            if (paced && !offset) {
                origin = start;
                // Check before converting a potentially large frame position
                // to the platform's integer clock ticks.
                using Seconds = std::chrono::duration<double>;
                const double available = Seconds(Clock::duration::max()).count() -
                    std::max(0., Seconds(origin.time_since_epoch()).count());
                require(double(frames) / spec.sampleRate + 1 < available,
                        "Paced graph duration exceeds steady clock range");
            }
            sink(offset, block.frames, std::chrono::duration<double, std::nano>(end - start).count(),
                 player.renderStats(), double(cpuEnd - cpuStart),
                 std::chrono::duration<double, std::nano>(start - release).count());
        } else {
            require(player.process(block), "Graph player rejected its render block");
            sink(buffer, block, offset, count);
        }
        offset += count;
    }
    return player.renderStats();
}

} // namespace

void renderProject(const Project& project, const File& destination, const audio::FileWorkCheck& check) {
    renderProject(project, destination, check, {});
}

void renderProject(const Project& project, const File& destination, const audio::FileWorkCheck& check,
                   std::shared_ptr<RenderPool> pool) {
    const auto& info = sourceInfo(project);
    const auto frames = renderLength(project, info);
    require(!destination.exists(), "Choose a new output path");
    const auto temporary = destination.getSiblingFile(".cell-render-" + Uuid().toString());
    struct Cleanup {
        const File& file;
        bool active{};
        ~Cleanup() { if (active) file.deleteFile(); }
    } cleanup{temporary};
    auto writer = audio::createWaveFile(temporary,
        {info.sampleRate, info.channels, 32, true, info.channelMask, info.timeReferenceSamples});
    cleanup.active = true;
    renderBlocks(project, info, frames, check, [&](const auto& buffer, AudioBlock<float>, std::int64_t, int count) {
        if (!writer->write(buffer.getArrayOfReadPointers(), info.channels, count, check))
            throw std::runtime_error(writer->status().getErrorMessage().toStdString());
    }, renderBlockFrames, std::move(pool));
    const auto finished = writer->finish();
    if (!finished)
        throw std::runtime_error(finished.getErrorMessage().toStdString());
    writer.reset();
    if (check)
        check();
    const auto published = files::publish(temporary.nativePath(), destination.nativePath(), false);
    if (!published)
        throw std::runtime_error(published.getErrorMessage().toStdString());
}

RenderComparison compareProjectRender(const Project& project, audio::AudioFileReader& reference,
                                      double tolerance, const audio::FileWorkCheck& check) {
    require(std::isfinite(tolerance) && tolerance >= 0, "Render tolerance must be finite and nonnegative");
    const auto& info = sourceInfo(project);
    const auto frames = renderLength(project, info);
    const auto& expected = reference.info();
    require(expected.sampleRate == info.sampleRate && expected.channels == info.channels &&
            expected.frames == frames, "Reference sample rate, channels or frame count differs from the project render");

    RenderComparison result;
    result.frames = frames;
    result.channels = info.channels;
    AudioBuffer<float> referenceBuffer(info.channels, renderBlockFrames);
    double squaredError{};
    renderBlocks(project, info, frames, check, [&](const auto&, AudioBlock<float> rendered,
                                                   std::int64_t offset, int count) {
        if (!reference.read(referenceBuffer.getArrayOfWritePointers(), info.channels, offset, count, check))
            throw std::runtime_error(reference.status().getErrorMessage().toStdString());
        const auto baseline = referenceBuffer.block();
        for (unsigned i = 0; i < rendered.frames; ++i) {
            for (unsigned c = 0; c < rendered.channelCount; ++c) {
                const float actual = rendered.channel(c)[i];
                const float target = baseline.channel(c)[i];
                require(std::isfinite(actual) && std::isfinite(target), "Non-finite sample in render comparison");
                if (!result.firstDifference &&
                    std::bit_cast<std::uint32_t>(actual) != std::bit_cast<std::uint32_t>(target))
                    result.firstDifference = RenderDifference{offset + i, c};
                const double error = std::abs(double(actual) - double(target));
                result.maximumError = std::max(result.maximumError, error);
                squaredError += error * error;
            }
        }
    });
    if (frames)
        result.rmsError = std::sqrt(squaredError / (double(frames) * info.channels));
    result.matches = tolerance == 0 ? !result.firstDifference : result.maximumError <= tolerance;
    return result;
}

RenderComparison compareProjectReference(const Project& project, const audio::FileWorkCheck& check) {
    auto asset = project.openAsset(project.assetDigest("reference"));
    require(bool(asset), "Graph project has no embedded render reference");
    const auto reference = audio::openWaveStream(std::move(asset), check);
    const auto tolerance = project.renderTolerance();
    auto result = compareProjectRender(project, *reference, tolerance.maximumAbsolute, check);
    result.matches = result.matches && result.rmsError <= tolerance.maximumRms;
    return result;
}

RenderProfile profileProject(const Project& project, std::uint32_t blockFrames,
                             const audio::FileWorkCheck& check) {
    return profileProject(project, blockFrames, check, {});
}

RenderProfile profileProject(const Project& project, std::uint32_t blockFrames,
                             const audio::FileWorkCheck& check, std::shared_ptr<RenderPool> pool) {
    return profileProject(project, blockFrames, check, std::move(pool), {});
}

RenderProfile profileProject(const Project& project, std::uint32_t blockFrames,
                             const audio::FileWorkCheck& check, std::shared_ptr<RenderPool> pool,
                             std::optional<std::chrono::microseconds> reserve) {
    return profileProject(project, blockFrames, check, std::move(pool), reserve, nullptr);
}

RenderProfile profileProject(const Project& project, std::uint32_t blockFrames,
                             const audio::FileWorkCheck& check, std::shared_ptr<RenderPool> pool,
                             std::optional<std::chrono::microseconds> reserve, SerialBlockProfile* serial) {
    return profileProject(project, blockFrames, check, std::move(pool), reserve, serial, nullptr);
}

RenderProfile profileProject(const Project& project, std::uint32_t blockFrames,
                             const audio::FileWorkCheck& check, std::shared_ptr<RenderPool> pool,
                             std::optional<std::chrono::microseconds> reserve, SerialBlockProfile* serial,
                             PacedProfile* paced) {
    SerialBlockProfile local;
    PacedProfile cadence;
    std::uint64_t consecutiveMisses = 0;
    require(!reserve || reserve->count() >= 0, "Negative dispatch reserve");
    BlockTimes timings;
    require(blockFrames > 0 && blockFrames <= (1u << 20),
            "Profile block size must be in [1, 1048576]");
    const auto& info = sourceInfo(project);
    RenderProfile result;
    result.frames = renderLength(project, info);
    result.channels = info.channels;
    result.sampleRate = static_cast<unsigned>(info.sampleRate);
    result.blockFrames = blockFrames;
    result.latencyFrames = project.graph.latency();
    result.tailFrames = project.graph.tail();
    const auto nanosecondsPerFrame = 1e9 / info.sampleRate;

    result.threads = pool ? pool->threads() : 1;
    RenderStats previous{};
    result.scheduling = renderBlocks<true>(project, info, result.frames, check,
        [&](std::int64_t firstFrame, std::uint32_t frames, double nanoseconds,
            const RenderStats& total, double cpuNs, double delayNs) {
            // Sample only after the timer stops. No per-job clocks or history.
            const RenderBlockTiming block{firstFrame, frames, nanoseconds,
                total.parallelBatches - previous.parallelBatches,
                total.workerNodes - previous.workerNodes,
                total.slowJoins - previous.slowJoins,
                total.busyFallbacks - previous.busyFallbacks,
                total.deadlineFallbacks - previous.deadlineFallbacks,
                total.joinWaitNanoseconds - previous.joinWaitNanoseconds};
            previous = total;
            const auto budget = frames * nanosecondsPerFrame;
            const auto percent = 100 * nanoseconds / budget;
            if (paced) {
                cadence.maxStartDelayNanoseconds = std::max(cadence.maxStartDelayNanoseconds, delayNs);
                const double late = delayNs + nanoseconds - budget;
                if (late > 0) {
                    ++cadence.deadlineMisses;
                    if (nanoseconds <= budget) ++cadence.lateStartOnly;
                    if (delayNs >= budget) ++cadence.expiredAtEntry;
                    if (!block.parallelBatches) ++cadence.missesWithoutDispatch;
                    if (block.slowJoins) ++cadence.missesWithSlowJoins;
                    cadence.longestMissRun = std::max(cadence.longestMissRun, ++consecutiveMisses);
                    if (!cadence.worstMiss || late > cadence.worstMiss->lateNanoseconds)
                        cadence.worstMiss = PacedProfile::Miss{block, delayNs, late,
                            serial ? std::optional<double>(cpuNs) : std::nullopt};
                } else {
                    consecutiveMisses = 0;
                }
            }
            if (serial && !block.parallelBatches) {
                ++local.blocks;
                local.elapsedNanoseconds += nanoseconds;
                local.cpuNanoseconds += cpuNs;
                if (nanoseconds > budget) {
                    if (cpuNs > budget) ++local.overBudgetOnCpu;
                    if (frames < blockFrames) ++local.overBudgetPartial;
                }
                const SerialBlockProfile::Sample sample{firstFrame, frames, nanoseconds, cpuNs};
                if (!local.slowestBlock || nanoseconds > local.slowestBlock->nanoseconds)
                    local.slowestBlock = sample;
                // A short final block can use more of its budget than the
                // longest single call. Preserve both locations and clocks.
                if (!local.peakBudgetBlock || percent > local.peakBudgetPercent) {
                    local.peakBudgetBlock = sample;
                    local.peakBudgetPercent = percent;
                }
            }
            timings.add(nanoseconds);
            ++result.blocks;
            if (nanoseconds > budget) {
                ++result.overBudgetBlocks;
                if (block.slowJoins) ++result.overBudgetWithSlowJoins;
                if (block.busyFallbacks) ++result.overBudgetWithBusyFallbacks;
                if (!block.parallelBatches) ++result.overBudgetWithoutDispatch;
            }
            result.processingNanoseconds += nanoseconds;
            result.peakBudgetPercent = std::max(result.peakBudgetPercent, percent);
            if (!result.slowestBlock || nanoseconds > result.slowestBlock->nanoseconds)
                result.slowestBlock = block;
        }, blockFrames, std::move(pool), reserve, serial != nullptr, paced != nullptr);

    if (result.slowestBlock) {
        const auto peak = result.slowestBlock->nanoseconds;
        result.p99Nanoseconds = timings.upperBound(result.blocks - result.blocks / 100, peak);
        result.p999Nanoseconds = timings.upperBound(result.blocks - result.blocks / 1000, peak);
    }

    if (result.frames)
        result.averageBudgetPercent = 100 * result.processingNanoseconds /
                                      (double(result.frames) * nanosecondsPerFrame);
    if (serial) *serial = local;
    if (paced) *paced = cadence;
    return result;
}

} // namespace cell::graph
