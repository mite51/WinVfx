#include "capture/D3DContext.h"

#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <thread>

namespace winvfx {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgd3d = winrt::Windows::Graphics::DirectX::Direct3D11;
namespace wcap = winrt::Windows::Security::Authorization::AppCapabilityAccess;

bool D3DContext::Init() {
    // Request borderless capture access on an MTA helper thread so STA callers never assert
    std::thread([this] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(
                wgc::GraphicsCaptureAccessKind::Borderless).get();
            borderlessAllowed_ = (status == wcap::AppCapabilityAccessStatus::Allowed);
        } catch (...) {
            borderlessAllowed_ = false;
        }
        winrt::uninit_apartment();
    }).join();

    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
    D3D_FEATURE_LEVEL obtained{};

    HRESULT hr = D3D11CreateDevice(
        nullptr,
        D3D_DRIVER_TYPE_HARDWARE,
        nullptr,
        flags,
        levels,
        _countof(levels),
        D3D11_SDK_VERSION,
        device_.put(),
        &obtained,
        context_.put());
    if (FAILED(hr)) {
        hr = D3D11CreateDevice(
            nullptr,
            D3D_DRIVER_TYPE_WARP,
            nullptr,
            flags,
            levels,
            _countof(levels),
            D3D11_SDK_VERSION,
            device_.put(),
            &obtained,
            context_.put());
    }
    if (FAILED(hr)) return false;

    winrt::com_ptr<ID3D11Multithread> mt;
    if (SUCCEEDED(device_->QueryInterface(IID_PPV_ARGS(mt.put())))) {
        mt->SetMultithreadProtected(TRUE);
    }

    dxgiDevice_ = device_.as<IDXGIDevice>();
    winrt::com_ptr<IDXGIAdapter> adapter;
    if (FAILED(dxgiDevice_->GetAdapter(adapter.put()))) return false;
    if (FAILED(adapter->GetParent(IID_PPV_ARGS(dxgiFactory_.put())))) return false;

    winrt::com_ptr<::IInspectable> inspectable;
    if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice_.get(), inspectable.put()))) {
        return false;
    }
    winrtDevice_ = inspectable.as<wgd3d::IDirect3DDevice>();
    return true;
}

} // namespace winvfx
