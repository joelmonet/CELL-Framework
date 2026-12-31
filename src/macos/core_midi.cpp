// SPDX-License-Identifier: Apache-2.0
#include <cell/macos_io.hpp>
#include "io_abi.hpp"
#include <atomic>
#include <thread>

namespace cell::midi {
namespace {
using namespace macos;

struct Receiver {
    CoreMidiPort::Receive receive;
    void* owner;
    std::atomic<bool> enabled{true};
    std::atomic<unsigned> active{};

    Receiver(CoreMidiPort::Receive callback, void* state) : receive(callback), owner(state) {}

    void close() noexcept {
        enabled = false;
        while (active.load()) std::this_thread::yield();
    }

    void deliver(const Events* events) noexcept {
        // Entry and disable are sequenced so close can join user callbacks,
        // including a delivery already queued by the system.
        active.fetch_add(1);
        if (enabled.load() && events && events->protocol == int(midi2)) {
            auto* packet = events->packets;
            std::size_t delivered{};
            for (UInt i = 0; i < events->count && delivered < eventCapacity; ++i) {
                const auto words = packet->size;
                if (!words || words > 64) break;
                for (UInt offset = 0; offset < words && delivered < eventCapacity;) {
                    const auto count = umpWordCount(packet->words[offset]);
                    if (!count || count > words - offset) break;
                    const auto event = MidiEvent::universalPacket(0, {packet->words + offset, count});
                    receive(owner, event, packet->stamp);
                    ++delivered;
                    offset += count;
                }
                if (i + 1 < events->count)
                    packet = reinterpret_cast<const Events::Packet*>(packet->words + words);
            }
        }
        active.fetch_sub(1);
    }
};
}

struct CoreMidiPort::Impl {
    DynamicLibrary midi, foundation;
    CreateString createString{};
    Release release{};
    Client clientCreate{};
    Midi::Output outputCreate{};
    Midi::Destination destinationCreate{};
    Midi::Dispose disposeEndpoint{}, disposePort{}, disposeClient{};
    Midi::Init init{};
    Midi::Add add{};
    Midi::Send send{};
    UInt client{}, output{}, destination{};
    std::shared_ptr<Receiver> receiver;

    Impl() {
        if (!midi.open("/System/Library/Frameworks/CoreMIDI.framework/CoreMIDI") ||
            !foundation.open("/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation"))
            throw std::runtime_error("Could not open Core MIDI and Core Foundation");
        createString = load<CreateString>(foundation, "CFStringCreateWithCString");
        release = load<Release>(foundation, "CFRelease");
        clientCreate = load<Client>(midi, "MIDIClientCreate");
        outputCreate = load<Midi::Output>(midi, "MIDIOutputPortCreate");
        destinationCreate = load<Midi::Destination>(midi, "MIDIDestinationCreateWithProtocol");
        disposeEndpoint = load<Midi::Dispose>(midi, "MIDIEndpointDispose");
        disposePort = load<Midi::Dispose>(midi, "MIDIPortDispose");
        disposeClient = load<Midi::Dispose>(midi, "MIDIClientDispose");
        init = load<Midi::Init>(midi, "MIDIEventListInit");
        add = load<Midi::Add>(midi, "MIDIEventListAdd");
        send = load<Midi::Send>(midi, "MIDISendEventList");
    }
};

CoreMidiPort::CoreMidiPort() : impl_(std::make_unique<Impl>()) {}
CoreMidiPort::~CoreMidiPort() { close(); }

void CoreMidiPort::open(std::string_view name, Receive receive, void* owner) {
    if (name.empty() || name.find('\0') != name.npos || !receive)
        throw std::invalid_argument("Specify a Core MIDI endpoint name and callback");
    close();
    auto& p = *impl_;
    const std::unique_ptr<const __CFString, Release> title(
        p.createString(nullptr, std::string(name).c_str(), utf8), p.release);
    if (!title) throw std::invalid_argument("Invalid Core MIDI endpoint name");

    const auto receiver = std::make_shared<Receiver>(receive, owner);
    p.receiver = receiver;
    try {
        check(p.clientCreate(title.get(), nullptr, nullptr, &p.client), "Create Core MIDI client");
        check(p.outputCreate(p.client, title.get(), &p.output), "Create Core MIDI output");
        // The copied system block owns the receiver through queued deliveries.
        check(p.destinationCreate(p.client, title.get(), int(midi2), &p.destination,
            ^(const Events* events, void*) { receiver->deliver(events); }), "Create Core MIDI destination");
    } catch (...) {
        close();
        throw;
    }
}

void CoreMidiPort::close() noexcept {
    auto& p = *impl_;
    if (p.receiver) p.receiver->close();
    if (p.destination) p.disposeEndpoint(p.destination);
    if (p.output) p.disposePort(p.output);
    if (p.client) p.disposeClient(p.client);
    p.destination = p.output = p.client = 0;
    p.receiver.reset();
}

std::uint32_t CoreMidiPort::destination() const noexcept { return impl_->destination; }

bool CoreMidiPort::send(std::uint32_t destination, const MidiEvent& event, std::uint64_t hostTime) const noexcept {
    auto& p = *impl_;
    if (!p.output || !destination || !validUmp(event)) return false;
    Events list{};
    auto* packet = p.init(&list, int(midi2));
    return packet && p.add(&list, sizeof(list), packet, hostTime, event.umpCount, event.ump.data()) &&
           p.send(p.output, destination, &list) == 0;
}

}
