#include <windows.h>
#include <dwmapi.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <dcomp.h>
#include <d3dcompiler.h>
#include <uiautomation.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>

#include <Windows.Graphics.Capture.Interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <filesystem>
#include <iostream>
#include <mutex>
#include <optional>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgd3d = winrt::Windows::Graphics::DirectX::Direct3D11;
namespace wcap = winrt::Windows::Security::Authorization::AppCapabilityAccess;

namespace {

struct HrCheck {
    static bool Ok(HRESULT hr, const char* what) {
        if (FAILED(hr)) {
            std::printf("[FAIL] %s (HRESULT=0x%08X)\n", what, static_cast<unsigned>(hr));
            return false;
        }
        return true;
    }
};

struct MaskRecord {
    HWND hwnd = nullptr;
    LONG_PTR originalExStyle = 0;
    BYTE originalAlpha = 255;
    COLORREF originalKey = 0;
    DWORD originalFlags = 0;
    bool hadLayeredAttrs = false;
    bool active = false;
};

// Safe RAII window masker that ALWAYS restores original style/alpha on destruction
class ScopedWindowMasker {
public:
    ScopedWindowMasker() = default;
    ~ScopedWindowMasker() { Restore(); }

    ScopedWindowMasker(const ScopedWindowMasker&) = delete;
    ScopedWindowMasker& operator=(const ScopedWindowMasker&) = delete;

    bool Mask(HWND hwnd, BYTE alpha) {
        if (!IsWindow(hwnd)) return false;
        if (!rec_.active) {
            rec_.hwnd = hwnd;
            rec_.originalExStyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
            if (rec_.originalExStyle & WS_EX_LAYERED) {
                rec_.hadLayeredAttrs = GetLayeredWindowAttributes(
                    hwnd, &rec_.originalKey, &rec_.originalAlpha, &rec_.originalFlags) != 0;
            }
            if (!(rec_.originalExStyle & WS_EX_LAYERED)) {
                SetLastError(0);
                LONG_PTR prev = SetWindowLongPtrW(hwnd, GWL_EXSTYLE, rec_.originalExStyle | WS_EX_LAYERED);
                if (prev == 0 && GetLastError() != 0) {
                    std::printf("[WARN] SetWindowLongPtrW(WS_EX_LAYERED) failed, GetLastError=%lu\n", GetLastError());
                    return false;
                }
            }
            rec_.active = true;
        }
        if (!SetLayeredWindowAttributes(hwnd, 0, alpha, LWA_ALPHA)) {
            std::printf("[WARN] SetLayeredWindowAttributes(alpha=%u) failed, GetLastError=%lu\n", alpha, GetLastError());
            return false;
        }
        return true;
    }

    bool Restore() {
        if (!rec_.active) return true;
        rec_.active = false;
        if (!IsWindow(rec_.hwnd)) return true;

        if (rec_.originalExStyle & WS_EX_LAYERED) {
            if (rec_.hadLayeredAttrs) {
                SetLayeredWindowAttributes(rec_.hwnd, rec_.originalKey, rec_.originalAlpha, rec_.originalFlags);
            } else {
                SetLayeredWindowAttributes(rec_.hwnd, 0, 255, LWA_ALPHA);
            }
        } else {
            // Restore full alpha first, then remove WS_EX_LAYERED cleanly
            SetLayeredWindowAttributes(rec_.hwnd, 0, 255, LWA_ALPHA);
            SetWindowLongPtrW(rec_.hwnd, GWL_EXSTYLE, rec_.originalExStyle);
        }
        RedrawWindow(rec_.hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_UPDATENOW);
        return true;
    }

private:
    MaskRecord rec_{};
};

struct D3DContext {
    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    winrt::com_ptr<IDXGIDevice> dxgiDevice;
    winrt::com_ptr<IDXGIFactory2> dxgiFactory;
    wgd3d::IDirect3DDevice winrtDevice{ nullptr };

    bool Init() {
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
            device.put(),
            &obtained,
            context.put());
        if (!HrCheck::Ok(hr, "D3D11CreateDevice")) return false;

        // Enable multithread protection since WGC FreeThreaded callback touches D3D11
        winrt::com_ptr<ID3D11Multithread> mt;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(mt.put())))) {
            mt->SetMultithreadProtected(TRUE);
        }

        dxgiDevice = device.as<IDXGIDevice>();
        winrt::com_ptr<IDXGIAdapter> adapter;
        if (!HrCheck::Ok(dxgiDevice->GetAdapter(adapter.put()), "IDXGIDevice::GetAdapter")) return false;
        if (!HrCheck::Ok(adapter->GetParent(IID_PPV_ARGS(dxgiFactory.put())), "IDXGIAdapter::GetParent(IDXGIFactory2)")) return false;

        winrt::com_ptr<::IInspectable> inspectable;
        if (!HrCheck::Ok(CreateDirect3D11DeviceFromDXGIDevice(dxgiDevice.get(), inspectable.put()),
                         "CreateDirect3D11DeviceFromDXGIDevice")) {
            return false;
        }
        winrtDevice = inspectable.as<wgd3d::IDirect3DDevice>();
        return true;
    }
};

struct CaptureResult {
    winrt::com_ptr<ID3D11Texture2D> texture;
    uint32_t width = 0;
    uint32_t height = 0;
    double latencyMs = 0.0;
    bool borderDisabled = false;
    bool cursorDisabled = false;
    bool minIntervalSet = false;
    bool secondarySet = false;
    int frameCount = 0;
};

struct WgcSessionWrapper {
    wgc::GraphicsCaptureItem item{ nullptr };
    wgc::Direct3D11CaptureFramePool framePool{ nullptr };
    wgc::GraphicsCaptureSession session{ nullptr };
    winrt::event_token frameToken{};

    std::mutex mtx;
    std::condition_variable cv;
    winrt::com_ptr<ID3D11Texture2D> latestCopy;
    uint32_t latestW = 0;
    uint32_t latestH = 0;
    int frameCount = 0;
    bool borderDisabled = false;
    bool cursorDisabled = false;
    bool minIntervalSet = false;
    bool secondarySet = false;

    bool Start(D3DContext& d3d, HWND targetHwnd, bool tryBorderless = true) {
        const char* stage = "CreateForWindow";
        try {
            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            HRESULT hr = interop->CreateForWindow(
                targetHwnd,
                winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
                winrt::put_abi(item));
            if (!HrCheck::Ok(hr, "IGraphicsCaptureItemInterop::CreateForWindow")) return false;

            auto size = item.Size();
            for (int retry = 0; retry < 10 && (size.Width <= 0 || size.Height <= 0); ++retry) {
                Sleep(50);
                size = item.Size();
            }
            if (size.Width <= 0 || size.Height <= 0) {
                RECT r{};
                GetWindowRect(targetHwnd, &r);
                std::printf("[WARN] GraphicsCaptureItem::Size() returned (%dx%d), GetWindowRect=(%ldx%ld), IsIconic=%d, IsWindowVisible=%d\n",
                            size.Width, size.Height, r.right - r.left, r.bottom - r.top,
                            IsIconic(targetHwnd), IsWindowVisible(targetHwnd));
                if ((r.right - r.left) > 0 && (r.bottom - r.top) > 0) {
                    size.Width = r.right - r.left;
                    size.Height = r.bottom - r.top;
                } else {
                    return false;
                }
            }

            stage = "CreateFreeThreaded";
            framePool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                d3d.winrtDevice,
                wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                2,
                size);

            stage = "CreateCaptureSession";
            session = framePool.CreateCaptureSession(item);

            try {
                session.IsCursorCaptureEnabled(false);
                cursorDisabled = !session.IsCursorCaptureEnabled();
            } catch (...) {
                cursorDisabled = false;
            }

            if (tryBorderless) {
                try {
                    session.IsBorderRequired(false);
                    borderDisabled = !session.IsBorderRequired();
                } catch (const winrt::hresult_error& e) {
                    std::printf("[INFO] IsBorderRequired(false) threw 0x%08X: %ls\n",
                                static_cast<unsigned>(e.code()), e.message().c_str());
                    borderDisabled = false;
                }
            }

            try {
                session.IncludeSecondaryWindows(true);
                secondarySet = session.IncludeSecondaryWindows();
            } catch (...) {
                secondarySet = false;
            }

            try {
                session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{ 16ms });
                minIntervalSet = true;
            } catch (...) {
                minIntervalSet = false;
            }

            stage = "FrameArrived";
            frameToken = framePool.FrameArrived([this, &d3d](wgc::Direct3D11CaptureFramePool const& sender,
                                                             winrt::Windows::Foundation::IInspectable const&) {
                auto frame = sender.TryGetNextFrame();
                if (!frame) return;

                auto surface = frame.Surface();
                auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                winrt::com_ptr<ID3D11Texture2D> srcTex;
                if (FAILED(access->GetInterface(IID_PPV_ARGS(srcTex.put())))) return;

                D3D11_TEXTURE2D_DESC desc{};
                srcTex->GetDesc(&desc);

                // GPU-only copy to our own SRV-bindable texture so snapshots persist after session close
                D3D11_TEXTURE2D_DESC copyDesc = desc;
                copyDesc.Usage = D3D11_USAGE_DEFAULT;
                copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
                copyDesc.CPUAccessFlags = 0;
                copyDesc.MiscFlags = 0;

                winrt::com_ptr<ID3D11Texture2D> dstTex;
                if (SUCCEEDED(d3d.device->CreateTexture2D(&copyDesc, nullptr, dstTex.put()))) {
                    d3d.context->CopyResource(dstTex.get(), srcTex.get());
                    std::lock_guard lock(mtx);
                    latestCopy = std::move(dstTex);
                    latestW = desc.Width;
                    latestH = desc.Height;
                    frameCount++;
                    cv.notify_all();
                }
            });

            stage = "StartCapture";
            session.StartCapture();
            return true;
        } catch (const winrt::hresult_error& e) {
            std::printf("[FAIL] WgcSessionWrapper::Start failed at [%s] with 0x%08X: %ls\n",
                        stage, static_cast<unsigned>(e.code()), e.message().c_str());
            return false;
        }
    }

    bool WaitForNewFrame(int previousCount, std::chrono::milliseconds timeout, CaptureResult& out) {
        auto t0 = std::chrono::steady_clock::now();
        std::unique_lock lock(mtx);
        bool got = cv.wait_for(lock, timeout, [&] { return frameCount > previousCount; });
        auto t1 = std::chrono::steady_clock::now();
        out.latencyMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        out.borderDisabled = borderDisabled;
        out.cursorDisabled = cursorDisabled;
        out.minIntervalSet = minIntervalSet;
        out.secondarySet = secondarySet;
        out.frameCount = frameCount;
        if (got && latestCopy) {
            out.texture = latestCopy;
            out.width = latestW;
            out.height = latestH;
            return true;
        }
        return false;
    }

    int CurrentFrameCount() {
        std::lock_guard lock(mtx);
        return frameCount;
    }

    void Stop() {
        if (framePool && frameToken) {
            framePool.FrameArrived(frameToken);
            frameToken = {};
        }
        if (session) {
            session.Close();
            session = nullptr;
        }
        if (framePool) {
            framePool.Close();
            framePool = nullptr;
        }
        item = nullptr;
    }

    ~WgcSessionWrapper() { Stop(); }
};

// Diagnostic helper (probe-only): count non-black pixels in a GPU texture
double ComputeNonBlackRatio(D3DContext& d3d, ID3D11Texture2D* tex) {
    if (!tex) return 0.0;
    D3D11_TEXTURE2D_DESC desc{};
    tex->GetDesc(&desc);
    desc.Usage = D3D11_USAGE_STAGING;
    desc.BindFlags = 0;
    desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    desc.MiscFlags = 0;

    winrt::com_ptr<ID3D11Texture2D> staging;
    if (FAILED(d3d.device->CreateTexture2D(&desc, nullptr, staging.put()))) return -1.0;

    d3d.context->CopyResource(staging.get(), tex);
    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(d3d.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return -1.0;

    uint64_t total = 0;
    uint64_t nonBlack = 0;
    // Sample every 4th pixel for speed
    for (uint32_t y = 0; y < desc.Height; y += 4) {
        const uint8_t* row = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        for (uint32_t x = 0; x < desc.Width; x += 4) {
            uint8_t b = row[x * 4 + 0];
            uint8_t g = row[x * 4 + 1];
            uint8_t r = row[x * 4 + 2];
            uint8_t a = row[x * 4 + 3];
            total++;
            if ((r | g | b) != 0 && a > 0) nonBlack++;
        }
    }
    d3d.context->Unmap(staging.get(), 0);
    return total > 0 ? static_cast<double>(nonBlack) / static_cast<double>(total) : 0.0;
}

// DirectComposition click-through overlay renderer with Genie HLSL shader
struct GenieParamsCB {
    float windowRect[4];
    float anchorRect[4];
    float screenSize[2];
    float progress;
    float time;
};

struct GridVertex {
    float u;
    float v;
};

class DirectCompOverlay {
public:
    bool Init(D3DContext& d3d, const std::filesystem::path& shaderPath) {
        d3d_ = &d3d;

        // Primary monitor bounds for Phase 0 spike
        HMONITOR mon = MonitorFromPoint(POINT{ 0, 0 }, MONITOR_DEFAULTTOPRIMARY);
        MONITORINFO mi{ sizeof(mi) };
        GetMonitorInfoW(mon, &mi);
        bounds_ = mi.rcMonitor;
        width_ = static_cast<uint32_t>(bounds_.right - bounds_.left);
        height_ = static_cast<uint32_t>(bounds_.bottom - bounds_.top);

        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
            if (m == WM_NCHITTEST) return HTTRANSPARENT;
            return DefWindowProcW(h, m, w, l);
        };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"WinVfxSpikeOverlayClass";
        RegisterClassExW(&wc);

        DWORD exStyle = WS_EX_NOREDIRECTIONBITMAP | WS_EX_TRANSPARENT | WS_EX_LAYERED |
                        WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW | WS_EX_TOPMOST;
        hwnd_ = CreateWindowExW(
            exStyle,
            wc.lpszClassName,
            L"WinVfx Overlay",
            WS_POPUP,
            bounds_.left, bounds_.top,
            static_cast<int>(width_), static_cast<int>(height_),
            nullptr, nullptr, wc.hInstance, nullptr);
        if (!hwnd_) {
            std::printf("[FAIL] CreateWindowExW for overlay failed (%lu)\n", GetLastError());
            return false;
        }

        // Prevent WGC from ever capturing our own overlay
        BOOL affinityOk = SetWindowDisplayAffinity(hwnd_, WDA_EXCLUDEFROMCAPTURE);
        std::printf("[INFO] Overlay SetWindowDisplayAffinity(WDA_EXCLUDEFROMCAPTURE): %s\n",
                    affinityOk ? "OK" : "FAILED");

        DXGI_SWAP_CHAIN_DESC1 scDesc{};
        scDesc.Width = width_;
        scDesc.Height = height_;
        scDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        scDesc.SampleDesc.Count = 1;
        scDesc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
        scDesc.BufferCount = 2;
        scDesc.Scaling = DXGI_SCALING_STRETCH;
        scDesc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
        scDesc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;

        if (!HrCheck::Ok(d3d.dxgiFactory->CreateSwapChainForComposition(
                             d3d.device.get(), &scDesc, nullptr, swapChain_.put()),
                         "CreateSwapChainForComposition")) {
            return false;
        }

        if (!HrCheck::Ok(DCompositionCreateDevice(
                             d3d.dxgiDevice.get(), IID_PPV_ARGS(dcompDevice_.put())),
                         "DCompositionCreateDevice")) {
            return false;
        }
        if (!HrCheck::Ok(dcompDevice_->CreateTargetForHwnd(hwnd_, TRUE, dcompTarget_.put()),
                         "CreateTargetForHwnd")) {
            return false;
        }
        if (!HrCheck::Ok(dcompDevice_->CreateVisual(dcompVisual_.put()), "CreateVisual")) return false;
        if (!HrCheck::Ok(dcompVisual_->SetContent(swapChain_.get()), "Visual::SetContent")) return false;
        if (!HrCheck::Ok(dcompTarget_->SetRoot(dcompVisual_.get()), "Target::SetRoot")) return false;
        if (!HrCheck::Ok(dcompDevice_->Commit(), "DCompositionDevice::Commit")) return false;

        winrt::com_ptr<ID3D11Texture2D> backBuffer;
        if (!HrCheck::Ok(swapChain_->GetBuffer(0, IID_PPV_ARGS(backBuffer.put())), "SwapChain::GetBuffer")) return false;
        if (!HrCheck::Ok(d3d.device->CreateRenderTargetView(backBuffer.get(), nullptr, rtv_.put()),
                         "CreateRenderTargetView")) {
            return false;
        }

        if (!InitPipeline(shaderPath)) return false;

        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
        ClearAndPresent();
        return true;
    }

    void ClearAndPresent() {
        const float clear[4] = { 0.f, 0.f, 0.f, 0.f };
        ID3D11RenderTargetView* rtv = rtv_.get();
        d3d_->context->OMSetRenderTargets(1, &rtv, nullptr);
        d3d_->context->ClearRenderTargetView(rtv, clear);
        swapChain_->Present(1, 0);
        dcompDevice_->Commit();
    }

    bool RenderGenieFrame(ID3D11Texture2D* windowTex,
                          RECT windowRectScreen,
                          RECT anchorRectScreen,
                          float progress,
                          float timeSec) {
        winrt::com_ptr<ID3D11ShaderResourceView> srv;
        if (!HrCheck::Ok(d3d_->device->CreateShaderResourceView(windowTex, nullptr, srv.put()),
                         "CreateShaderResourceView(windowTex)")) {
            return false;
        }

        const float clear[4] = { 0.f, 0.f, 0.f, 0.f };
        ID3D11RenderTargetView* rtv = rtv_.get();
        d3d_->context->OMSetRenderTargets(1, &rtv, nullptr);
        d3d_->context->ClearRenderTargetView(rtv, clear);

        D3D11_VIEWPORT vp{};
        vp.Width = static_cast<float>(width_);
        vp.Height = static_cast<float>(height_);
        vp.MaxDepth = 1.0f;
        d3d_->context->RSSetViewports(1, &vp);

        GenieParamsCB cb{};
        cb.windowRect[0] = static_cast<float>(windowRectScreen.left - bounds_.left);
        cb.windowRect[1] = static_cast<float>(windowRectScreen.top - bounds_.top);
        cb.windowRect[2] = static_cast<float>(windowRectScreen.right - bounds_.left);
        cb.windowRect[3] = static_cast<float>(windowRectScreen.bottom - bounds_.top);
        cb.anchorRect[0] = static_cast<float>(anchorRectScreen.left - bounds_.left);
        cb.anchorRect[1] = static_cast<float>(anchorRectScreen.top - bounds_.top);
        cb.anchorRect[2] = static_cast<float>(anchorRectScreen.right - bounds_.left);
        cb.anchorRect[3] = static_cast<float>(anchorRectScreen.bottom - bounds_.top);
        cb.screenSize[0] = static_cast<float>(width_);
        cb.screenSize[1] = static_cast<float>(height_);
        cb.progress = progress;
        cb.time = timeSec;

        d3d_->context->UpdateSubresource(cb_.get(), 0, nullptr, &cb, 0, 0);

        UINT stride = sizeof(GridVertex);
        UINT offset = 0;
        ID3D11Buffer* vb = vb_.get();
        ID3D11Buffer* cbuf = cb_.get();
        ID3D11ShaderResourceView* srvPtr = srv.get();
        ID3D11SamplerState* smp = sampler_.get();

        d3d_->context->IASetInputLayout(inputLayout_.get());
        d3d_->context->IASetVertexBuffers(0, 1, &vb, &stride, &offset);
        d3d_->context->IASetIndexBuffer(ib_.get(), DXGI_FORMAT_R32_UINT, 0);
        d3d_->context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

        d3d_->context->VSSetShader(vs_.get(), nullptr, 0);
        d3d_->context->VSSetConstantBuffers(0, 1, &cbuf);

        d3d_->context->PSSetShader(ps_.get(), nullptr, 0);
        d3d_->context->PSSetShaderResources(0, 1, &srvPtr);
        d3d_->context->PSSetSamplers(0, 1, &smp);

        d3d_->context->RSSetState(rasterState_.get());
        float blendFactor[4] = { 0, 0, 0, 0 };
        d3d_->context->OMSetBlendState(blendState_.get(), blendFactor, 0xFFFFFFFF);

        d3d_->context->DrawIndexed(indexCount_, 0, 0);

        ID3D11ShaderResourceView* nullSrv = nullptr;
        d3d_->context->PSSetShaderResources(0, 1, &nullSrv);

        HRESULT hr = swapChain_->Present(1, 0);
        dcompDevice_->Commit();
        return SUCCEEDED(hr);
    }

    RECT Bounds() const { return bounds_; }

    ~DirectCompOverlay() {
        if (hwnd_) DestroyWindow(hwnd_);
    }

private:
    bool InitPipeline(const std::filesystem::path& shaderPath) {
        winrt::com_ptr<ID3DBlob> vsBlob, psBlob, errBlob;
        HRESULT hr = D3DCompileFromFile(
            shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
            "VSMain", "vs_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
            vsBlob.put(), errBlob.put());
        if (FAILED(hr)) {
            if (errBlob) {
                std::printf("[FAIL] VS compile error:\n%.*s\n",
                            static_cast<int>(errBlob->GetBufferSize()),
                            static_cast<const char*>(errBlob->GetBufferPointer()));
            }
            return HrCheck::Ok(hr, "D3DCompileFromFile(VSMain)");
        }

        hr = D3DCompileFromFile(
            shaderPath.c_str(), nullptr, D3D_COMPILE_STANDARD_FILE_INCLUDE,
            "PSMain", "ps_5_0", D3DCOMPILE_OPTIMIZATION_LEVEL3, 0,
            psBlob.put(), errBlob.put());
        if (FAILED(hr)) {
            if (errBlob) {
                std::printf("[FAIL] PS compile error:\n%.*s\n",
                            static_cast<int>(errBlob->GetBufferSize()),
                            static_cast<const char*>(errBlob->GetBufferPointer()));
            }
            return HrCheck::Ok(hr, "D3DCompileFromFile(PSMain)");
        }

        if (!HrCheck::Ok(d3d_->device->CreateVertexShader(
                             vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), nullptr, vs_.put()),
                         "CreateVertexShader")) return false;
        if (!HrCheck::Ok(d3d_->device->CreatePixelShader(
                             psBlob->GetBufferPointer(), psBlob->GetBufferSize(), nullptr, ps_.put()),
                         "CreatePixelShader")) return false;

        D3D11_INPUT_ELEMENT_DESC layoutDesc[] = {
            { "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 }
        };
        if (!HrCheck::Ok(d3d_->device->CreateInputLayout(
                             layoutDesc, _countof(layoutDesc),
                             vsBlob->GetBufferPointer(), vsBlob->GetBufferSize(), inputLayout_.put()),
                         "CreateInputLayout")) return false;

        // Build 48x48 grid mesh
        constexpr uint32_t kGrid = 48;
        std::vector<GridVertex> verts;
        verts.reserve((kGrid + 1) * (kGrid + 1));
        for (uint32_t y = 0; y <= kGrid; ++y) {
            for (uint32_t x = 0; x <= kGrid; ++x) {
                verts.push_back({ static_cast<float>(x) / kGrid, static_cast<float>(y) / kGrid });
            }
        }
        std::vector<uint32_t> indices;
        indices.reserve(kGrid * kGrid * 6);
        for (uint32_t y = 0; y < kGrid; ++y) {
            for (uint32_t x = 0; x < kGrid; ++x) {
                uint32_t i0 = y * (kGrid + 1) + x;
                uint32_t i1 = i0 + 1;
                uint32_t i2 = i0 + (kGrid + 1);
                uint32_t i3 = i2 + 1;
                indices.push_back(i0); indices.push_back(i1); indices.push_back(i2);
                indices.push_back(i1); indices.push_back(i3); indices.push_back(i2);
            }
        }
        indexCount_ = static_cast<UINT>(indices.size());

        D3D11_BUFFER_DESC vbDesc{};
        vbDesc.ByteWidth = static_cast<UINT>(verts.size() * sizeof(GridVertex));
        vbDesc.Usage = D3D11_USAGE_IMMUTABLE;
        vbDesc.BindFlags = D3D11_BIND_VERTEX_BUFFER;
        D3D11_SUBRESOURCE_DATA vbData{ verts.data(), 0, 0 };
        if (!HrCheck::Ok(d3d_->device->CreateBuffer(&vbDesc, &vbData, vb_.put()), "CreateBuffer(VB)")) return false;

        D3D11_BUFFER_DESC ibDesc{};
        ibDesc.ByteWidth = static_cast<UINT>(indices.size() * sizeof(uint32_t));
        ibDesc.Usage = D3D11_USAGE_IMMUTABLE;
        ibDesc.BindFlags = D3D11_BIND_INDEX_BUFFER;
        D3D11_SUBRESOURCE_DATA ibData{ indices.data(), 0, 0 };
        if (!HrCheck::Ok(d3d_->device->CreateBuffer(&ibDesc, &ibData, ib_.put()), "CreateBuffer(IB)")) return false;

        D3D11_BUFFER_DESC cbDesc{};
        cbDesc.ByteWidth = sizeof(GenieParamsCB);
        cbDesc.Usage = D3D11_USAGE_DEFAULT;
        cbDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
        if (!HrCheck::Ok(d3d_->device->CreateBuffer(&cbDesc, nullptr, cb_.put()), "CreateBuffer(CB)")) return false;

        D3D11_SAMPLER_DESC smpDesc{};
        smpDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
        smpDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
        smpDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
        smpDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
        if (!HrCheck::Ok(d3d_->device->CreateSamplerState(&smpDesc, sampler_.put()), "CreateSamplerState")) return false;

        D3D11_RASTERIZER_DESC rsDesc{};
        rsDesc.FillMode = D3D11_FILL_SOLID;
        rsDesc.CullMode = D3D11_CULL_NONE;
        if (!HrCheck::Ok(d3d_->device->CreateRasterizerState(&rsDesc, rasterState_.put()), "CreateRasterizerState")) return false;

        // Premultiplied alpha blending
        D3D11_BLEND_DESC bsDesc{};
        bsDesc.RenderTarget[0].BlendEnable = TRUE;
        bsDesc.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
        bsDesc.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
        bsDesc.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
        bsDesc.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
        bsDesc.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
        bsDesc.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
        bsDesc.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
        if (!HrCheck::Ok(d3d_->device->CreateBlendState(&bsDesc, blendState_.put()), "CreateBlendState")) return false;

        return true;
    }

    D3DContext* d3d_ = nullptr;
    HWND hwnd_ = nullptr;
    RECT bounds_{};
    uint32_t width_ = 0;
    uint32_t height_ = 0;
    UINT indexCount_ = 0;

    winrt::com_ptr<IDXGISwapChain1> swapChain_;
    winrt::com_ptr<IDCompositionDevice> dcompDevice_;
    winrt::com_ptr<IDCompositionTarget> dcompTarget_;
    winrt::com_ptr<IDCompositionVisual> dcompVisual_;
    winrt::com_ptr<ID3D11RenderTargetView> rtv_;

    winrt::com_ptr<ID3D11VertexShader> vs_;
    winrt::com_ptr<ID3D11PixelShader> ps_;
    winrt::com_ptr<ID3D11InputLayout> inputLayout_;
    winrt::com_ptr<ID3D11Buffer> vb_;
    winrt::com_ptr<ID3D11Buffer> ib_;
    winrt::com_ptr<ID3D11Buffer> cb_;
    winrt::com_ptr<ID3D11SamplerState> sampler_;
    winrt::com_ptr<ID3D11RasterizerState> rasterState_;
    winrt::com_ptr<ID3D11BlendState> blendState_;
};

// Probe UIAutomation taskbar button lookup
void ProbeTaskbarUIA(RECT& outSampleIconRect) {
    auto t0 = std::chrono::steady_clock::now();
    HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr);
    if (!tray) {
        std::printf("[WARN] ProbeTaskbarUIA: Shell_TrayWnd not found\n");
        return;
    }

    winrt::com_ptr<IUIAutomation> uia;
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.put()));
    if (!HrCheck::Ok(hr, "CoCreateInstance(CUIAutomation)")) return;

    winrt::com_ptr<IUIAutomationElement> trayElem;
    if (!HrCheck::Ok(uia->ElementFromHandle(tray, trayElem.put()), "UIAutomation::ElementFromHandle(Shell_TrayWnd)")) return;

    VARIANT propVal;
    propVal.vt = VT_I4;
    propVal.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> cond;
    if (!HrCheck::Ok(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, propVal, cond.put()),
                     "CreatePropertyCondition(Button)")) return;

    winrt::com_ptr<IUIAutomationElementArray> buttons;
    if (!HrCheck::Ok(trayElem->FindAll(TreeScope_Descendants, cond.get(), buttons.put()),
                     "Shell_TrayWnd::FindAll(Buttons)")) return;

    int count = 0;
    buttons->get_Length(&count);
    auto t1 = std::chrono::steady_clock::now();
    double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::printf("[PASS] Taskbar UIAutomation: found %d buttons in %.2f ms\n", count, ms);

    int printed = 0;
    for (int i = 0; i < count; ++i) {
        winrt::com_ptr<IUIAutomationElement> btn;
        if (FAILED(buttons->GetElement(i, btn.put())) || !btn) continue;
        BSTR name = nullptr;
        RECT r{};
        btn->get_CurrentName(&name);
        btn->get_CurrentBoundingRectangle(&r);
        if (r.right > r.left && r.bottom > r.top) {
            if (printed < 5) {
                std::printf("       Button[%d]: \"%ls\" rect=(%ld,%ld,%ld,%ld)\n",
                            i, name ? name : L"", r.left, r.top, r.right, r.bottom);
                printed++;
            }
            if (outSampleIconRect.right <= outSampleIconRect.left && (r.right - r.left) >= 24 && (r.right - r.left) <= 80) {
                outSampleIconRect = r;
            }
        }
        if (name) SysFreeString(name);
    }
}

// Vibrant target window used when running as `--dummy-target` (separate process for realistic cross-process test)
int RunDummyTarget() {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        switch (msg) {
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);

            // Colorful checkerboard + diagonal accent stripes so distortion is visually obvious
            HBRUSH bg = CreateSolidBrush(RGB(28, 34, 52));
            FillRect(hdc, &rc, bg);
            DeleteObject(bg);

            int cell = 40;
            for (int y = 0; y < rc.bottom; y += cell) {
                for (int x = 0; x < rc.right; x += cell) {
                    bool alt = ((x / cell) + (y / cell)) % 2 == 0;
                    COLORREF c = alt ? RGB(45, 95, 190) : RGB(30, 175, 165);
                    RECT cellRect{ x + 2, y + 2, x + cell - 2, y + cell - 2 };
                    HBRUSH b = CreateSolidBrush(c);
                    FillRect(hdc, &cellRect, b);
                    DeleteObject(b);
                }
            }

            SetBkMode(hdc, TRANSPARENT);
            SetTextColor(hdc, RGB(255, 255, 255));
            RECT textRc = rc;
            DrawTextW(hdc, L"WinVfx Phase 0 Target Window\n(Live WGC + DirectComposition Test)", -1,
                      &textRc, DT_CENTER | DT_VCENTER | DT_WORDBREAK);
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_TIMER:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        default:
            return DefWindowProcW(hwnd, msg, wp, lp);
        }
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.lpszClassName = L"WinVfxDummyTargetClass";
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowExW(
        0, wc.lpszClassName, L"WinVfx Dummy Target",
        WS_OVERLAPPEDWINDOW | WS_VISIBLE,
        260, 160, 760, 500,
        nullptr, nullptr, wc.hInstance, nullptr);
    if (!hwnd) return 1;

    ShowWindow(hwnd, SW_SHOWNORMAL);
    UpdateWindow(hwnd);
    SetTimer(hwnd, 1, 33, nullptr); // ~30Hz repaint so WGC sees live updates

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

struct SpawnedTarget {
    PROCESS_INFORMATION pi{};
    HWND hwnd = nullptr;

    bool SpawnSelfDummy() {
        wchar_t exePath[MAX_PATH]{};
        GetModuleFileNameW(nullptr, exePath, MAX_PATH);
        std::wstring cmd = std::wstring(L"\"") + exePath + L"\" --dummy-target";
        STARTUPINFOW si{ sizeof(si) };
        if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            std::printf("[FAIL] CreateProcessW(--dummy-target) failed (%lu)\n", GetLastError());
            return false;
        }

        // Wait up to 3 seconds for target window to appear
        for (int i = 0; i < 60; ++i) {
            EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                auto* self = reinterpret_cast<SpawnedTarget*>(lp);
                DWORD pid = 0;
                GetWindowThreadProcessId(h, &pid);
                if (pid == self->pi.dwProcessId && IsWindowVisible(h)) {
                    wchar_t cls[64]{};
                    GetClassNameW(h, cls, 64);
                    if (std::wstring(cls) == L"WinVfxDummyTargetClass") {
                        self->hwnd = h;
                        return FALSE;
                    }
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(this));
            if (hwnd) break;
            Sleep(50);
        }
        return hwnd != nullptr;
    }

    void Close() {
        if (hwnd && IsWindow(hwnd)) {
            PostMessageW(hwnd, WM_CLOSE, 0, 0);
            WaitForSingleObject(pi.hProcess, 1500);
        }
        if (pi.hProcess) {
            TerminateProcess(pi.hProcess, 0);
            CloseHandle(pi.hProcess);
            pi.hProcess = nullptr;
        }
        if (pi.hThread) {
            CloseHandle(pi.hThread);
            pi.hThread = nullptr;
        }
        hwnd = nullptr;
    }

    ~SpawnedTarget() { Close(); }
};

std::filesystem::path FindShaderPath() {
    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    auto dir = std::filesystem::path(exePath).parent_path();
    auto p1 = dir / "shaders" / "genie.hlsl";
    if (std::filesystem::exists(p1)) return p1;
    auto p2 = std::filesystem::current_path() / "shaders" / "genie.hlsl";
    return p2;
}

void ProbeBorderlessAccessApi() {
    // Call RequestAccessAsync on an MTA thread to avoid STA .get() assert
    std::thread([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try {
            auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(
                wgc::GraphicsCaptureAccessKind::Borderless).get();
            const char* name = "Unknown";
            switch (status) {
            case wcap::AppCapabilityAccessStatus::Allowed: name = "Allowed"; break;
            case wcap::AppCapabilityAccessStatus::DeniedBySystem: name = "DeniedBySystem"; break;
            case wcap::AppCapabilityAccessStatus::DeniedByUser: name = "DeniedByUser"; break;
            case wcap::AppCapabilityAccessStatus::UserPromptRequired: name = "UserPromptRequired"; break;
            case wcap::AppCapabilityAccessStatus::NotDeclaredByApp: name = "NotDeclaredByApp"; break;
            }
            std::printf("[INFO] GraphicsCaptureAccess::RequestAccessAsync(Borderless) => %s\n", name);
        } catch (const winrt::hresult_error& e) {
            std::printf("[INFO] RequestAccessAsync(Borderless) threw 0x%08X: %ls\n",
                        static_cast<unsigned>(e.code()), e.message().c_str());
        }
        winrt::uninit_apartment();
    }).join();
}

int RunSpike(bool visualDemo) {
    std::printf("=== WinVfx Phase 0 Validation Spike ===\n");
    std::printf("Mode: %s\n\n", visualDemo ? "Interactive Visual Demo (--demo)" : "Automated Empirical Probe (--probe)");

    winrt::init_apartment(winrt::apartment_type::single_threaded);

    // 1. Probe Borderless access API
    ProbeBorderlessAccessApi();

    // 2. Initialize D3D11 + WinRT D3D device
    D3DContext d3d;
    if (!d3d.Init()) return 1;
    std::printf("[PASS] D3D11 + WinRT Direct3DDevice initialized (BGRA + MultithreadProtected)\n");

    // 3. Initialize DirectComposition overlay + compile genie.hlsl
    auto shaderPath = FindShaderPath();
    std::printf("[INFO] Shader path: %ls\n", shaderPath.c_str());
    DirectCompOverlay overlay;
    if (!overlay.Init(d3d, shaderPath)) return 1;
    std::printf("[PASS] DirectComposition premultiplied-alpha click-through overlay + genie.hlsl ready (%ldx%ld)\n",
                overlay.Bounds().right - overlay.Bounds().left,
                overlay.Bounds().bottom - overlay.Bounds().top);

    // 4. Probe UIAutomation Taskbar lookup
    RECT sampleIconRect{};
    ProbeTaskbarUIA(sampleIconRect);
    if (sampleIconRect.right <= sampleIconRect.left) {
        // Fallback: bottom-center of primary monitor
        RECT b = overlay.Bounds();
        int cx = (b.left + b.right) / 2;
        sampleIconRect = RECT{ cx - 24, b.bottom - 44, cx + 24, b.bottom - 4 };
        std::printf("[INFO] Using fallback anchor icon rect=(%ld,%ld,%ld,%ld)\n",
                    sampleIconRect.left, sampleIconRect.top, sampleIconRect.right, sampleIconRect.bottom);
    }

    // 5. Spawn a separate cross-process target window
    SpawnedTarget target;
    if (!target.SpawnSelfDummy()) {
        std::printf("[FAIL] Could not spawn dummy target window\n");
        return 1;
    }
    Sleep(400); // Allow initial WM_PAINT + DWM presentation
    DWORD cloaked = 0;
    DwmGetWindowAttribute(target.hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
    RECT winRect{};
    DwmGetWindowAttribute(target.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &winRect, sizeof(winRect));
    if (winRect.right <= winRect.left) GetWindowRect(target.hwnd, &winRect);
    std::printf("[PASS] Cross-process target HWND=0x%p rect=(%ld,%ld,%ld,%ld) cloaked=%lu\n",
                target.hwnd, winRect.left, winRect.top, winRect.right, winRect.bottom, cloaked);

    // Also list a few visible desktop windows (and taskbar classes) to diagnose desktop environment
    int listed = 0;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        int* count = reinterpret_cast<int*>(lp);
        if (!IsWindowVisible(h) || *count >= 8) return TRUE;
        wchar_t cls[64]{}, title[64]{};
        GetClassNameW(h, cls, 64);
        GetWindowTextW(h, title, 64);
        if (title[0] != 0 || wcsstr(cls, L"Tray") || wcsstr(cls, L"Task")) {
            RECT r{};
            GetWindowRect(h, &r);
            std::printf("       DesktopWin: cls=\"%ls\" title=\"%ls\" rect=(%ld,%ld,%ld,%ld)\n",
                        cls, title, r.left, r.top, r.right, r.bottom);
            (*count)++;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&listed));

    // 6. Probe WGC capture & properties
    WgcSessionWrapper wgcSession;
    if (!wgcSession.Start(d3d, target.hwnd, true)) return 1;

    CaptureResult baseline{};
    if (!wgcSession.WaitForNewFrame(0, 2000ms, baseline)) {
        std::printf("[FAIL] Timed out waiting for first WGC frame\n");
        return 1;
    }
    double baseRatio = ComputeNonBlackRatio(d3d, baseline.texture.get());
    std::printf("[PASS] WGC Baseline Frame: %ux%u in %.2f ms | nonBlack=%.1f%% | borderDisabled=%d cursorDisabled=%d secondary=%d minInterval=%d\n",
                baseline.width, baseline.height, baseline.latencyMs, baseRatio * 100.0,
                baseline.borderDisabled, baseline.cursorDisabled, baseline.secondarySet, baseline.minIntervalSet);

    // 7. Probe DWM animation suppression APIs
    ANIMATIONINFO animInfo{ sizeof(animInfo) };
    BOOL gotAnim = SystemParametersInfoW(SPI_GETANIMATION, sizeof(animInfo), &animInfo, 0);
    std::printf("[INFO] SPI_GETANIMATION: ok=%d iMinAnimate=%d\n", gotAnim, animInfo.iMinAnimate);

    BOOL disableTrans = TRUE;
    HRESULT hrDwmTrans = DwmSetWindowAttribute(target.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTrans, sizeof(disableTrans));
    std::printf("[INFO] Cross-process DwmSetWindowAttribute(DWMWA_TRANSITIONS_FORCEDISABLED): 0x%08X (%s)\n",
                static_cast<unsigned>(hrDwmTrans), SUCCEEDED(hrDwmTrans) ? "OK" : "DENIED/FAILED");
    if (SUCCEEDED(hrDwmTrans)) {
        disableTrans = FALSE;
        DwmSetWindowAttribute(target.hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &disableTrans, sizeof(disableTrans));
    }

    // 8. Probe WS_EX_LAYERED alpha=1 and alpha=0 with live WGC
    {
        ScopedWindowMasker masker;

        // Test alpha = 1 (imperceptible 0.39%)
        bool m1 = masker.Mask(target.hwnd, 1);
        int cBefore1 = wgcSession.CurrentFrameCount();
        CaptureResult r1{};
        bool got1 = m1 && wgcSession.WaitForNewFrame(cBefore1, 500ms, r1);
        double ratio1 = got1 ? ComputeNonBlackRatio(d3d, r1.texture.get()) : -1.0;
        std::printf("[PROBE] LWA_ALPHA=1: maskOk=%d gotNewFrame=%d (%.1f ms) nonBlack=%.1f%%\n",
                    m1, got1, r1.latencyMs, ratio1 * 100.0);

        // Test alpha = 0 (fully invisible)
        bool m0 = masker.Mask(target.hwnd, 0);
        int cBefore0 = wgcSession.CurrentFrameCount();
        CaptureResult r0{};
        bool got0 = m0 && wgcSession.WaitForNewFrame(cBefore0, 500ms, r0);
        double ratio0 = got0 ? ComputeNonBlackRatio(d3d, r0.texture.get()) : -1.0;
        std::printf("[PROBE] LWA_ALPHA=0: maskOk=%d gotNewFrame=%d (%.1f ms) nonBlack=%.1f%%\n",
                    m0, got0, r0.latencyMs, ratio0 * 100.0);

        // Test PrintWindow(PW_RENDERFULLCONTENT) while LWA_ALPHA=0!
        {
            RECT wr{};
            GetWindowRect(target.hwnd, &wr);
            int pwW = wr.right - wr.left;
            int pwH = wr.bottom - wr.top;
            if (pwW > 0 && pwH > 0) {
                HDC screenDc = GetDC(nullptr);
                HDC memDc = CreateCompatibleDC(screenDc);
                BITMAPINFO bmi{};
                bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
                bmi.bmiHeader.biWidth = pwW;
                bmi.bmiHeader.biHeight = -pwH;
                bmi.bmiHeader.biPlanes = 1;
                bmi.bmiHeader.biBitCount = 32;
                bmi.bmiHeader.biCompression = BI_RGB;
                void* bits = nullptr;
                HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
                HGDIOBJ old = SelectObject(memDc, bmp);

                auto t0 = std::chrono::steady_clock::now();
                BOOL pwOk = PrintWindow(target.hwnd, memDc, PW_RENDERFULLCONTENT);
                double pwMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

                uint64_t nonZero = 0, total = 0;
                if (pwOk && bits) {
                    const uint8_t* p = static_cast<const uint8_t*>(bits);
                    for (int y = 0; y < pwH; y += 4) {
                        for (int x = 0; x < pwW; x += 4) {
                            int idx = (y * pwW + x) * 4;
                            total++;
                            if ((p[idx] | p[idx + 1] | p[idx + 2]) != 0) nonZero++;
                        }
                    }
                }
                double pwRatio = total > 0 ? 100.0 * static_cast<double>(nonZero) / static_cast<double>(total) : 0.0;
                std::printf("[PROBE] PrintWindow(PW_RENDERFULLCONTENT) while LWA_ALPHA=0: ok=%d in %.2f ms | nonBlack=%.1f%%\n",
                            pwOk, pwMs, pwRatio);

                SelectObject(memDc, old);
                DeleteObject(bmp);
                DeleteDC(memDc);
                ReleaseDC(nullptr, screenDc);
            }
        }

        // 9. Render Genie animation on DirectComposition overlay while real window is masked!
        if (visualDemo) {
            // Brief beat with real window visible before masking, so handoff alignment is easy to judge visually
            masker.Restore();
            Sleep(600);
            masker.Mask(target.hwnd, 0);
        }
        std::printf("[INFO] Rendering Genie warp on DirectComposition overlay...\n");
        auto animStart = std::chrono::steady_clock::now();
        int renderedFrames = 0;
        const double totalDurationSec = visualDemo ? 2.4 : 0.45; // Demo plays Out -> Pause -> In; Probe plays quick sanity render

        while (true) {
            MSG msg{};
            while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            if (GetAsyncKeyState(VK_ESCAPE) & 0x8000) break;

            auto now = std::chrono::steady_clock::now();
            double elapsed = std::chrono::duration<double>(now - animStart).count();
            if (elapsed >= totalDurationSec) break;

            float progress = 0.0f;
            if (visualDemo) {
                // 0.0..0.85s: Genie Out (0 -> 1)
                // 0.85..1.35s: Hidden pause (1)
                // 1.35..2.20s: Genie In (1 -> 0)
                if (elapsed < 0.85) progress = static_cast<float>(elapsed / 0.85);
                else if (elapsed < 1.35) progress = 1.0f;
                else if (elapsed < 2.20) progress = 1.0f - static_cast<float>((elapsed - 1.35) / 0.85);
                else progress = 0.0f;
            } else {
                progress = static_cast<float>(elapsed / totalDurationSec);
            }

            if (!overlay.RenderGenieFrame(baseline.texture.get(), winRect, sampleIconRect, progress, static_cast<float>(elapsed))) {
                std::printf("[FAIL] RenderGenieFrame failed at frame %d\n", renderedFrames);
                break;
            }
            renderedFrames++;
        }

        double actualSec = std::chrono::duration<double>(std::chrono::steady_clock::now() - animStart).count();
        double fps = actualSec > 0.0 ? renderedFrames / actualSec : 0.0;
        std::printf("[PASS] DirectComposition Overlay rendered %d frames in %.2fs (%.1f FPS)\n",
                    renderedFrames, actualSec, fps);

        // Handoff: Restore real window & clear overlay on same beat
        masker.Restore();
        overlay.ClearAndPresent();
        std::printf("[PASS] Real window restored cleanly & overlay cleared\n");
        if (visualDemo) {
            Sleep(800);
        }
    }

    wgcSession.Stop();
    target.Close();
    std::printf("\n=== Phase 0 Spike Complete ===\n");
    return 0;
}

} // namespace

int RunPrintWindowProbe() {
    SpawnedTarget target;
    if (!target.SpawnSelfDummy()) {
        std::printf("[FAIL] SpawnSelfDummy failed\n");
        return 1;
    }
    Sleep(300);

    ScopedWindowMasker masker;
    bool masked = masker.Mask(target.hwnd, 0);
    Sleep(50);

    RECT wr{};
    GetWindowRect(target.hwnd, &wr);
    int pwW = wr.right - wr.left;
    int pwH = wr.bottom - wr.top;

    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = pwW;
    bmi.bmiHeader.biHeight = -pwH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;
    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(memDc, bmp);

    auto t0 = std::chrono::steady_clock::now();
    BOOL pwOk = PrintWindow(target.hwnd, memDc, PW_RENDERFULLCONTENT);
    double pwMs = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();

    uint64_t nonZero = 0, total = 0;
    uint32_t samplePixel = 0;
    if (pwOk && bits) {
        const uint8_t* p = static_cast<const uint8_t*>(bits);
        samplePixel = reinterpret_cast<const uint32_t*>(bits)[(pwH / 2) * pwW + (pwW / 2)];
        for (int y = 0; y < pwH; y += 4) {
            for (int x = 0; x < pwW; x += 4) {
                int idx = (y * pwW + x) * 4;
                total++;
                if ((p[idx] | p[idx + 1] | p[idx + 2]) != 0) nonZero++;
            }
        }
    }
    double pwRatio = total > 0 ? 100.0 * static_cast<double>(nonZero) / static_cast<double>(total) : 0.0;
    std::printf("[PROBE] LWA_ALPHA=0 (masked=%d) -> PrintWindow(PW_RENDERFULLCONTENT): ok=%d in %.2f ms | nonBlack=%.1f%% | center=0x%08X\n",
                masked, pwOk, pwMs, pwRatio, samplePixel);

    SelectObject(memDc, old);
    DeleteObject(bmp);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    masker.Restore();
    target.Close();

    // Test 2: In-process DWMWA_CLOAK = TRUE on our own window + PrintWindow(PW_RENDERFULLCONTENT)!
    {
        WNDCLASSEXW wc{ sizeof(wc) };
        wc.lpfnWndProc = [](HWND h, UINT m, WPARAM w, LPARAM l) -> LRESULT {
            if (m == WM_PAINT) {
                PAINTSTRUCT ps{};
                HDC dc = BeginPaint(h, &ps);
                RECT rc{};
                GetClientRect(h, &rc);
                HBRUSH br = CreateSolidBrush(RGB(45, 95, 190));
                FillRect(dc, &rc, br);
                DeleteObject(br);
                EndPaint(h, &ps);
                return 0;
            }
            return DefWindowProcW(h, m, w, l);
        };
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"WinVfxCloakProbeClass";
        RegisterClassExW(&wc);

        HWND own = CreateWindowExW(0, wc.lpszClassName, L"CloakProbe", WS_OVERLAPPEDWINDOW,
                                   100, 100, 400, 300, nullptr, nullptr, wc.hInstance, nullptr);
        BOOL cloakOn = TRUE;
        HRESULT hrCloak = DwmSetWindowAttribute(own, DWMWA_CLOAK, &cloakOn, sizeof(cloakOn));
        DWORD cloakedVal = 0;
        DwmGetWindowAttribute(own, DWMWA_CLOAKED, &cloakedVal, sizeof(cloakedVal));
        ShowWindow(own, SW_SHOW);
        UpdateWindow(own);
        Sleep(50);

        HDC sdc = GetDC(nullptr);
        HDC mdc = CreateCompatibleDC(sdc);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        bi.bmiHeader.biWidth = 400;
        bi.bmiHeader.biHeight = -300;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        void* pBits = nullptr;
        HBITMAP hbmp = CreateDIBSection(mdc, &bi, DIB_RGB_COLORS, &pBits, nullptr, 0);
        HGDIOBJ hOld = SelectObject(mdc, hbmp);
        BOOL okPw = PrintWindow(own, mdc, PW_RENDERFULLCONTENT);
        uint32_t centerPx = pBits ? reinterpret_cast<const uint32_t*>(pBits)[150 * 400 + 200] : 0;
        std::printf("[PROBE] In-process DWMWA_CLOAK=TRUE: hr=0x%08X cloaked=%lu | PrintWindow ok=%d center=0x%08X\n",
                    static_cast<unsigned>(hrCloak), cloakedVal, okPw, centerPx);

        SelectObject(mdc, hOld);
        DeleteObject(hbmp);
        DeleteDC(mdc);
        ReleaseDC(nullptr, sdc);
        DestroyWindow(own);
    }
    return 0;
}

int wmain(int argc, wchar_t** argv) {
    bool dummyTarget = false;
    bool visualDemo = false;
    bool probePw = false;
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--dummy-target") dummyTarget = true;
        else if (arg == L"--demo") visualDemo = true;
        else if (arg == L"--probe-printwindow") probePw = true;
    }

    if (dummyTarget) return RunDummyTarget();
    if (probePw) return RunPrintWindowProbe();
    return RunSpike(visualDemo);
}
