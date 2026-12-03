// SPDX-License-Identifier: Apache-2.0
#include <cell/session_scalar.hpp>
#include <algorithm>
#include <cstring>

namespace {
using namespace cell::session;

// Public Cockos REAPER extension entry-point layout. Only registration is
// used here. The Lua side uses the documented gmem API.
struct Host {
    int version;
    void* mainWindow;
    int (*registerFunction)(const char*, void*);
    void* (*getFunction)(const char*);
};
constexpr int reaperExtensionVersion = 0x20e;

struct Route {
    int handle{};
    std::optional<Publisher> publisher;
    std::optional<Subscriber> subscriber;
};
std::array<Route, 32> routes;
int lastHandle{};
Host* host{};

Route* findRoute(int handle) noexcept {
    if (!handle) return nullptr;
    for (auto& route : routes)
        if (route.handle == handle) return &route;
    return nullptr;
}

int open(const char* token) noexcept {
    const auto available = std::find_if(routes.begin(), routes.end(), [](const Route& route) { return !route.handle; });
    if (available == routes.end() || lastHandle == std::numeric_limits<int>::max()) return 0;
    try {
        if (token && *token) {
            available->subscriber = Subscriber::connect(token);
            if (!available->subscriber) return 0;
        } else {
            available->publisher = Publisher::create();
            if (!available->publisher) return 0;
        }
        return available->handle = ++lastHandle;
    } catch (...) {
        return 0;
    }
}

const char* linkToken(int handle) noexcept {
    const auto* route = findRoute(handle);
    return route && route->publisher ? route->publisher->token().data() : "";
}

bool send(int handle, double value) noexcept {
    auto* route = findRoute(handle);
    return route && route->publisher && std::isfinite(value) && value >= 0. && value <= 1. &&
        publishScalar(*route->publisher, static_cast<float>(value));
}

double receive(int handle) noexcept {
    auto* route = findRoute(handle);
    if (!route || !route->subscriber) return -2.;
    Message message;
    const auto result = route->subscriber->read(message);
    if (result == ReadResult::closed) return -2.;
    if (result == ReadResult::updated)
        if (const auto value = decodeScalar(message)) return *value;
    return -1.;
}

bool close(int handle) noexcept {
    if (auto* route = findRoute(handle)) {
        *route = {};
        return true;
    }
    return false;
}

int handleArgument(void** args) noexcept {
    return static_cast<int>(reinterpret_cast<std::intptr_t>(args[0]));
}
void* integerResult(int value) noexcept {
    return reinterpret_cast<void*>(static_cast<std::intptr_t>(value));
}
void* openScript(void** args, int count) {
    return integerResult(count == 1 ? open(static_cast<const char*>(args[0])) : 0);
}
void* tokenScript(void** args, int count) {
    return const_cast<char*>(count == 1 ? linkToken(handleArgument(args)) : "");
}
void* sendScript(void** args, int count) {
    return integerResult(count == 2 && args[1] && send(handleArgument(args), *static_cast<const double*>(args[1])));
}
void* receiveScript(void** args, int count) {
    // REAPER appends caller-owned storage for a floating-point return value.
    if (count != 2 || !args[1]) return nullptr;
    *static_cast<double*>(args[1]) = receive(handleArgument(args));
    return args[1];
}
void* closeScript(void** args, int count) {
    return integerResult(count == 1 && close(handleArgument(args)));
}

struct Registration { const char* key; void* value; };
#define CELL_SCRIPT_API(name, function, bridge, types) \
    {"API_" #name, reinterpret_cast<void*>(function)}, \
    {"APIdef_" #name, const_cast<char*>(types)}, \
    {"APIvararg_" #name, reinterpret_cast<void*>(bridge)}

const Registration registrations[]{
    CELL_SCRIPT_API(CELL_JSFX_Open, open, openScript,
        "int\0const char*\0token\0Open a CELL subscriber for a token, or a publisher for an empty token."),
    CELL_SCRIPT_API(CELL_JSFX_Token, linkToken, tokenScript,
        "const char*\0int\0handle\0Retrieve the token for a CELL publisher."),
    CELL_SCRIPT_API(CELL_JSFX_Send, send, sendScript,
        "bool\0int,double\0handle,value\0Send a normalized CELL scalar."),
    CELL_SCRIPT_API(CELL_JSFX_Receive, receive, receiveScript,
        "double\0int\0handle\0Read a new CELL scalar. -1 means no new value; -2 means closed."),
    CELL_SCRIPT_API(CELL_JSFX_Close, close, closeScript,
        "bool\0int\0handle\0Close the CELL endpoint.")
};
#undef CELL_SCRIPT_API

std::size_t registered{};
void detach() {
    while (registered) {
        const auto& item = registrations[--registered];
        // Longest registration key fits this buffer, including '-' and NUL.
        char removal[64] = "-";
        std::strncat(removal, item.key, sizeof(removal) - 2);
        host->registerFunction(removal, item.value);
    }
    for (auto& route : routes) route = {};
    host = nullptr;
}
} // namespace

#if defined(_WIN32)
#define CELL_REAPER_EXPORT __declspec(dllexport)
#else
#define CELL_REAPER_EXPORT __attribute__((visibility("default")))
#endif
extern "C" CELL_REAPER_EXPORT int ReaperPluginEntry(void*, Host* context) noexcept {
    if (!context) {
        if (host) detach();
        return 0;
    }
    if (host || context->version != reaperExtensionVersion || !context->registerFunction) return 0;
    host = context;
    for (const auto& item : registrations) {
        if (!host->registerFunction(item.key, item.value)) {
            detach();
            return 0;
        }
        ++registered;
    }
    return 1;
}
