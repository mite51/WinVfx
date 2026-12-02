#pragma once

#include "capture/D3DContext.h"
#include "common/Types.h"

#include <windows.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <winrt/base.h>
#include <memory>
#include <vector>

namespace winvfx {

struct MonitorOverlay {
    HMONITOR monitor = nullptr;
    HWND hwnd = nullptr;
    RECT bounds{};
    uint32_t width = 0;
    uint32_t height = 0;
    bool dirty = false; // true if non-empty pixels were drawn on the previous frame

    winrt::com_ptr<IDXGISwapChain1> swapChain;
    winrt::com_ptr<IDCompositionTarget> dcompTarget;
    winrt::com_ptr<IDCompositionVisual> dcompVisual;
    winrt::com_ptr<ID3D11RenderTargetView> rtv;
    winrt::com_ptr<ID3D11Texture2D> depthTex;
    winrt::com_ptr<ID3D11DepthStencilView> dsv;

    RectF BoundsF() const { return RectF::FromRECT(bounds); }
};

class OverlayManager {
public:
    explicit OverlayManager(D3DContext& d3d);
    ~OverlayManager();

    bool Init();
    bool RebuildMonitors();
    void Shutdown();
    void SetExcludeFromCapture(bool exclude) { excludeFromCapture_ = exclude; }

    std::vector<std::unique_ptr<MonitorOverlay>>& Overlays() { return overlays_; }
    void EnsureTopmost(MonitorOverlay& ov);
    void CommitAll();
    void FlushGpuAndWaitCommit();

    // Clear all dirty overlays to full transparency immediately
    void ClearAllDirty();

private:
    bool CreateOverlayForMonitor(HMONITOR mon, const RECT& bounds);

    D3DContext& d3d_;
    winrt::com_ptr<IDCompositionDevice> dcompDevice_;
    std::vector<std::unique_ptr<MonitorOverlay>> overlays_;
    bool classRegistered_ = false;
    bool excludeFromCapture_ = true;
};

} // namespace winvfx
