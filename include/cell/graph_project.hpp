// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/audio_file.hpp>
#include <cell/portable_graph.hpp>

namespace cell::graph {

class ProjectArchive;

struct RenderTolerance {
    double maximumAbsolute{};
    double maximumRms{};
};

struct Project {
    Project(Document, std::shared_ptr<audio::AudioFileReader>,
            std::shared_ptr<const ProjectArchive> = {});

    Document graph;
    std::shared_ptr<audio::AudioFileReader> source;

    // Verified manifest and logical aliases from the archive as opened.
    // A directly constructed Project has no archive and returns empty views.
    std::string_view manifest() const noexcept;
    RenderTolerance renderTolerance() const noexcept;
    std::string_view assetDigest(std::string_view name) const noexcept;
    std::unique_ptr<InputStream> openAsset(std::string_view sha256) const;

private:
    std::shared_ptr<const ProjectArchive> archive_;
    friend void saveProjectWithGraph(const File&, const File&, const Document&, const audio::FileWorkCheck&);
};

struct NamedAsset {
    std::string name;
    File file;
};

struct ProjectOptions {
    // Optional source tag or commit identifying the build that packed the project.
    std::string producerRevision;
    std::span<const NamedAsset> assets;
    RenderTolerance tolerance{};
};

// Worker-thread operations. New archives embed a native WAVE source and
// optional supporting assets. Keep files stable while packing or opened.
void saveProject(const File& destination, const Document&, const File& wave,
                 const audio::FileWorkCheck& = {});
void saveProjectWithAssets(const File& destination, const Document&, const File& wave,
                           const ProjectOptions&, const audio::FileWorkCheck& = {});
// Publish a revision preserving verified assets. A changed graph detaches
// the reserved "reference" alias because it describes the previous render.
void saveProjectWithGraph(const File& destination, const File& project, const Document& replacement,
                          const audio::FileWorkCheck& = {});
Project openProject(const File&, const audio::FileWorkCheck& = {});
// Verify the archive's graph, asset and render identities against a separately
// retained trusted manifest. Throws if either document is invalid or differs.
void verifyProjectManifest(const Project&, std::string_view trustedManifest);
void extractProjectAsset(const File& project, std::string_view sha256, const File& destination,
                         const audio::FileWorkCheck& = {});
void extractProjectWave(const File& project, const File& destination,
                        const audio::FileWorkCheck& = {});

struct RenderDifference {
    std::int64_t frame;
    unsigned channel;
};

struct RenderComparison {
    std::int64_t frames{};
    unsigned channels{};
    double maximumError{}, rmsError{};
    std::optional<RenderDifference> firstDifference;
    bool matches{};
};

// Render to a new float32 WAVE file. Both operations run on a worker/control
// thread and flush the graph's declared latency and finite tail.
void renderProject(const Project&, const File& destination, const audio::FileWorkCheck& = {});
void renderProject(const Project&, const File& destination, const audio::FileWorkCheck&,
                   std::shared_ptr<RenderPool>);
// Compare decoded float32 samples. Zero tolerance uses bitwise comparison.
// A positive tolerance is an absolute per-sample threshold.
RenderComparison compareProjectRender(const Project&, audio::AudioFileReader& reference,
                                      double tolerance = 0, const audio::FileWorkCheck& = {});
// Compare against the embedded reference and apply the archive's peak and RMS limits.
RenderComparison compareProjectReference(const Project&, const audio::FileWorkCheck& = {});

struct RenderBlockTiming {
    std::int64_t firstFrame;
    std::uint32_t frames;
    double nanoseconds;
    // Per-block deltas, not the cumulative totals at this frame.
    std::uint64_t parallelBatches{}, workerNodes{}, slowJoins{}, busyFallbacks{}, deadlineFallbacks{};
    double joinWaitNanoseconds{};
};

struct RenderProfile {
    std::int64_t frames{};
    unsigned channels{}, sampleRate{};
    std::uint32_t blockFrames{}, latencyFrames{}, tailFrames{};
    std::uint64_t blocks{}, overBudgetBlocks{};
    double processingNanoseconds{}, averageBudgetPercent{}, peakBudgetPercent{};
    std::optional<RenderBlockTiming> slowestBlock;
    unsigned threads = 1;
    RenderStats scheduling{};
    // Conservative histogram estimates, in ns, clamped to the observed peak.
    double p99Nanoseconds{}, p999Nanoseconds{};
    // Overlapping subsets of overBudgetBlocks. Correlation does not imply cause.
    std::uint64_t overBudgetWithSlowJoins{}, overBudgetWithBusyFallbacks{}, overBudgetWithoutDispatch{};
};

// Time only Player::process on a worker thread. The cost is elapsed time,
// including scheduler preemption, and is independent of file I/O timings.
RenderProfile profileProject(const Project&, std::uint32_t blockFrames = 512,
                             const audio::FileWorkCheck& = {});

RenderProfile profileProject(const Project&, std::uint32_t blockFrames,
                             const audio::FileWorkCheck&, std::shared_ptr<RenderPool>);

// Simulate an absolute per-block dispatch cutoff using the sample rate.
RenderProfile profileProject(const Project&, std::uint32_t blockFrames,
                             const audio::FileWorkCheck&, std::shared_ptr<RenderPool>,
                             std::optional<std::chrono::microseconds> reserve);

// Optional offline diagnostics for blocks with no parallel dispatch.
// CPU time belongs to the calling thread. Elapsed time also includes waits
// and preemption. Resolution and timer overhead depend on the operating system.
struct SerialBlockProfile {
    struct Sample {
        std::int64_t firstFrame{};
        std::uint32_t frames{};
        double nanoseconds{}, cpuNanoseconds{};
    };
    std::uint64_t blocks{}, overBudgetOnCpu{}, overBudgetPartial{};
    double elapsedNanoseconds{}, cpuNanoseconds{}, peakBudgetPercent{};
    std::optional<Sample> slowestBlock, peakBudgetBlock;
};

// A non-null output requests a per-thread clock and throws if unavailable.
// The output is replaced only after a successful pass.
RenderProfile profileProject(const Project&, std::uint32_t blockFrames,
                             const audio::FileWorkCheck&, std::shared_ptr<RenderPool>,
                             std::optional<std::chrono::microseconds> reserve, SerialBlockProfile*);

// Optional offline playback at the source rate. Deadlines stay anchored to
// the first block through late starts. No device or driver is involved.
struct PacedProfile {
    struct Miss {
        RenderBlockTiming block;
        double startDelayNanoseconds{}, lateNanoseconds{};
        std::optional<double> callerCpuNanoseconds;
    };
    std::uint64_t deadlineMisses{}, lateStartOnly{}, expiredAtEntry{}, longestMissRun{};
    std::uint64_t missesWithoutDispatch{}, missesWithSlowJoins{};
    double maxStartDelayNanoseconds{};
    std::optional<Miss> worstMiss;
};

// A non-null PacedProfile requests pacing. CPU clocks are still opt-in.
// Both output objects are replaced only after a successful pass.
RenderProfile profileProject(const Project&, std::uint32_t blockFrames,
                             const audio::FileWorkCheck&, std::shared_ptr<RenderPool>,
                             std::optional<std::chrono::microseconds> reserve, SerialBlockProfile*,
                             PacedProfile*);

} // namespace cell::graph
