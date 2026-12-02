#pragma once

#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <winrt/base.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>

namespace winvfx {

class D3DContext {
public:
    bool Init();

    ID3D11Device* Device() const { return device_.get(); }
    ID3D11DeviceContext* Context() const { return context_.get(); }
    IDXGIDevice* DxgiDevice() const { return dxgiDevice_.get(); }
    IDXGIFactory2* DxgiFactory() const { return dxgiFactory_.get(); }
    const winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice& WinrtDevice() const { return winrtDevice_; }
    bool BorderlessAllowed() const { return borderlessAllowed_; }

private:
    winrt::com_ptr<ID3D11Device> device_;
    winrt::com_ptr<ID3D11DeviceContext> context_;
    winrt::com_ptr<IDXGIDevice> dxgiDevice_;
    winrt::com_ptr<IDXGIFactory2> dxgiFactory_;
    winrt::Windows::Graphics::DirectX::Direct3D11::IDirect3DDevice winrtDevice_{ nullptr };
    bool borderlessAllowed_ = false;
};

} // namespace winvfx
