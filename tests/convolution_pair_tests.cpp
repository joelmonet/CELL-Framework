// SPDX-License-Identifier: Apache-2.0
#include <cell/convolution.hpp>
#include "allocation_watch.hpp"
#include <bit>
#include <iostream>

namespace {
using cell::dsp::Convolver;

void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}

std::vector<float> kernel(unsigned length, double phase) {
    std::vector<float> result(length);
    for (unsigned n = 0; n < length; ++n)
        result[n] = float(std::cos(n * phase) * std::exp(-double(n) / 91));
    return result;
}

bool sameBits(float left, float right) {
    return std::bit_cast<std::uint32_t>(left) == std::bit_cast<std::uint32_t>(right);
}

void comparePair(unsigned leftLength, unsigned rightLength, unsigned leftPartition,
                 unsigned rightPartition, bool mixInputs) {
    const auto leftKernel = kernel(leftLength, .19);
    const auto rightKernel = kernel(rightLength, .29);
    Convolver left, right, expectedLeft, expectedRight;
    left.prepare(leftKernel, leftPartition);
    right.prepare(rightKernel, rightPartition);
    expectedLeft.prepare(leftKernel, leftPartition);
    expectedRight.prepare(rightKernel, rightPartition);
    require(left.latency() == 0 && right.latency() == 0, "Paired filter added latency");
    std::uint32_t random = 128;
    for (unsigned frame = 0; frame < 10000; ++frame) {
        if (frame == 6001) {
            left.reset();
            right.reset();
            expectedLeft.reset();
            expectedRight.reset();
        }
        if (mixInputs && frame == 7000) {
            right.process(1);
            expectedRight.process(1);
        }
        random = random * 1664525u + 1013904223u;
        const float input = frame % 31 == 1 ? 0.f : float(int(random >> 8) - 8388608) / 8388608;
        const bool different = mixInputs && frame % 97 < 11;
        const float rightInput = different ? -input : input;
        const float referenceLeft = expectedLeft.process(input);
        const float referenceRight = expectedRight.process(rightInput);
        cell_test::allocations = cell_test::deletions = 0;
        cell_test::audio = true;
        const auto actual = different
            ? std::array{left.process(input), right.process(rightInput)}
            : Convolver::processPair(left, right, input);
        cell_test::audio = false;
        require(sameBits(actual[0], referenceLeft) && sameBits(actual[1], referenceRight),
                "Paired processing changed one of the independent waveforms");
        require(cell_test::allocations == 0 && cell_test::deletions == 0,
                "Paired processing allocated or reclaimed storage on the callback");
    }
}

void compareAliasedPair() {
    auto impulse = kernel(223, .47);
    Convolver filter, reference;
    filter.prepare(impulse, 32);
    reference.prepare(impulse, 32);
    for (unsigned frame = 0; frame < 512; ++frame) {
        const float input = frame == 0 ? 1.f : 0.f;
        const auto actual = Convolver::processPair(filter, filter, input);
        const float expected = reference.process(input);
        require(sameBits(actual[0], expected) && sameBits(actual[1], expected),
                "An aliased pair advanced the same filter twice");
    }
}
}

int main() {
    try {
        for (unsigned partition : {8u, 64u, 128u})
            for (auto [left, right] : {std::pair{1u, 1u}, std::pair{7u, 193u}, std::pair{65u, 558u},
                                       std::pair{558u, 1116u}, std::pair{558u, 558u}})
                for (bool mixed : {false, true})
                    comparePair(left, right, partition, partition, mixed);
        comparePair(257, 558, 64, 128, true);
        compareAliasedPair();
        std::cout << "PASS: paired convolution matches independent processing without callback allocations\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
