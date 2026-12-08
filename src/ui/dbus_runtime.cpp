// Original Cell Framework implementation; see LICENSE.
#include "dbus_runtime.hpp"
#include <dlfcn.h>

namespace cell::ui::detail::dbus {
namespace {
template <class F> bool bind(void* library, F& target, const char* name) {
    target = reinterpret_cast<F>(dlsym(library, name));
    return target != nullptr;
}
Api load() {
    Api a;
    void* library = dlopen("libdbus-1.so.3", RTLD_LAZY | RTLD_LOCAL);
    if (!library) return a;
    a.loaded = bind(library, a.errorInit, "dbus_error_init") && bind(library, a.errorFree, "dbus_error_free") &&
        bind(library, a.errorIsSet, "dbus_error_is_set") && bind(library, a.threadsInitDefault, "dbus_threads_init_default") &&
        bind(library, a.busGetPrivate, "dbus_bus_get_private") && bind(library, a.connectionOpenPrivate, "dbus_connection_open_private") &&
        bind(library, a.busRegister, "dbus_bus_register") && bind(library, a.busGetUniqueName, "dbus_bus_get_unique_name") &&
        bind(library, a.setExitOnDisconnect, "dbus_connection_set_exit_on_disconnect") &&
        bind(library, a.connectionClose, "dbus_connection_close") && bind(library, a.connectionUnref, "dbus_connection_unref") &&
        bind(library, a.connectionSend, "dbus_connection_send") && bind(library, a.connectionFlush, "dbus_connection_flush") &&
        bind(library, a.sendWithReplyAndBlock, "dbus_connection_send_with_reply_and_block") &&
        bind(library, a.readWrite, "dbus_connection_read_write") && bind(library, a.dispatch, "dbus_connection_dispatch") &&
        bind(library, a.tryRegisterFallback, "dbus_connection_try_register_fallback") &&
        bind(library, a.unregisterObjectPath, "dbus_connection_unregister_object_path") &&
        bind(library, a.newMethodCall, "dbus_message_new_method_call") && bind(library, a.newMethodReturn, "dbus_message_new_method_return") &&
        bind(library, a.newError, "dbus_message_new_error") && bind(library, a.newSignal, "dbus_message_new_signal") &&
        bind(library, a.messageUnref, "dbus_message_unref") && bind(library, a.messageGetType, "dbus_message_get_type") &&
        bind(library, a.messageGetPath, "dbus_message_get_path") && bind(library, a.messageGetInterface, "dbus_message_get_interface") &&
        bind(library, a.messageGetMember, "dbus_message_get_member") && bind(library, a.messageGetNoReply, "dbus_message_get_no_reply") &&
        bind(library, a.iterInit, "dbus_message_iter_init") && bind(library, a.iterInitAppend, "dbus_message_iter_init_append") &&
        bind(library, a.iterGetArgType, "dbus_message_iter_get_arg_type") && bind(library, a.iterGetBasic, "dbus_message_iter_get_basic") &&
        bind(library, a.iterRecurse, "dbus_message_iter_recurse") && bind(library, a.iterNext, "dbus_message_iter_next") &&
        bind(library, a.iterAppendBasic, "dbus_message_iter_append_basic") &&
        bind(library, a.iterOpenContainer, "dbus_message_iter_open_container") &&
        bind(library, a.iterCloseContainer, "dbus_message_iter_close_container");
    // The host may use libdbus from other threads; locking must be on.
    if (a.loaded) a.threadsInitDefault();
    return a;
}
} // namespace

const Api& api() {
    static const Api value = load();
    return value;
}

Writer::Writer(Message* message) {
    stack_.emplace_back();
    api().iterInitAppend(message, &stack_.back());
}
Writer& Writer::string(std::string_view text) {
    keep_.emplace_back(text);
    const char* value = keep_.back().c_str();
    api().iterAppendBasic(&stack_.back(), typeString, &value);
    return *this;
}
Writer& Writer::path(std::string_view text) {
    keep_.emplace_back(text);
    const char* value = keep_.back().c_str();
    api().iterAppendBasic(&stack_.back(), typeObjectPath, &value);
    return *this;
}
Writer& Writer::int16(std::int16_t value) { api().iterAppendBasic(&stack_.back(), typeInt16, &value); return *this; }
Writer& Writer::int32(std::int32_t value) { api().iterAppendBasic(&stack_.back(), typeInt32, &value); return *this; }
Writer& Writer::uint32(std::uint32_t value) { api().iterAppendBasic(&stack_.back(), typeUint32, &value); return *this; }
Writer& Writer::boolean(bool value) {
    const std::uint32_t wire = value ? 1 : 0;  // dbus_bool_t is 32-bit
    api().iterAppendBasic(&stack_.back(), typeBoolean, &wire);
    return *this;
}
Writer& Writer::real(double value) { api().iterAppendBasic(&stack_.back(), typeDouble, &value); return *this; }
Writer& Writer::reference(std::string_view bus, std::string_view object) { return open(typeStruct).string(bus).path(object).close(); }
Writer& Writer::open(int type, const char* signature) {
    Iter child{};
    api().iterOpenContainer(&stack_.back(), type, signature, &child);
    stack_.push_back(child);
    return *this;
}
Writer& Writer::close() {
    auto child = stack_.back();
    stack_.pop_back();
    api().iterCloseContainer(&stack_.back(), &child);
    return *this;
}

Reader::Reader(Message* message) { more_ = api().iterInit(message, &iter_); }
int Reader::type() { return more_ ? api().iterGetArgType(&iter_) : typeInvalid; }
std::string Reader::string() {
    if (type() != typeString && type() != typeObjectPath) { ok = false; return {}; }
    const char* value{};
    api().iterGetBasic(&iter_, &value);
    more_ = api().iterNext(&iter_);
    return value ? value : "";
}
std::int32_t Reader::int32() {
    if (type() != typeInt32) { ok = false; return 0; }
    std::int32_t value{};
    api().iterGetBasic(&iter_, &value);
    more_ = api().iterNext(&iter_);
    return value;
}
std::uint32_t Reader::uint32() {
    if (type() != typeUint32) { ok = false; return 0; }
    std::uint32_t value{};
    api().iterGetBasic(&iter_, &value);
    more_ = api().iterNext(&iter_);
    return value;
}
double Reader::real() {
    Iter* at = &iter_;
    Iter inner{};
    if (type() == typeVariant) { api().iterRecurse(&iter_, &inner); at = &inner; }
    const int kind = api().iterGetArgType(at);
    double result{};
    if (kind == typeDouble) api().iterGetBasic(at, &result);
    else if (kind == typeInt32) { std::int32_t v{}; api().iterGetBasic(at, &v); result = v; }
    else if (kind == typeUint32) { std::uint32_t v{}; api().iterGetBasic(at, &v); result = v; }
    else { ok = false; return 0; }
    more_ = api().iterNext(&iter_);
    return result;
}

} // namespace cell::ui::detail::dbus
