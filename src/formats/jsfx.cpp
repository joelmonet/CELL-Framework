// Original Cell Framework implementation; see LICENSE.
#include <cell/plugin.hpp>
#include <cell/callback_gate.hpp>
#include <cell/detail/parameter_state.hpp>
#include <cell/hash.hpp>
#include <cell/uuid.hpp>
#include <ysfx.h>

#include <cstring>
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

// A ysfx short MIDI record uses three 32-bit fields plus up to three bytes.
constexpr unsigned midiBytes = 16 * (midi::eventCapacity + 1) +
    (embedded::supportsSysEx ? midi::sysExByteCapacity : 0);
constexpr auto midiOutputCapacity = embedded::producesMidi ? midi::eventCapacity : 0;

struct MidiPacket {
    const std::uint8_t* bytes{};
    std::uint32_t frame{}, size{};

    MidiEvent event() const noexcept {
        if constexpr (embedded::supportsSysEx)
            if (bytes[0] == 0xf0) return MidiEvent::systemExclusive(frame, {bytes, size});
        MidiEvent message{frame, {}, static_cast<std::uint8_t>(size)};
        std::copy_n(bytes, size, message.data.begin());
        return message;
    }
};

class JsfxProcessor : public Processor {
public:
    void attachParameters(const ParameterBank& bank) override {
        std::size_t i = 0;
        for (const auto& parameter : embedded::parameters)
            bindings_[i++] = bank.bind(parameter.id);
    }

    void prepare(const ProcessSpec& spec) override {
        auto next = compile(spec);
        install(next, spec.sampleRate);
    }

    void reset() noexcept override {
        if (!effect_) return;
        refreshSliders_ = true;
        applySliders();
        ysfx_init(effect_.get());
    }

    bool routesMidi() const noexcept override { return embedded::producesMidi; }

    void process(AudioBlock<float> block, const ParameterBank&, const Transport& transport,
                 std::span<const MidiEvent> midi) noexcept override {
        render(block, transport, midi, nullptr);
    }

    void processMidi(AudioBlock<float> block, const ParameterBank&, const Transport& transport,
                     std::span<const MidiEvent> midi, AudioBlock<float>,
                     midi::Output& output) noexcept override {
        render(block, transport, midi, &output);
    }

protected:
    void render(AudioBlock<float> block, const Transport& transport,
                std::span<const MidiEvent> incoming, midi::Output* output) noexcept {
        if (!effect_ || !block.frames || block.channelCount != embedded::descriptor.channels)
            return;

        applySliders();
        const auto admitted = sendMidi(incoming, block.frames);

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
        std::array<float*, 2> audioOutput{};
        for (unsigned c = 0; c < block.channelCount; ++c)
            input[c] = audioOutput[c] = block.channel(c);
        ysfx_process_float(effect_.get(), input.data(), audioOutput.data(),
                           block.channelCount, block.channelCount, block.frames);
        if constexpr (embedded::producesMidi) {
            if (output) {
                if (admitted) deliverMidi(*output, block.frames);
                else output->reject();
            }
        }
    }

    using Runtime = std::unique_ptr<ysfx_t, decltype(&ysfx_free)>;

    static Runtime compile(const ProcessSpec& spec) {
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
            ysfx_has_section(next.get(), ysfx_section_serialize) != embedded::hasSerialize ||
            !ysfx_compile(next.get(), ysfx_compile_no_gfx))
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
        ysfx_set_sample_rate(next.get(), spec.sampleRate);
        ysfx_set_block_size(next.get(), spec.maxFrames);
        constexpr bool hasMidi = embedded::acceptsMidi || embedded::producesMidi;
        ysfx_set_midi_capacity(next.get(), hasMidi ? midiBytes : 0u, false);
        return next;
    }

    void install(Runtime& next, double rate) noexcept {
        effect_.swap(next);
        sampleRate_ = rate;
        refreshSliders_ = true;
    }

    ysfx_t* effect() const noexcept { return effect_.get(); }

    Runtime effect_{nullptr, ysfx_free};
    std::array<ParameterBank::ReadBinding, embedded::parameters.size()> bindings_{};

private:
    bool sendMidi(std::span<const MidiEvent> incoming, std::uint32_t frames) noexcept {
        if constexpr (!embedded::acceptsMidi) return true;
        midi::SysExBudget sysEx;
        std::size_t count{};
        for (const auto& event : incoming) {
            if (event.frame >= frames) continue;
            const auto status = event.data[0] & 0xf0;
            const auto shortSize = status == 0xc0 || status == 0xd0 ? 2u : 3u;
            auto bytes = std::span(event.data).first(shortSize);
            if (event.isSysEx()) {
                if (!embedded::acceptsSysEx || !sysEx.admit(event.sysEx)) continue;
                bytes = event.sysEx;
            } else if (!midi::valid(event)) continue;

            const ysfx_midi_event_t packet{0, event.frame, static_cast<unsigned>(bytes.size()), bytes.data()};
            if (++count > midi::eventCapacity || !ysfx_send_midi(effect_.get(), &packet)) return false;
        }
        return true;
    }

    void deliverMidi(midi::Output& output, std::uint32_t frames) noexcept {
        midi::SysExBudget sysEx;
        std::size_t count{};
        ysfx_midi_event_t packet{};
        while (ysfx_receive_midi(effect_.get(), &packet)) {
            if (count == midiEvents_.size() || packet.bus != 0 || packet.offset >= frames || !packet.size) {
                output.reject();
                return;
            }
            const MidiPacket message{packet.data, packet.offset, packet.size};
            const bool valid = packet.data[0] == 0xf0
                ? embedded::supportsSysEx && sysEx.admit({packet.data, packet.size})
                : packet.size <= 3 && midi::valid(message.event());
            if (!valid) {
                output.reject();
                return;
            }
            midiEvents_[count++] = message;
        }
        // ysfx owns the bytes until the next processing call. Wrappers copy
        // SysEx output when its lifetime must extend beyond this segment.
        const auto events = std::span(midiEvents_).first(count);
        if (!std::ranges::is_sorted(events, {}, &MidiPacket::frame) &&
            !stableFrameSort<MidiPacket>(events, midiOrder_)) {
            output.reject();
            return;
        }
        for (const auto& event : events)
            if (!output.push(event.event())) {
                output.reject();
                return;
            }
    }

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

    std::array<double, embedded::parameters.size()> applied_{};
    std::array<MidiPacket, midiOutputCapacity> midiEvents_{}, midiOrder_{};
    double sampleRate_ = 48000.0;
    bool refreshSliders_ = true;
};

constexpr std::uint32_t jsfxStateMagic = 0x5846534au; // JSFX
constexpr std::size_t maxJsfxState = 1024 * 1024;

class StatefulJsfxProcessor final : public JsfxProcessor, public StateExtension {
public:
    void prepare(const ProcessSpec& spec) override {
        // Host lifecycle and state methods use the serialized control thread.
        std::vector<std::uint8_t> payload;
        {
            const CallbackGate::PauseScope pause(callbacks_);
            if (!pause) throw std::runtime_error("Could not capture JSFX state for reconfiguration");
            payload = capture();
        }
        auto next = prepareEffect(spec, {}, payload);
        const CallbackGate::PauseScope pause(callbacks_);
        if (!pause) throw std::runtime_error("Could not activate the prepared JSFX processor");
        install(next, spec.sampleRate);
        spec_ = spec;
        pending_.clear();
        initializedForPrepare_ = true;
    }

    void reset() noexcept override {
        const CallbackGate::AudioScope audio(callbacks_);
        if (audio && !std::exchange(initializedForPrepare_, false)) JsfxProcessor::reset();
    }

    void process(AudioBlock<float> block, const ParameterBank&, const Transport& transport,
                 std::span<const MidiEvent> midi) noexcept override {
        renderWhileActive(block, transport, midi, nullptr);
    }

    void processMidi(AudioBlock<float> block, const ParameterBank&, const Transport& transport,
                     std::span<const MidiEvent> midi, AudioBlock<float>,
                     midi::Output& output) noexcept override {
        renderWhileActive(block, transport, midi, &output);
    }

    bool stateRequiresStoppedProcessing() const noexcept override { return false; }

    std::vector<std::byte> saveProductState(const ParameterBank& bank) const override {
        std::vector<std::byte> parameters;
        std::vector<std::uint8_t> payload;
        {
            const CallbackGate::PauseScope pause(callbacks_);
            if (!pause) throw std::runtime_error("Could not capture JSFX state");
            parameters = detail::writeParameterState(embedded::descriptor.id, bank);
            payload = capture();
        }

        ByteWriter writer;
        writer.bytes.reserve(16 + parameters.size() + payload.size() + 32);
        writer.u32(jsfxStateMagic);
        writer.u32(1);
        writer.u32(static_cast<std::uint32_t>(parameters.size()));
        writer.u32(static_cast<std::uint32_t>(payload.size()));
        writer.bytes.insert(writer.bytes.end(), parameters.begin(), parameters.end());
        const auto bytes = std::as_bytes(std::span(payload));
        writer.bytes.insert(writer.bytes.end(), bytes.begin(), bytes.end());
        Sha256 checksum;
        checksum.update(writer.bytes);
        const auto digest = checksum.finish();
        writer.bytes.insert(writer.bytes.end(), digest.begin(), digest.end());
        return std::move(writer.bytes);
    }

    bool loadProductState(std::span<const std::byte> bytes, ParameterBank& bank) override {
        std::span<const std::byte> parameters = bytes, payload;
        ByteReader reader(bytes);
        std::uint32_t magic{};
        if (!reader.u32(magic)) return false;
        if (magic == jsfxStateMagic) {
            std::uint32_t version{}, parameterSize{}, payloadSize{};
            std::span<const std::byte> digest;
            if (!reader.u32(version) || version != 1 ||
                !reader.u32(parameterSize) || parameterSize > detail::parameterStateLimit ||
                !reader.u32(payloadSize) || payloadSize > maxJsfxState || payloadSize % 4 != 0 ||
                !reader.raw(parameterSize, parameters) || !reader.raw(payloadSize, payload) ||
                !reader.raw(32, digest) || reader.remaining()) return false;

            Sha256 checksum;
            checksum.update(bytes.first(bytes.size() - digest.size()));
            if (!std::ranges::equal(checksum.finish(), digest)) return false;
        }
        const auto values = detail::readParameterState(embedded::descriptor.id, bank, parameters);
        if (!values) return false;

        std::vector<std::uint8_t> serialized;
        if (!payload.empty()) {
            serialized.resize(payload.size());
            std::memcpy(serialized.data(), payload.data(), payload.size());
        }

        // Prepare the replacement while the previous effect can keep rendering.
        Runtime next{nullptr, ysfx_free};
        if (spec_) next = prepareEffect(*spec_, *values, serialized);
        const CallbackGate::PauseScope pause(callbacks_);
        if (!pause) return false;
        for (const auto& [id, value] : *values) bank.set(id, value);
        if (spec_) {
            install(next, spec_->sampleRate);
            initializedForPrepare_ = true;
        } else {
            pending_ = std::move(serialized);
        }
        return true;
    }

private:
    void renderWhileActive(AudioBlock<float> block, const Transport& transport,
                           std::span<const MidiEvent> midi, midi::Output* output) noexcept {
        const CallbackGate::AudioScope audio(callbacks_);
        if (!audio) {
            if (output) output->reject();
            return; // Dry-through during state capture or publication.
        }
        initializedForPrepare_ = false;
        render(block, transport, midi, output);
    }

    std::vector<std::uint8_t> capture() const {
        if (!effect()) return pending_;
        const std::unique_ptr<ysfx_state_t, decltype(&ysfx_state_free)> state{
            ysfx_save_state(effect()), ysfx_state_free};
        if (!state || state->data_size > maxJsfxState)
            throw std::runtime_error("Could not save JSFX state within the supported size limit");
        if (!state->data_size) return {};
        return {state->data, state->data + state->data_size};
    }

    Runtime prepareEffect(const ProcessSpec& spec, const detail::ParameterValues& values,
                          std::vector<std::uint8_t>& payload) const {
        auto next = compile(spec);
        std::array<ysfx_state_slider_t, embedded::parameters.size()> sliders{};
        for (std::size_t i = 0; i < sliders.size(); ++i) {
            const auto& parameter = embedded::parameters[i];
            auto value = bindings_[i].load();
            const auto restored = std::ranges::find(values, parameter.id, &std::pair<ParamId, double>::first);
            if (restored != values.end()) value = parameter.clamp(restored->second);
            sliders[i] = {parameter.id - 1, value};
            ysfx_slider_set_value(next.get(), sliders[i].index, value);
        }
        ysfx_init(next.get());
        if (!payload.empty()) {
            ysfx_state_t state{sliders.data(), static_cast<std::uint32_t>(sliders.size()),
                               payload.data(), payload.size()};
            if (!ysfx_load_state(next.get(), &state))
                throw std::runtime_error("Could not restore the serialized JSFX state");
        }
        return next;
    }

    mutable CallbackGate callbacks_;
    std::optional<ProcessSpec> spec_;
    std::vector<std::uint8_t> pending_;
    bool initializedForPrepare_{};
};

} // namespace
} // namespace cell::jsfx

namespace cell::plugin {

const PluginDescriptor& descriptor() { return jsfx::embedded::descriptor; }
std::unique_ptr<Processor> createProcessor() {
    if constexpr (jsfx::embedded::hasSerialize) return std::make_unique<jsfx::StatefulJsfxProcessor>();
    return std::make_unique<jsfx::JsfxProcessor>();
}

} // namespace cell::plugin
