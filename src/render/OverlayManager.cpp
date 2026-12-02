#include "render/OverlayManager.h"

namespace winvfx {

namespace {
constexpr wchar_t kOverlayClassName[] = L"WinVfxOverlayClass";

LRESULT CALLBACK OverlayWndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

OverlayManager::OverlayManager(D3DContext& d3d) : d3d_(d3d) {}

OverlayManager::~OverlayManager() {
    Shutdown();
}

bool OverlayManager::Init() {
    if (!classRegistered_) {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = OverlayWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = kOverlayClassName;
        if (RegisterClassExW(&wc) || GetLastError() == ERROR_CLASS_ALREADY_EXISTS) {
            classRegistered_ = true;
        } else {
            return false;
        }
    }

    if (FAILED(DCompositionCreateDevice(d3d_.DxgiDevice(), IID_PPV_ARGS(dcompDevice_.put())))) {
        return false;
    }

    return RebuildMonitors();
}

bool OverlayManager::RebuildMonitors() {
    // Destroy existing monitor overlays first
    for (auto& ov : overlays_) {
        if (ov->hwnd) {
            DestroyWindow(ov->hwnd);
            ov->hwnd = nullptr;
        }
    }
    overlays_.clear();

    struct MonInfo {
        HMONITOR mon;
        RECT bounds;
    };
    std::vector<MonInfo> monitors;

    EnumDisplayMonitors(nullptr, nullptr,
        [](HMONITOR hMon, HDC, LPRECT, LPARAM lp) -> BOOL {
            auto* list = reinterpret_cast<std::vector<MonInfo>*>(lp);
            MONITORINFO mi{ sizeof(mi) };
            if (GetMonitorInfoW(hMon, &mi)) {
                list->push_back({ hMon, mi.rcMonitor });
            }
            return TRUE;
        }, reinterpret_cast<LPARAM>(&monitors));

    for (const auto& m : monitors) {
        CreateOverlayForMonitor(m.mon, m.bounds);
    }

    CommitAll();
    return !overlays_.empty();
}

bool OverlayManager::CreateOverlayForMonitor(HMONITOR mon, const RECT& bounds) {
    uint32_t w = static_cast<uint32_t>(bounds.right - bounds.left);
    uint32_t h = static_cast<uint32_t>(bounds.bottom - bounds.top);
    if (w == 0 || h == 0) return false;

    auto ov = std::make_unique<MonitorOverlay>();
    ov->monitor = mon;
    ov->bounds = bounds;
    ov->width = w;
    ov->height = h;

    DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_LAYERED |
                    WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
    ov->hwnd = CreateWindowExW(
        exStyle,
        kOverlayClassName,
        L"WinVfx Overlay",
        WS_POPUP,
        bounds.left, bounds.top,
        static_cast<int>(w), static_cast<int>(h),
        nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    if (!ov->hwnd) return false;

    // Never allow WGC to recursively capture our own overlay (unless disabled for visual diagnostics)
    if (excludeFromCapture_) {
        SetWindowDisplayAffinity(ov->hwnd, WDA_EXCLUDEFROMCAPTURE);
    }

    DXGI_SWAP_CHAIN_DESC1 scDesc{};
    scDesc.Width = w;
    scDesc.Height = h;
    scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    scDesc.SampleDesc.Count = 1;
    scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    scDesc.BufferCount = 2;
    scDesc.Scaling = DXGI_SCALING_STRETCH;
    scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

    if (FAILED(d3d_.DxgiFactory()->CreateSwapChainForComposition(
            d3d_.Device(), &scDesc, nullptr, ov->swapChain.put()))) {
        DestroyWindow(ov->hwnd);
        return false;
    }

    if (FAILED(dcompDevice_->CreateTargetForHwnd(ov->hwnd, TRUE, ov->dcompTarget.put())) ||
        FAILED(dcompDevice_->CreateVisual(ov->dcompVisual.put())) ||
        FAILED(ov->dcompVisual->SetContent(ov->swapChain.get())) ||
        FAILED(ov->dcompTarget->SetRoot(ov->dcompVisual.get()))) {
        DestroyWindow(ov->hwnd);
        return false;
    }

    winrt::com_ptr<ID3D11Texture2D> backBuf;
    if (FAILED(ov->swapChain->GetBuffer(0, IID_PPV_ARGS(backBuf.put()))) ||
        FAILED(d3d_.Device()->CreateRenderTargetView(backBuf.get(), nullptr, ov->rtv.put()))) {
        DestroyWindow(ov->hwnd);
        return false;
    }

    // Hardware depth buffer for crisp 3D Voxel Teleport cube occlusion
    D3D11_TEXTURE2D_DESC depthDesc{};
    depthDesc.Width = w;
    depthDesc.Height = h;
    depthDesc.MipLevels = 1;
    depthDesc.ArraySize = 1;
    depthDesc.Format = DXGI_FORMAT_D24_UNORM_S8_UINT;
    depthDesc.SampleDesc.Count = 1;
    depthDesc.Usage = D3D11_USAGE_DEFAULT;
    depthDesc.BindFlags = D3D11_BIND_DEPTH_STENCIL;
    if (FAILED(d3d_.Device()->CreateTexture2D(&depthDesc, nullptr, ov->depthTex.put())) ||
        FAILED(d3d_.Device()->CreateDepthStencilView(ov->depthTex.get(), nullptr, ov->dsv.put()))) {
        DestroyWindow(ov->hwnd);
        return false;
    }

    ShowWindow(ov->hwnd, SW_SHOWNOACTIVATE);

    // Initial transparent clear
    const float clear[4] = { 0.f, 0.f, 0.f, 0.f };
    ID3D11RenderTargetView* rtv = ov->rtv.get();
    d3d_.Context()->OMSetRenderTargets(1, &rtv, ov->dsv.get());
    d3d_.Context()->ClearRenderTargetView(rtv, clear);
    d3d_.Context()->ClearDepthStencilView(ov->dsv.get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
    ov->swapChain->Present(0, 0);

    overlays_.push_back(std::move(ov));
    return true;
}

void OverlayManager::EnsureTopmost(MonitorOverlay& ov) {
    if (ov.hwnd && IsWindow(ov.hwnd)) {
        SetWindowPos(ov.hwnd, HWND_TOPMOST, 0, 0, 0, 0,
                     SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOREDRAW);
    }
}

void OverlayManager::CommitAll() {
    if (dcompDevice_) {
        dcompDevice_->Commit();
    }
}

void OverlayManager::FlushGpuAndWaitCommit() {
    if (d3d_.Context()) {
        d3d_.Context()->Flush();
    }
    if (dcompDevice_) {
        dcompDevice_->Commit();
        winrt::com_ptr<IDCompositionDevice3> dev3;
        if (SUCCEEDED(dcompDevice_->QueryInterface(IID_PPV_ARGS(dev3.put()))) && dev3) {
            dev3->WaitForCommitCompletion();
        }
    }
}

void OverlayManager::ClearAllDirty() {
    bool anyCleared = false;
    const float clear[4] = { 0.f, 0.f, 0.f, 0.f };
    for (auto& ov : overlays_) {
        if (!ov->dirty) continue;
        ID3D11RenderTargetView* rtv = ov->rtv.get();
        d3d_.Context()->OMSetRenderTargets(1, &rtv, ov->dsv.get());
        d3d_.Context()->ClearRenderTargetView(rtv, clear);
        d3d_.Context()->ClearDepthStencilView(ov->dsv.get(), D3D11_CLEAR_DEPTH, 1.0f, 0);
        ov->swapChain->Present(0, 0);
        ov->dirty = false;
        anyCleared = true;
    }
    if (anyCleared) {
        CommitAll();
    }
}

void OverlayManager::Shutdown() {
    ClearAllDirty();
    for (auto& ov : overlays_) {
        if (ov->hwnd) {
            DestroyWindow(ov->hwnd);
            ov->hwnd = nullptr;
        }
    }
    overlays_.clear();
    dcompDevice_ = nullptr;
}

} // namespace winvfx
