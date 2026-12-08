// Original Cell Framework implementation; see LICENSE.
// Direct3D 11 presentation for Windows editors. Canvas still rasterizes with
// Blend2D. The frame lives in a GPU texture; only dirty rectangles are
// uploaded, then the texture is copied into the swap chain's back buffer and
// presented without waiting for vertical sync, so the host's GUI thread
// (shared with other plug-ins) never blocks on the display.
#include "presenter_d3d11.hpp"
#include <d3d11.h>
#include <dxgi1_2.h>
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <iterator>
#include <vector>

namespace cell::ui::detail {
namespace {

// Minimal owning COM pointer; keeps this file free of WRL/ATL.
template <class T> class Com {
public:
    Com() = default;
    Com(const Com&) = delete;
    Com& operator=(const Com&) = delete;
    ~Com() { reset(); }
    T* get() const noexcept { return pointer_; }
    T* operator->() const noexcept { return pointer_; }
    explicit operator bool() const noexcept { return pointer_ != nullptr; }
    T** put() noexcept { reset(); return &pointer_; }
    void reset() noexcept { if (pointer_) { pointer_->Release(); pointer_ = nullptr; } }
private:
    T* pointer_{};
};

std::string hresult(const char* what, HRESULT value) {
    char text[96];
    std::snprintf(text, sizeof text, "%s failed (HRESULT 0x%08lx)", what, static_cast<unsigned long>(value));
    return text;
}

class D3D11Presenter final : public Presenter {
public:
    explicit D3D11Presenter(HWND window) : window_(window) {}

    bool create(int width, int height, std::string& failure) {
        // d3d11.dll is part of every supported Windows version; loading it at
        // runtime keeps it out of the import table of every plug-in.
        library_ = LoadLibraryW(L"d3d11.dll");
        if (!library_) { failure = "d3d11.dll is not available"; return false; }
        const auto create = reinterpret_cast<PFN_D3D11_CREATE_DEVICE>(reinterpret_cast<void*>(GetProcAddress(library_, "D3D11CreateDevice")));
        if (!create) { failure = "D3D11CreateDevice is missing"; return false; }
        const D3D_FEATURE_LEVEL levels[]{D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0};
        // BGRA support matches the surface's memory layout; no conversion.
        HRESULT result = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                                levels, UINT(std::size(levels)), D3D11_SDK_VERSION, device_.put(), nullptr, context_.put());
        if (FAILED(result)) { failure = hresult("D3D11CreateDevice (hardware)", result); return false; }

        Com<IDXGIDevice1> dxgiDevice;
        Com<IDXGIAdapter> adapter;
        Com<IDXGIFactory2> factory;
        if (FAILED(result = device_->QueryInterface(__uuidof(IDXGIDevice1), reinterpret_cast<void**>(dxgiDevice.put()))) ||
            FAILED(result = dxgiDevice->GetAdapter(adapter.put())) ||
            FAILED(result = adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(factory.put())))) {
            failure = hresult("DXGI 1.2 factory lookup", result);
            return false;
        }
        // One queued frame: presents never pile up behind a busy compositor.
        dxgiDevice->SetMaximumFrameLatency(1);
        DXGI_ADAPTER_DESC adapterDescription{};
        if (SUCCEEDED(adapter->GetDesc(&adapterDescription))) {
            char narrow[256]{};
            WideCharToMultiByte(CP_UTF8, 0, adapterDescription.Description, -1, narrow, int(sizeof narrow) - 1, nullptr, nullptr);
            name_ = std::string("Direct3D 11 (") + narrow + ")";
        }

        DXGI_SWAP_CHAIN_DESC1 description{};
        description.Width = UINT(width);
        description.Height = UINT(height);
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        description.BufferCount = 2;
        description.Scaling = DXGI_SCALING_NONE;
        description.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
        // Flip-discard needs Windows 10; flip-sequential covers Windows 8/8.1.
        description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
        result = factory->CreateSwapChainForHwnd(device_.get(), window_, &description, nullptr, nullptr, swapChain_.put());
        if (FAILED(result)) {
            description.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
            result = factory->CreateSwapChainForHwnd(device_.get(), window_, &description, nullptr, nullptr, swapChain_.put());
        }
        if (FAILED(result)) { failure = hresult("CreateSwapChainForHwnd", result); return false; }
        // The host owns full-screen behaviour; never let DXGI take Alt+Enter.
        factory->MakeWindowAssociation(window_, DXGI_MWA_NO_ALT_ENTER | DXGI_MWA_NO_WINDOW_CHANGES);
        if (!allocate(width, height, false)) { failure = "frame texture allocation failed"; return false; }
        return true;
    }

    ~D3D11Presenter() override {
        if (context_) context_->ClearState();
        frame_.reset();
        swapChain_.reset();
        context_.reset();
        device_.reset();
        // d3d11.dll stays loaded: drivers keep process-wide state in it.
    }

    const char* name() const noexcept override { return name_.c_str(); }
    bool gpu() const noexcept override { return true; }

    bool resize(int width, int height) override {
        if (failed_) return false;
        return allocate(width, height, true) || fail();
    }

    bool present(const FrameView& frame, std::span<const PixelRect> dirty) override {
        if (failed_ || frame.width != width_ || frame.height != height_ || frame.stride <= 0 || frame.stride % 4) return false;
        for (const auto& requested : dirty) {
            const auto rect = intersect(requested, {0, 0, frame.width, frame.height});
            if (rect.empty()) continue;
            const D3D11_BOX box{UINT(rect.x), UINT(rect.y), 0, UINT(rect.right()), UINT(rect.bottom()), 1};
            const auto* first = static_cast<const std::byte*>(frame.pixels) + std::size_t(rect.y) * std::size_t(frame.stride) + std::size_t(rect.x) * 4;
            context_->UpdateSubresource(frame_.get(), 0, &box, first, UINT(frame.stride), 0);
        }
        Com<ID3D11Texture2D> back;
        HRESULT result = swapChain_->GetBuffer(0, __uuidof(ID3D11Texture2D), reinterpret_cast<void**>(back.put()));
        if (FAILED(result)) return fail();
        // Flip-model back buffers are undefined after each present, so the
        // whole frame is copied every time. That copy stays on the GPU.
        context_->CopyResource(back.get(), frame_.get());
        back.reset();
        result = swapChain_->Present(0, 0);
        // Occluded windows are normal (minimized hosts); anything else, such
        // as DXGI_ERROR_DEVICE_REMOVED, ends GPU presentation for this window.
        if (FAILED(result) && result != DXGI_STATUS_OCCLUDED) return fail();
        return true;
    }

    bool readBack(std::vector<std::uint32_t>& pixels, int& width, int& height) override {
        if (failed_) return false;
        D3D11_TEXTURE2D_DESC description{};
        frame_->GetDesc(&description);
        description.Usage = D3D11_USAGE_STAGING;
        description.BindFlags = 0;
        description.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        Com<ID3D11Texture2D> staging;
        if (FAILED(device_->CreateTexture2D(&description, nullptr, staging.put()))) return false;
        context_->CopyResource(staging.get(), frame_.get());
        D3D11_MAPPED_SUBRESOURCE mapped{};
        if (FAILED(context_->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return false;
        width = width_;
        height = height_;
        pixels.resize(std::size_t(width_) * std::size_t(height_));
        for (int y = 0; y < height_; ++y)
            std::memcpy(pixels.data() + std::size_t(y) * std::size_t(width_), static_cast<const std::byte*>(mapped.pData) + std::size_t(y) * mapped.RowPitch, std::size_t(width_) * 4);
        context_->Unmap(staging.get(), 0);
        return true;
    }

private:
    bool allocate(int width, int height, bool resizeBuffers) {
        if (width < 1 || height < 1 || width > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION || height > D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION) return false;
        frame_.reset();
        if (resizeBuffers) {
            // No back-buffer references are held between presents.
            context_->ClearState();
            if (FAILED(swapChain_->ResizeBuffers(0, UINT(width), UINT(height), DXGI_FORMAT_UNKNOWN, 0))) return false;
        }
        D3D11_TEXTURE2D_DESC description{};
        description.Width = UINT(width);
        description.Height = UINT(height);
        description.MipLevels = 1;
        description.ArraySize = 1;
        description.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        description.SampleDesc.Count = 1;
        description.Usage = D3D11_USAGE_DEFAULT;
        if (FAILED(device_->CreateTexture2D(&description, nullptr, frame_.put()))) return false;
        width_ = width;
        height_ = height;
        return true;
    }

    bool fail() {
        failed_ = true;
        return false;
    }

    HWND window_;
    HMODULE library_{};
    Com<ID3D11Device> device_;
    Com<ID3D11DeviceContext> context_;
    Com<IDXGISwapChain1> swapChain_;
    Com<ID3D11Texture2D> frame_;
    int width_{}, height_{};
    bool failed_{};
    std::string name_ = "Direct3D 11";
};

} // namespace

std::unique_ptr<Presenter> createD3D11Presenter(HWND window, int width, int height, std::string& failure) {
    auto presenter = std::make_unique<D3D11Presenter>(window);
    if (!presenter->create(width, height, failure)) {
        if (failure.empty()) failure = "Direct3D 11 initialization failed";
        return nullptr;
    }
    return presenter;
}

} // namespace cell::ui::detail
