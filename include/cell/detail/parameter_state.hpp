// Original Cell Framework implementation; see LICENSE.
#pragma once

#include <cell/parameters.hpp>
#include <set>

namespace cell::detail {

inline constexpr std::uint32_t parameterStateMagic = 0x4c4c4543u; // CELL
inline constexpr std::size_t parameterStateLimit = 1024 * 1024;

inline std::vector<std::byte> writeParameterState(const char* id, const ParameterBank& bank) {
    ByteWriter writer;
    writer.u32(parameterStateMagic);
    writer.u32(1);
    writer.u32(stableId(id));
    writer.u32(static_cast<std::uint32_t>(bank.descriptors().size()));
    for (const auto& parameter : bank.descriptors()) {
        writer.u32(parameter.id);
        writer.f64(bank.get(parameter.id));
    }
    return std::move(writer.bytes);
}

using ParameterValues = std::vector<std::pair<ParamId, double>>;

inline std::optional<ParameterValues> readParameterState(
        const char* id, const ParameterBank& bank, std::span<const std::byte> data) {
    if (data.size() > parameterStateLimit) return {};
    ByteReader reader(data);
    std::uint32_t magic{}, version{}, identity{}, count{};
    if (!reader.u32(magic) || magic != parameterStateMagic || !reader.u32(version) || version != 1 ||
        !reader.u32(identity) || identity != stableId(id) || !reader.u32(count) ||
        count > 65536 || reader.remaining() != std::size_t(count) * 12) return {};
    ParameterValues result;
    std::set<ParamId> seen;
    result.reserve(count);
    for (std::uint32_t i = 0; i < count; ++i) {
        ParamId parameter{};
        double value{};
        if (!reader.u32(parameter) || !reader.f64(value) || !std::isfinite(value) ||
            !seen.insert(parameter).second) return {};
        if (bank.find(parameter)) result.emplace_back(parameter, value);
    }
    return result;
}

} // namespace cell::detail
