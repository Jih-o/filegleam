#include "glass_window.hpp"

#include <d3d11.h>
#include <d2d1effects.h>
#include <dwmapi.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.Effects.h>
#include <winrt/Windows.System.h>
#include <winrt/Windows.UI.Composition.Desktop.h>
#include <DispatcherQueue.h>
#include <windows.graphics.effects.interop.h>
#include <windows.ui.composition.interop.h>

namespace palette {
namespace {

namespace composition = winrt::Windows::UI::Composition;
namespace effects = winrt::Windows::Graphics::Effects;
namespace dx = winrt::Windows::Graphics::DirectX;
namespace effect_abi = ABI::Windows::Graphics::Effects;
namespace comp_abi = ABI::Windows::UI::Composition;
using winrt::check_hresult;

// Use a live compositor backdrop so the blur does not need a screen capture.
struct BackdropBlur : winrt::implements<BackdropBlur, effects::IGraphicsEffect,
    effects::IGraphicsEffectSource, effect_abi::IGraphicsEffectD2D1Interop> {
    explicit BackdropBlur(effects::IGraphicsEffectSource const& input) : source(input) {}
    winrt::hstring Name() const { return name; }
    void Name(winrt::hstring const& value) { name = value; }
    HRESULT __stdcall GetEffectId(GUID* id) noexcept final { *id = CLSID_D2D1GaussianBlur; return S_OK; }
    HRESULT __stdcall GetNamedPropertyMapping(LPCWSTR, UINT*, effect_abi::GRAPHICS_EFFECT_PROPERTY_MAPPING*) noexcept final {
        return E_INVALIDARG;
    }
    HRESULT __stdcall GetPropertyCount(UINT* count) noexcept final { *count = 3; return S_OK; }
    HRESULT __stdcall GetProperty(UINT i, ABI::Windows::Foundation::IPropertyValue** value) noexcept final {
        using winrt::Windows::Foundation::PropertyValue;
        *value = nullptr;
        try {
            winrt::Windows::Foundation::IInspectable property{nullptr};
            switch (i) {
            case D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION: property = PropertyValue::CreateSingle(16.f); break;
            case D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION: property = PropertyValue::CreateUInt32(D2D1_GAUSSIANBLUR_OPTIMIZATION_BALANCED); break;
            case D2D1_GAUSSIANBLUR_PROP_BORDER_MODE: property = PropertyValue::CreateUInt32(D2D1_BORDER_MODE_HARD); break;
            default: return E_INVALIDARG;
            }
            *value = property.as<ABI::Windows::Foundation::IPropertyValue>().detach();
            return S_OK;
        } catch (...) { return winrt::to_hresult(); }
    }
    HRESULT __stdcall GetSourceCount(UINT* count) noexcept final { *count = 1; return S_OK; }
    HRESULT __stdcall GetSource(UINT i, effect_abi::IGraphicsEffectSource** value) noexcept final {
        *value = nullptr;
        if (i != 0) return E_INVALIDARG;
        winrt::copy_to_abi(source, *reinterpret_cast<void**>(value));
        return S_OK;
    }
    effects::IGraphicsEffectSource source;
    winrt::hstring name{L"Blur"};
};

} // namespace

struct GlassWindow::Impl {
    winrt::Windows::System::DispatcherQueueController queue{nullptr};
    composition::Compositor compositor{nullptr};
    composition::Desktop::DesktopWindowTarget target{nullptr};
    composition::ContainerVisual panel{nullptr};
    composition::CompositionRoundedRectangleGeometry shape{nullptr};
    composition::SpriteVisual glass{nullptr};
    composition::SpriteVisual content{nullptr};
    composition::CompositionSurfaceBrush image{nullptr};
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    composition::CompositionGraphicsDevice graphics{nullptr};
    composition::CompositionDrawingSurface surface{nullptr};
    SIZE size{};
    float radius = 0;

    void attach(HWND hwnd) {
        if (!winrt::Windows::System::DispatcherQueue::GetForCurrentThread()) {
            DispatcherQueueOptions options{sizeof(options), DQTYPE_THREAD_CURRENT, DQTAT_COM_STA};
            check_hresult(CreateDispatcherQueueController(options,
                reinterpret_cast<ABI::Windows::System::IDispatcherQueueController**>(winrt::put_abi(queue))));
        }
        compositor = composition::Compositor();
        auto interop = compositor.as<comp_abi::Desktop::ICompositorDesktopInterop>();
        check_hresult(interop->CreateDesktopWindowTarget(hwnd, TRUE,
            reinterpret_cast<comp_abi::Desktop::IDesktopWindowTarget**>(winrt::put_abi(target))));
        panel = compositor.CreateContainerVisual();
        shape = compositor.CreateRoundedRectangleGeometry();
        panel.Clip(compositor.CreateGeometricClip(shape));
        target.Root(panel);

        const BOOL enable = TRUE;
        if (SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_USE_HOSTBACKDROPBRUSH, &enable, sizeof(enable)))) {
            const composition::CompositionEffectSourceParameter input(L"Desktop");
            auto material = compositor.CreateEffectFactory(winrt::make<BackdropBlur>(input)).CreateBrush();
            material.SetSourceParameter(L"Desktop", compositor.CreateHostBackdropBrush());
            glass = compositor.CreateSpriteVisual();
            glass.Brush(material);
            panel.Children().InsertAtBottom(glass);
        }

        HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
            nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put());
        if (FAILED(hr)) {
            check_hresult(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
                nullptr, 0, D3D11_SDK_VERSION, device.put(), nullptr, context.put()));
        }
        check_hresult(compositor.as<comp_abi::ICompositorInterop>()->CreateGraphicsDevice(device.get(),
            reinterpret_cast<comp_abi::ICompositionGraphicsDevice**>(winrt::put_abi(graphics))));
        image = compositor.CreateSurfaceBrush();
        image.Stretch(composition::CompositionStretch::None);
        content = compositor.CreateSpriteVisual();
        content.Brush(image);
        panel.Children().InsertAtTop(content);
    }

    void present(const std::uint32_t* pixels, SIZE next, float height, float next_radius, float scale, float opacity, bool blur) {
        if (next.cx != size.cx || next.cy != size.cy) {
            const float w = static_cast<float>(next.cx), h = static_cast<float>(next.cy);
            surface = graphics.CreateDrawingSurface({w, h}, dx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                dx::DirectXAlphaMode::Premultiplied);
            image.Surface(surface);
            content.Size({w, h});
            size = next;
        }
        const winrt::Windows::Foundation::Numerics::float2 viewport{static_cast<float>(next.cx), height};
        panel.Size(viewport);
        shape.Size(viewport);
        if (glass) glass.Size(viewport);
        panel.Scale({scale, scale, 1.f});
        panel.Opacity(opacity);
        if (radius != next_radius) { shape.CornerRadius({next_radius, next_radius}); radius = next_radius; }
        if (glass) glass.IsVisible(blur);
        auto drawing = surface.as<comp_abi::ICompositionDrawingSurfaceInterop>();
        POINT offset{};
        winrt::com_ptr<IDXGISurface> atlas;
        check_hresult(drawing->BeginDraw(nullptr, __uuidof(IDXGISurface), atlas.put_void(), &offset));
        auto texture = atlas.try_as<ID3D11Texture2D>();
        if (texture) {
            D3D11_BOX box{static_cast<UINT>(offset.x), static_cast<UINT>(offset.y), 0,
                static_cast<UINT>(offset.x + size.cx), static_cast<UINT>(offset.y + size.cy), 1};
            context->UpdateSubresource(texture.get(), 0, &box, pixels, size.cx * sizeof(*pixels), 0);
        }
        check_hresult(drawing->EndDraw());
        if (!texture) winrt::throw_hresult(E_NOINTERFACE);
        check_hresult(device->GetDeviceRemovedReason());
    }
};

GlassWindow::GlassWindow() = default;
GlassWindow::~GlassWindow() = default;

bool GlassWindow::attach(HWND window) {
    try {
        if (!impl_) impl_ = std::make_unique<Impl>();
        impl_->attach(window);
        return true;
    } catch (...) {
        impl_.reset();
        return false;
    }
}

bool GlassWindow::has_blur() const { return impl_ && impl_->glass; }

bool GlassWindow::present(const std::uint32_t* pixels, SIZE canvas, float height, float radius, float scale, float opacity, bool blur) {
    if (!impl_) return false;
    try {
        impl_->present(pixels, canvas, height, radius, scale, opacity, blur);
        return true;
    } catch (...) {
        impl_.reset();
        return false;
    }
}

} // namespace palette
