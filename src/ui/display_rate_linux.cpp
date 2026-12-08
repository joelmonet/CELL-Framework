// Original Cell Framework implementation; see LICENSE.
// X11 monitor refresh rate through XRandR 1.2. libXrandr is opened at run
// time; the few structures used are declared here from the protocol's
// published layout, so no development package is needed to build.
#include "presentation.hpp"
#include <X11/Xlib.h>
#include <dlfcn.h>
#include <algorithm>

namespace cell::ui::detail {
namespace {
using RRCrtc = XID;
using RRMode = XID;
using RROutput = XID;
struct ModeInfo {
    RRMode id; unsigned width, height; unsigned long dotClock;
    unsigned hSyncStart, hSyncEnd, hTotal, hSkew, vSyncStart, vSyncEnd, vTotal;
    char* name; unsigned nameLength; unsigned long modeFlags;
};
struct ScreenResources {
    Time timestamp, configTimestamp; int ncrtc; RRCrtc* crtcs; int noutput; RROutput* outputs; int nmode; ModeInfo* modes;
};
struct CrtcInfo {
    Time timestamp; int x, y; unsigned width, height; RRMode mode; unsigned short rotation; int noutput; RROutput* outputs;
    unsigned short rotations; int npossible; RROutput* possible;
};
constexpr unsigned long interlace = 0x10, doubleScan = 0x20;

struct Randr {
    void* library{};
    int (*queryExtension)(Display*, int*, int*){};
    ScreenResources* (*resources)(Display*, ::Window){};
    void (*freeResources)(ScreenResources*){};
    CrtcInfo* (*crtc)(Display*, ScreenResources*, RRCrtc){};
    void (*freeCrtc)(CrtcInfo*){};
    Randr() {
        library = dlopen("libXrandr.so.2", RTLD_NOW | RTLD_LOCAL);
        if (!library) return;
        const auto load = [&](auto& target, const char* name) { target = reinterpret_cast<std::remove_reference_t<decltype(target)>>(dlsym(library, name)); };
        load(queryExtension, "XRRQueryExtension");
        load(resources, "XRRGetScreenResourcesCurrent");
        load(freeResources, "XRRFreeScreenResources");
        load(crtc, "XRRGetCrtcInfo");
        load(freeCrtc, "XRRFreeCrtcInfo");
    }
    bool usable() const noexcept { return queryExtension && resources && freeResources && crtc && freeCrtc; }
};
const Randr& randr() { static const Randr value; return value; }

double modeRate(const ModeInfo& mode) {
    if (!mode.hTotal || !mode.vTotal || !mode.dotClock) return 0;
    double lines = mode.vTotal;
    if (mode.modeFlags & doubleScan) lines *= 2;
    if (mode.modeFlags & interlace) lines /= 2;
    return double(mode.dotClock) / (double(mode.hTotal) * lines);
}
} // namespace

double x11RefreshRate(void* displayPointer, unsigned long window) {
    auto* display = static_cast<Display*>(displayPointer);
    const auto& r = randr();
    int event{}, error{};
    if (!display || !window || !r.usable() || !r.queryExtension(display, &event, &error)) return 0;
    XWindowAttributes attributes{};
    if (!XGetWindowAttributes(display, window, &attributes)) return 0;
    int x{}, y{};
    ::Window child{};
    XTranslateCoordinates(display, window, attributes.root, 0, 0, &x, &y, &child);
    auto* resources = r.resources(display, attributes.root);
    if (!resources) return 0;
    double best = 0;
    long bestArea = -1;
    for (int i = 0; i < resources->ncrtc; ++i) {
        auto* info = r.crtc(display, resources, resources->crtcs[i]);
        if (!info) continue;
        if (info->mode) {
            const long w = std::max(0, std::min(x + attributes.width, info->x + int(info->width)) - std::max(x, info->x));
            const long h = std::max(0, std::min(y + attributes.height, info->y + int(info->height)) - std::max(y, info->y));
            const long area = w * h;
            for (int m = 0; m < resources->nmode; ++m) {
                if (resources->modes[m].id != info->mode) continue;
                // Most overlap wins; with none (an unmapped window) the fastest monitor.
                const double rate = modeRate(resources->modes[m]);
                if (area > bestArea || (area == bestArea && rate > best)) { bestArea = area; best = rate; }
            }
        }
        r.freeCrtc(info);
    }
    r.freeResources(resources);
    return best;
}
} // namespace cell::ui::detail
