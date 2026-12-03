// Original Cell Framework implementation; see LICENSE.
#include <cell/plugin.hpp>
#include <cell/uuid.hpp>
#include <ysfx.h>

#include <filesystem>
#include <fstream>

#include "cell_jsfx_source.hpp"

namespace cell::jsfx {
namespace {

class SourceFiles {
public:
    SourceFiles() {
        directory_ = std::filesystem::temp_directory_path() /
            ("cell-jsfx-" + Uuid{}.toDashedString().toStdString());
        if (!std::filesystem::create_directory(directory_))
            throw std::runtime_error("Could not create the CELL JSFX staging directory");
    }

    ~SourceFiles() {
        std::error_code ignored;
        std::filesystem::remove_all(directory_, ignored);
    }

    SourceFiles(const SourceFiles&) = delete;
    SourceFiles& operator=(const SourceFiles&) = delete;

    std::filesystem::path write() const {
        for (const auto& source : embedded::sources) {
            std::ofstream file(directory_ / source.name, std::ios::binary);
            file.write(reinterpret_cast<const char*>(source.bytes.data()),
                       static_cast<std::streamsize>(source.bytes.size()));
            file.close();
            if (!file)
                throw std::runtime_error("Could not stage an embedded JSFX source file");
        }
        return directory_ / embedded::sources.front().name;
    }

private:
    std::filesystem::path directory_;
};

class JsfxProcessor final : public Processor {
public:
    void attachParameters(const ParameterBank& bank) override {
        std::size_t i = 0;
        for (const auto& parameter : embedded::parameters)
            bindings_[i++] = bank.bind(parameter.id);
    }

    void prepare(const ProcessSpec& spec) override {
        if (spec.channels != embedded::descriptor.channels)
            throw std::invalid_argument("The JSFX audio layout differs from the configured processor");
        const std::unique_ptr<ysfx_config_t, decltype(&ysfx_config_free)> config{
            ysfx_config_new(), ysfx_config_free};
        Runtime next{ysfx_new(config.get()), ysfx_free};
        SourceFiles source;
        const auto path = source.write().u8string();
        if (!ysfx_load_file(next.get(), reinterpret_cast<const char*>(path.c_str()), 0) ||
            ysfx_get_num_inputs(next.get()) != spec.channels ||
            ysfx_get_num_outputs(next.get()) != spec.channels ||
            !ysfx_compile(next.get(), ysfx_compile_no_serialize | ysfx_compile_no_gfx))
            throw std::runtime_error("Could not compile the embedded EEL2 effect or its audio layout");
        std::size_t sliderCount = 0;
        for (unsigned i = 0; i < ysfx_max_sliders; ++i)
            sliderCount += ysfx_slider_exists(next.get(), i);
        if (sliderCount != embedded::parameters.size())
            throw std::runtime_error("The embedded JSFX source contains unmapped sliders");
        for (const auto& parameter : embedded::parameters) {
            ysfx_slider_range_t range{};
            const auto i = parameter.id - 1;
            if (!ysfx_slider_exists(next.get(), i) || !ysfx_slider_get_range(next.get(), i, &range) ||
                parameter.name != ysfx_slider_get_name(next.get(), i) || range.min != parameter.minimum || range.max != parameter.maximum ||
                range.def != parameter.defaultValue || range.inc != parameter.step ||
                ysfx_slider_get_enum_size(next.get(), i) != parameter.choices.size())
                throw std::runtime_error("JSFX slider metadata disagrees with the EEL2 runtime: " + parameter.key);
        }
        sampleRate_ = spec.sampleRate;
        ysfx_set_sample_rate(next.get(), sampleRate_);
        ysfx_set_block_size(next.get(), spec.maxFrames);
        ysfx_set_midi_capacity(next.get(), 0, false);
        effect_.swap(next);
        refreshSliders_ = true;
    }

    void reset() noexcept override {
        if (!effect_) return;
        refreshSliders_ = true;
        applySliders();
        ysfx_init(effect_.get());
    }

    void process(AudioBlock<float> block, const ParameterBank&, const Transport& transport,
                 std::span<const MidiEvent>) noexcept override {
        if (!effect_ || !block.frames || block.channelCount != embedded::descriptor.channels)
            return;

        applySliders();

        const ysfx_time_info_t time{
            transport.tempoValid ? transport.tempo : 120.0,
            transport.recording ? std::uint32_t{ysfx_playback_recording} :
                transport.playing ? std::uint32_t{ysfx_playback_playing} : 0u, // JSFX play_state 0 is stopped.
            transport.samplePositionValid ? static_cast<double>(transport.samplePosition) / sampleRate_ : 0.0,
            transport.beatPositionValid ? transport.beatPosition : 0.0,
            {transport.timeSignatureValid ? transport.numerator : 4u,
             transport.timeSignatureValid ? transport.denominator : 4u}
        };
        ysfx_set_time_info(effect_.get(), &time);

        std::array<const float*, 2> input{};
        std::array<float*, 2> output{};
        for (unsigned c = 0; c < block.channelCount; ++c)
            input[c] = output[c] = block.channel(c);
        ysfx_process_float(effect_.get(), input.data(), output.data(),
                           block.channelCount, block.channelCount, block.frames);
    }

private:
    void applySliders() noexcept {
        for (std::size_t i = 0; i < embedded::parameters.size(); ++i) {
            const auto value = bindings_[i].load();
            if (refreshSliders_ || value != applied_[i]) {
                ysfx_slider_set_value(effect_.get(), embedded::parameters[i].id - 1, value);
                applied_[i] = value;
            }
        }
        refreshSliders_ = false;
    }

    using Runtime = std::unique_ptr<ysfx_t, decltype(&ysfx_free)>;
    Runtime effect_{nullptr, ysfx_free};
    std::array<ParameterBank::ReadBinding, embedded::parameters.size()> bindings_{};
    std::array<double, embedded::parameters.size()> applied_{};
    double sampleRate_ = 48000.0;
    bool refreshSliders_ = true;
};

} // namespace
} // namespace cell::jsfx

namespace cell::plugin {

const PluginDescriptor& descriptor() { return jsfx::embedded::descriptor; }
std::unique_ptr<Processor> createProcessor() { return std::make_unique<jsfx::JsfxProcessor>(); }

} // namespace cell::plugin
