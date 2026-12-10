// Original Cell Framework implementation; see LICENSE.
// Metal presentation for macOS editors. Canvas still rasterizes with
// Blend2D. The frame lives in a Metal texture; only dirty rectangles are
// uploaded, then a blit copies it into the layer's drawable. Display sync is
// off, so the host's main thread never waits on the display.
#include "presenter_metal.hpp"
#import <Metal/Metal.h>
#import <QuartzCore/CAMetalLayer.h>
#import <QuartzCore/CATransaction.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace cell::ui::detail {
namespace {

class Metal final : public MetalPresenter {
public:
    bool create(CALayer* host, int width, int height, std::string& failure) {
        device_ = MTLCreateSystemDefaultDevice();
        if (!device_) { failure = "no Metal device is available"; return false; }
        queue_ = [device_ newCommandQueue];
        if (!queue_) { failure = "Metal command queue creation failed"; return false; }
        layer_ = [CAMetalLayer layer];
        layer_.device = device_;
        layer_.pixelFormat = MTLPixelFormatBGRA8Unorm;
        // The drawable is a blit destination, not only a render target.
        layer_.framebufferOnly = NO;
        // Matches the software path, which composites premultiplied pixels.
        layer_.opaque = NO;
        layer_.displaySyncEnabled = NO;
        layer_.maximumDrawableCount = 3;
        layer_.allowsNextDrawableTimeout = YES;
        // No implicit animations when the host resizes the editor.
        id none = (id)[NSNull null];
        layer_.actions = @{@"bounds": none, @"position": none, @"contents": none};
        host_ = host;
        [host addSublayer:layer_];
        name_ = std::string("Metal (") + (device_.name ? device_.name.UTF8String : "GPU") + ")";
        if (!allocate(width, height)) { failure = "frame texture allocation failed"; return false; }
        return true;
    }

    ~Metal() override {
        [layer_ removeFromSuperlayer];
        layer_ = nil;
        frame_ = nil;
        queue_ = nil;
        device_ = nil;
    }

    const char* name() const noexcept override { return name_.c_str(); }
    bool gpu() const noexcept override { return true; }

    void layout(double widthPoints, double heightPoints, double backingScale) override {
        [CATransaction begin];
        [CATransaction setDisableActions:YES];
        layer_.frame = CGRectMake(0, 0, widthPoints, heightPoints);
        layer_.contentsScale = backingScale;
        [CATransaction commit];
    }

    bool resize(int width, int height) override { return !failed_ && allocate(width, height); }

    bool present(const FrameView& frame, std::span<const PixelRect> dirty) override {
        if (failed_ || frame.width != width_ || frame.height != height_ || frame.stride <= 0) return false;
        for (const auto& requested : dirty) {
            const auto rect = intersect(requested, {0, 0, frame.width, frame.height});
            if (rect.empty()) continue;
            const auto* first = static_cast<const std::byte*>(frame.pixels) + std::size_t(rect.y) * std::size_t(frame.stride) + std::size_t(rect.x) * 4;
            [frame_ replaceRegion:MTLRegionMake2D(NSUInteger(rect.x), NSUInteger(rect.y), NSUInteger(rect.width), NSUInteger(rect.height))
                      mipmapLevel:0 withBytes:first bytesPerRow:NSUInteger(frame.stride)];
        }
        @autoreleasepool {
            // Nil when every drawable is still queued (an occluded window):
            // the texture keeps the frame, and the next present shows it.
            id<CAMetalDrawable> drawable = [layer_ nextDrawable];
            if (!drawable) return true;
            id<MTLCommandBuffer> commands = [queue_ commandBuffer];
            id<MTLBlitCommandEncoder> blit = [commands blitCommandEncoder];
            const auto target = drawable.texture;
            const NSUInteger w = std::min<NSUInteger>(target.width, NSUInteger(width_));
            const NSUInteger h = std::min<NSUInteger>(target.height, NSUInteger(height_));
            [blit copyFromTexture:frame_ sourceSlice:0 sourceLevel:0 sourceOrigin:MTLOriginMake(0, 0, 0) sourceSize:MTLSizeMake(w, h, 1)
                        toTexture:target destinationSlice:0 destinationLevel:0 destinationOrigin:MTLOriginMake(0, 0, 0)];
            [blit endEncoding];
            [commands presentDrawable:drawable];
            [commands commit];
            if (commands.status == MTLCommandBufferStatusError) return fail();
        }
        return true;
    }

    bool readBack(std::vector<std::uint32_t>& pixels, int& width, int& height) override {
        if (failed_) return false;
        width = width_;
        height = height_;
        pixels.resize(std::size_t(width_) * std::size_t(height_));
        // The frame texture is written by the CPU (replaceRegion), so its CPU
        // copy is current without a GPU synchronization.
        [frame_ getBytes:pixels.data() bytesPerRow:NSUInteger(width_) * 4 fromRegion:MTLRegionMake2D(0, 0, NSUInteger(width_), NSUInteger(height_)) mipmapLevel:0];
        return true;
    }

private:
    bool allocate(int width, int height) {
        if (width < 1 || height < 1 || width > 16384 || height > 16384) return false;
        auto* description = [MTLTextureDescriptor texture2DDescriptorWithPixelFormat:MTLPixelFormatBGRA8Unorm
                                                                               width:NSUInteger(width) height:NSUInteger(height) mipmapped:NO];
        // Managed storage keeps a CPU copy for replaceRegion on every Mac.
        description.storageMode = MTLStorageModeManaged;
        description.usage = MTLTextureUsageShaderRead;
        frame_ = [device_ newTextureWithDescriptor:description];
        if (!frame_) return false;
        width_ = width;
        height_ = height;
        layer_.drawableSize = CGSizeMake(width, height);
        return true;
    }

    bool fail() {
        failed_ = true;
        return false;
    }

    id<MTLDevice> device_ = nil;
    id<MTLCommandQueue> queue_ = nil;
    CAMetalLayer* layer_ = nil;
    CALayer* host_ = nil;
    id<MTLTexture> frame_ = nil;
    int width_{}, height_{};
    bool failed_{};
    std::string name_ = "Metal";
};

} // namespace

std::unique_ptr<MetalPresenter> createMetalPresenter(void* layerHost, int width, int height, std::string& failure) {
    auto* host = (__bridge CALayer*)layerHost;
    if (!host) { failure = "the editor view has no layer"; return nullptr; }
    auto presenter = std::make_unique<Metal>();
    if (!presenter->create(host, width, height, failure)) {
        if (failure.empty()) failure = "Metal initialization failed";
        return nullptr;
    }
    return presenter;
}

} // namespace cell::ui::detail
