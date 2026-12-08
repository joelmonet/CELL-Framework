// SPDX-License-Identifier: Apache-2.0
#include <cell/joining_thread.hpp>
#include <atomic>
#include <iostream>
#include <stdexcept>

namespace {
void require(bool value, const char* message) {
    if (!value) throw std::runtime_error(message);
}
}

int main() {
    try {
        const cell::StopToken empty;
        require(!empty.stop_possible() && !empty.stop_requested(), "Default stop token has state");
        std::atomic<unsigned> completed{};
        auto run = [&completed](cell::StopToken stop) {
            while (!stop.stop_requested()) std::this_thread::yield();
            ++completed;
        };
        cell::StopToken retained;
        {
            cell::JoiningThread worker(run);
            retained = worker.get_stop_token();
            cell::JoiningThread owner(std::move(worker));
            require(!worker.joinable() && owner.joinable() && retained.stop_possible(),
                    "Move did not transfer ownership");
            require(owner.request_stop() && !owner.request_stop() && retained.stop_requested(),
                    "Shared stop state did not update exactly once");
            owner.join();
        }
        require(retained.stop_requested() && completed == 1, "Join or retained token failed");
        {
            cell::JoiningThread first(run), second(run);
            const auto replaced = first.get_stop_token();
            first = std::move(second);
            require(!second.joinable() && first.joinable() && replaced.stop_requested() && completed == 2,
                    "Replacement did not stop and join the previous worker");
            cell::JoiningThread last;
            swap(first, last);
            require(!first.joinable() && last.joinable(), "Swap lost the active worker");
        }
        require(completed == 3, "Destructor did not stop and join the worker");
        int value = 0;
        {
            cell::JoiningThread plain([&value](std::unique_ptr<int> result) {
                value = *result;
            }, std::make_unique<int>(42));
            retained = plain.get_stop_token();
            plain.join();
            require(retained.stop_possible() && value == 42, "Move-only task arguments or join failed");
        }
        require(!retained.stop_possible() && !retained.stop_requested(),
                "An unrequested token was left with a requester after destruction");
        std::cout << "PASS: cooperative stop, move, swap, join-on-replacement and destruction\n";
    } catch (const std::exception& error) {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
