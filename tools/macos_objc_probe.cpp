// Original Cell Framework implementation; see LICENSE.
// Runtime test for a macOS executable cross-linked with libSystem alone.
#include <dlfcn.h>
#include <objc/runtime.h>
#include <cstdio>

namespace {
template <class Function>
Function resolve(void* library, const char* symbol) {
    return reinterpret_cast<Function>(dlsym(library, symbol));
}

int fail(const char* message) {
    std::fprintf(stderr, "%s\n", message);
    return 1;
}

void action(id, SEL) {}

void checkFramework(const char* framework, const char* path, const char* symbol) {
    void* library = dlopen(path, RTLD_NOW | RTLD_LOCAL);
    if (!library) {
        std::printf("%s: could not load: %s\n", framework, dlerror());
        return;
    }
    const bool found = dlsym(library, symbol) != nullptr;
    std::printf("%s: %s %s\n", framework, symbol, found ? "resolved" : "missing");
}
} // namespace

int main() {
    void* runtime = dlopen("/usr/lib/libobjc.A.dylib", RTLD_LOCAL | RTLD_NOW);
    if (!runtime)
        return fail(dlerror());

    const auto getClass = resolve<decltype(&objc_getClass)>(runtime, "objc_getClass");
    const auto addMethod = resolve<decltype(&class_addMethod)>(runtime, "class_addMethod");
    const auto registerName = resolve<decltype(&sel_registerName)>(runtime, "sel_registerName");
    const auto allocateClass = resolve<decltype(&objc_allocateClassPair)>(runtime, "objc_allocateClassPair");
    const auto disposeClass = resolve<decltype(&objc_disposeClassPair)>(runtime, "objc_disposeClassPair");
    if (!getClass || !addMethod || !registerName || !allocateClass || !disposeClass)
        return fail("Could not resolve the Objective-C runtime entry points");

    if (dlsym(runtime, "cell_nonexistent_runtime_symbol") != nullptr)
        return fail("The symbol lookup returned a result for an unknown entry point");

    if (!dlopen("/System/Library/Frameworks/Foundation.framework/Foundation", RTLD_NOW | RTLD_LOCAL))
        return fail(dlerror());
    const auto superclass = getClass("NSObject");
    if (!superclass || getClass("CellProbeMissingClass") != nullptr)
        return fail("Objective-C class lookup returned an unexpected result");

    const auto selector = registerName("cellProbeAction");
    if (!selector || selector != registerName("cellProbeAction"))
        return fail("Objective-C selector registration returned an unexpected result");

    const auto probe = allocateClass(superclass, "CellCrossBuildRuntimeProbe", 0);
    if (!probe)
        return fail("Could not create the temporary Objective-C subclass");
    const auto implementation = reinterpret_cast<IMP>(&action);
    const bool added = addMethod(probe, selector, implementation, "v@:");
    const bool duplicate = addMethod(probe, selector, implementation, "v@:");
    disposeClass(probe);
    if (!added || duplicate)
        return fail("Objective-C method installation returned an unexpected result");

    std::puts("PASS: Objective-C loader resolved symbols, looked up NSObject, registered a selector, and installed a method.");
    checkFramework("CoreFoundation", "/System/Library/Frameworks/CoreFoundation.framework/CoreFoundation",
                   "CFDataCreate");
    checkFramework("CoreAudio", "/System/Library/Frameworks/CoreAudio.framework/CoreAudio",
                   "AudioObjectGetPropertyData");
    checkFramework("AudioToolbox", "/System/Library/Frameworks/AudioToolbox.framework/AudioToolbox",
                   "AudioComponentFindNext");
    checkFramework("CoreMIDI", "/System/Library/Frameworks/CoreMIDI.framework/CoreMIDI", "MIDIEventListInit");
    checkFramework("AppKit", "/System/Library/Frameworks/AppKit.framework/AppKit", "OBJC_CLASS_$_NSView");
    checkFramework("WebKit", "/System/Library/Frameworks/WebKit.framework/WebKit", "OBJC_CLASS_$_WKWebView");
}
