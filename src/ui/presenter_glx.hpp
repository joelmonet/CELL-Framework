// Original Cell Framework implementation; see LICENSE.
#pragma once
#include "presentation.hpp"
#include <X11/Xlib.h>
#include <memory>
#include <string>

namespace cell::ui::detail {
// OpenGL presentation through GLX for an existing X11 window. libGL is
// loaded at runtime, so plug-ins never link against it and hosts without GL
// simply use the software presenter. Returns null and sets `failure` when
// GLX, a matching framebuffer configuration or a context is unavailable.
std::unique_ptr<Presenter> createGlxPresenter(Display*, ::Window, int width, int height, std::string& failure);
}
