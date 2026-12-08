// Original Cell Framework implementation; see LICENSE.
#pragma once
#include "presentation.hpp"
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>
#include <memory>
#include <string>

namespace cell::ui::detail {
// Direct3D 11 presentation through a flip-model DXGI swap chain on the
// editor's HWND. d3d11.dll is loaded at runtime, so consumers link nothing
// new. Returns null and sets `failure` when no hardware device or swap chain
// can be created; the window then keeps the GDI path.
std::unique_ptr<Presenter> createD3D11Presenter(HWND, int width, int height, std::string& failure);
}
