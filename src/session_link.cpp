// SPDX-License-Identifier: Apache-2.0
#include <cell/session_link.hpp>
#include <cell/uuid.hpp>
#include <atomic>
#include <bit>
#include <cstring>
#include <new>
#include <string>

#if defined(__APPLE__)
#include <TargetConditionals.h>
#endif
#if defined(_WIN32)
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#elif (defined(__linux__) && !defined(__ANDROID__)) || (defined(__APPLE__) && TARGET_OS_OSX)
#define CELL_SESSION_POSIX 1
#include <fcntl.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>
#endif

namespace cell::session {
namespace {

constexpr std::string_view prefix = "csl1-";
constexpr std::string_view alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789-_";
constexpr std::uint64_t signature = 0x43454c4c534c0001;
constexpr std::size_t wordCount = 2 + maxPayload / sizeof(std::uint64_t);
constexpr auto closed = std::numeric_limits<std::uint64_t>::max();

struct alignas(64) SharedSlot {
    std::atomic<std::uint64_t> signature{};
    std::atomic<std::uint64_t> revision{};
    std::array<std::atomic<std::uint64_t>, wordCount> words{};
};
#if defined(_WIN32) || defined(CELL_SESSION_POSIX)
static_assert(sizeof(std::atomic<std::uint64_t>) == 8);
static_assert(std::atomic<std::uint64_t>::is_always_lock_free);
static_assert(sizeof(SharedSlot) == 128);
#endif

std::string makeToken() {
    std::array<std::byte, 16> bytes{};
    randomBytes(bytes);
    std::string token(prefix);
    std::uint32_t bits{};
    unsigned pending{};
    for (auto byte : bytes) {
        bits = (bits << 8) | std::to_integer<unsigned>(byte);
        pending += 8;
        while (pending >= 6) {
            pending -= 6;
            token += alphabet[(bits >> pending) & 63u];
        }
    }
    if (pending) token += alphabet[(bits << (6 - pending)) & 63u];
    return token;
}

bool validToken(std::string_view token) noexcept {
    return token.size() == prefix.size() + 22 && token.starts_with(prefix) &&
        token.substr(prefix.size()).find_first_not_of(alphabet) == std::string_view::npos;
}

// Map a single record. The reader always uses a read-only view. Only a
// successful exclusive create authorizes removing the POSIX name.
struct Mapping {
    void* view{};
#if defined(_WIN32)
    HANDLE handle{};
#elif defined(CELL_SESSION_POSIX)
    std::string name;
    bool owner{};
#endif

    bool open(std::string_view token, bool create) {
#if defined(_WIN32)
        std::wstring name = L"Local\\CellSessionLink-";
        name.append(token.begin(), token.end());
        if (create) {
            handle = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                        0, sizeof(SharedSlot), name.c_str());
            if (handle && GetLastError() == ERROR_ALREADY_EXISTS) return false;
        } else {
            handle = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
        }
        if (!handle) return false;
        view = MapViewOfFile(handle, create ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, sizeof(SharedSlot));
        return view != nullptr;
#elif defined(CELL_SESSION_POSIX)
        name = "/cp";
        name += token; // Fits the macOS POSIX shared-memory name limit.
        const int fd = shm_open(name.c_str(), create ? (O_CREAT | O_EXCL | O_RDWR) : O_RDONLY, 0600);
        if (fd < 0) return false;
        owner = create;
        struct stat info{};
        const bool ready = create ? ftruncate(fd, sizeof(SharedSlot)) == 0 :
            fstat(fd, &info) == 0 && info.st_size >= static_cast<off_t>(sizeof(SharedSlot)) &&
            info.st_uid == geteuid() && (info.st_mode & 077) == 0;
        if (ready) {
            const auto mapped = mmap(nullptr, sizeof(SharedSlot), create ? (PROT_READ | PROT_WRITE) : PROT_READ,
                                     MAP_SHARED, fd, 0);
            if (mapped != MAP_FAILED) view = mapped;
        }
        close(fd);
        return view != nullptr;
#else
        (void)token;
        (void)create;
        return false;
#endif
    }

    ~Mapping() {
#if defined(_WIN32)
        if (view) UnmapViewOfFile(view);
        if (handle) CloseHandle(handle);
#elif defined(CELL_SESSION_POSIX)
        if (owner) shm_unlink(name.c_str());
        if (view) munmap(view, sizeof(SharedSlot));
#endif
    }
};
} // namespace

struct Publisher::State {
    std::string token;
    Mapping mapping;
    SharedSlot* slot{};
    std::uint64_t revision{};
    ~State() {
        if (slot) slot->revision.store(closed, std::memory_order_seq_cst);
    }
};

struct Subscriber::State {
    Mapping mapping;
    const SharedSlot* slot{};
    std::uint64_t revision{};
};

Publisher::Publisher() noexcept = default;
Publisher::~Publisher() = default;
Publisher::Publisher(Publisher&&) noexcept = default;
Publisher& Publisher::operator=(Publisher&&) noexcept = default;

std::optional<Publisher> Publisher::create() {
    Publisher endpoint;
    endpoint.state_ = std::make_unique<State>();
    auto& state = *endpoint.state_;
    state.token = makeToken();
    if (!state.mapping.open(state.token, true)) return {};
    state.slot = ::new (state.mapping.view) SharedSlot{};
    state.slot->signature.store(signature, std::memory_order_release);
    return endpoint;
}

std::string_view Publisher::token() const noexcept {
    return state_ ? std::string_view(state_->token) : std::string_view{};
}

bool Publisher::publish(std::uint32_t schema, std::span<const std::byte> payload,
                        std::int64_t samplePosition) noexcept {
    if (!state_ || !schema || payload.size() > maxPayload || state_->revision >= closed - 2) return false;
    auto& state = *state_;
    std::array<std::uint64_t, wordCount> words{};
    words[0] = (std::uint64_t(schema) << 32) | payload.size();
    words[1] = std::bit_cast<std::uint64_t>(samplePosition);
    if (!payload.empty()) std::memcpy(words.data() + 2, payload.data(), payload.size());

    // Publish under a sequence counter. The atomic payload and total order
    // make overlap detectable even when another process is reading.
    state.slot->revision.store(state.revision + 1, std::memory_order_seq_cst);
    for (std::size_t i = 0; i < words.size(); ++i)
        state.slot->words[i].store(words[i], std::memory_order_seq_cst);
    state.revision += 2;
    state.slot->revision.store(state.revision, std::memory_order_seq_cst);
    return true;
}

Subscriber::Subscriber() noexcept = default;
Subscriber::~Subscriber() = default;
Subscriber::Subscriber(Subscriber&&) noexcept = default;
Subscriber& Subscriber::operator=(Subscriber&&) noexcept = default;

std::optional<Subscriber> Subscriber::connect(std::string_view token) {
    if (!validToken(token)) return {};
    Subscriber endpoint;
    endpoint.state_ = std::make_unique<State>();
    auto& state = *endpoint.state_;
    if (!state.mapping.open(token, false)) return {};
    state.slot = static_cast<const SharedSlot*>(state.mapping.view);
    if (state.slot->signature.load(std::memory_order_acquire) != signature ||
        state.slot->revision.load(std::memory_order_seq_cst) == closed) return {};
    return endpoint;
}

ReadResult Subscriber::read(Message& message) noexcept {
    if (!state_) return ReadResult::closed;
    auto& state = *state_;
    const auto& slot = *state.slot;
    const auto begin = slot.revision.load(std::memory_order_seq_cst);
    if (begin == closed) return ReadResult::closed;
    if (begin == state.revision) return ReadResult::unchanged;
    if (begin & 1) return ReadResult::busy;
    std::array<std::uint64_t, wordCount> words{};
    for (std::size_t i = 0; i < words.size(); ++i)
        words[i] = slot.words[i].load(std::memory_order_seq_cst);
    const auto end = slot.revision.load(std::memory_order_seq_cst);
    if (end == closed) return ReadResult::closed;
    if (begin != end) return ReadResult::busy;

    const auto schema = static_cast<std::uint32_t>(words[0] >> 32);
    const auto size = static_cast<std::uint32_t>(words[0]);
    if (!schema || size > maxPayload) return ReadResult::invalid;
    message = {.revision = begin / 2, .schema = schema, .size = size,
               .samplePosition = std::bit_cast<std::int64_t>(words[1])};
    std::memcpy(message.data.data(), words.data() + 2, size);
    state.revision = begin;
    return ReadResult::updated;
}

} // namespace cell::session
