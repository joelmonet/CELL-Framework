// Original Cell Framework implementation; see LICENSE.
#pragma once
// Minimal libdbus binding loaded at runtime (libdbus-1.so.3), so plug-ins
// gain no link dependency and hosts without D-Bus simply skip AT-SPI. Only
// the calls Cell's AT-SPI provider needs are bound. GUI thread only.
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace cell::ui::detail::dbus {

struct Connection;
struct Message;
// Layout-compatible with DBusMessageIter on 32- and 64-bit platforms.
struct Iter {
    void* dummy1; void* dummy2; std::uint32_t dummy3;
    int dummy4, dummy5, dummy6, dummy7, dummy8, dummy9, dummy10, dummy11, pad1;
    void* pad2; void* pad3;
};
struct Error {
    const char* name{}; const char* message{};
    unsigned dummy1 : 1, dummy2 : 1, dummy3 : 1, dummy4 : 1, dummy5 : 1;
    void* padding1{};
};
enum class Handled { yes = 0, notYet = 1, needMemory = 2 };
using MessageFunction = Handled (*)(Connection*, Message*, void*);
struct ObjectVTable {
    void (*unregister)(Connection*, void*);
    MessageFunction message;
    void (*pad1)(void*); void (*pad2)(void*); void (*pad3)(void*); void (*pad4)(void*);
};

inline constexpr int typeInvalid = 0, typeByte = 'y', typeBoolean = 'b', typeInt16 = 'n', typeInt32 = 'i', typeUint32 = 'u',
                     typeDouble = 'd', typeString = 's', typeObjectPath = 'o', typeArray = 'a', typeVariant = 'v',
                     typeStruct = 'r', typeDictEntry = 'e';
inline constexpr int messageMethodCall = 1, messageReturn = 2, messageError = 3, messageSignal = 4;

struct Api {
    bool loaded{};
    void (*errorInit)(Error*){};
    void (*errorFree)(Error*){};
    std::uint32_t (*errorIsSet)(const Error*){};
    std::uint32_t (*threadsInitDefault)(){};
    Connection* (*busGetPrivate)(int, Error*){};
    Connection* (*connectionOpenPrivate)(const char*, Error*){};
    std::uint32_t (*busRegister)(Connection*, Error*){};
    const char* (*busGetUniqueName)(Connection*){};
    void (*setExitOnDisconnect)(Connection*, std::uint32_t){};
    void (*connectionClose)(Connection*){};
    void (*connectionUnref)(Connection*){};
    std::uint32_t (*connectionSend)(Connection*, Message*, std::uint32_t*){};
    void (*connectionFlush)(Connection*){};
    Message* (*sendWithReplyAndBlock)(Connection*, Message*, int, Error*){};
    std::uint32_t (*readWrite)(Connection*, int){};
    int (*dispatch)(Connection*){};
    std::uint32_t (*tryRegisterFallback)(Connection*, const char*, const ObjectVTable*, void*, Error*){};
    std::uint32_t (*unregisterObjectPath)(Connection*, const char*){};
    Message* (*newMethodCall)(const char*, const char*, const char*, const char*){};
    Message* (*newMethodReturn)(Message*){};
    Message* (*newError)(Message*, const char*, const char*){};
    Message* (*newSignal)(const char*, const char*, const char*){};
    void (*messageUnref)(Message*){};
    int (*messageGetType)(Message*){};
    const char* (*messageGetPath)(Message*){};
    const char* (*messageGetInterface)(Message*){};
    const char* (*messageGetMember)(Message*){};
    std::uint32_t (*messageGetNoReply)(Message*){};
    std::uint32_t (*iterInit)(Message*, Iter*){};
    void (*iterInitAppend)(Message*, Iter*){};
    int (*iterGetArgType)(Iter*){};
    void (*iterGetBasic)(Iter*, void*){};
    void (*iterRecurse)(Iter*, Iter*){};
    std::uint32_t (*iterNext)(Iter*){};
    std::uint32_t (*iterAppendBasic)(Iter*, int, const void*){};
    std::uint32_t (*iterOpenContainer)(Iter*, int, const char*, Iter*){};
    std::uint32_t (*iterCloseContainer)(Iter*, Iter*){};
};
// Loads libdbus once per process; never unloaded.
const Api& api();

// Appends arguments to a message. Containers nest like a stack.
class Writer {
public:
    explicit Writer(Message*);
    Writer& string(std::string_view);
    Writer& path(std::string_view);
    Writer& int16(std::int16_t);
    Writer& int32(std::int32_t);
    Writer& uint32(std::uint32_t);
    Writer& boolean(bool);
    Writer& real(double);
    Writer& reference(std::string_view bus, std::string_view path);  // (so)
    Writer& open(int type, const char* signature = nullptr);
    Writer& close();
private:
    std::vector<Iter> stack_;
    std::vector<std::string> keep_;
};

// Reads arguments in order; any type mismatch makes `ok` false.
class Reader {
public:
    explicit Reader(Message*);
    bool ok = true;
    std::string string();
    std::int32_t int32();
    std::uint32_t uint32();
    double real();  // also accepts a variant holding a double or integer
    int type();     // type of the next argument, typeInvalid at the end
private:
    Iter iter_{};
    bool more_{};
};

} // namespace cell::ui::detail::dbus
