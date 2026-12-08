// SPDX-License-Identifier: Apache-2.0
#include <cell/state_migration.hpp>

#include <iostream>

int main() {
#if defined(CELL_STATE_MIGRATION_TEST_REQUIRES_FMA)
    if (!__builtin_cpu_supports("fma")) {
        std::cout << "CPU does not support FMA\n";
        return 77;
    }
#endif

    using namespace cell::migration;
    const Schema schema("State", {
        {"stepped", "stepped", Kind::float32, -60.f, 12.f, .001f, 1.f, 0.f},
        {"continuous", "continuous", Kind::float32, -60.f, 12.f, 0.f, 1.f, 0.f},
    });
    const auto document = cell::legacy::readXml(
        "<State><PARAM id='stepped' value='-4.321'/>"
        "<PARAM id='continuous' value='-23.997'/></State>");
    const auto restored = prepare(document, schema, schema.defaults());
    constexpr float stepped = -0x1.148b4p+2f;
    constexpr float continuous = -0x1.7ff3b8p+4f;
    if (restored.value("stepped") != stepped || restored.value("continuous") != continuous) {
        std::cerr << std::hexfloat
                  << "stepped: got " << restored.value("stepped") << ", expected " << stepped << '\n'
                  << "continuous: got " << restored.value("continuous") << ", expected " << continuous << '\n';
        return 1;
    }
    std::cout << "PASS: legacy snapped and continuous float32 state migration\n";
}
