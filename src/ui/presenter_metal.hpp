// Original Cell Framework implementation; see LICENSE.
#pragma once
#include "presentation.hpp"
#include <memory>
#include <string>

namespace cell::ui::detail {
// Metal presentation through a CAMetalLayer added as a sublayer of the
// editor's (layer-backed) NSView. `layerHost` is that view's CALayer, passed
// as void* so this header stays plain C++. Returns null and sets `failure`
// when no Metal device is available.
class MetalPresenter : public Presenter {
public:
    // Keeps the Metal layer matched to the view's bounds and backing scale.
    virtual void layout(double widthPoints, double heightPoints, double backingScale) = 0;
};
std::unique_ptr<MetalPresenter> createMetalPresenter(void* layerHost, int width, int height, std::string& failure);
}
