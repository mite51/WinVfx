#include <windows.h>
#include <dwmapi.h>
#include <d3d11_4.h>
#include <dxgi1_3.h>
#include <wincodec.h>

#include <winrt/base.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <Windows.Graphics.Capture.Interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <algorithm>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

using namespace std::chrono_literals;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
namespace wgd3d = winrt::Windows::Graphics::DirectX::Direct3D11;

namespace {

double QpcNowMs() {
    static LARGE_INTEGER s_freq = [] {
        LARGE_INTEGER f{};
        QueryPerformanceFrequency(&f);
        return f;
    }();
    LARGE_INTEGER now{};
    QueryPerformanceCounter(&now);
    return s_freq.QuadPart > 0
        ? (static_cast<double>(now.QuadPart) * 1000.0 / static_cast<double>(s_freq.QuadPart))
        : 0.0;
}

bool GetDwmBounds(HWND hwnd, RECT& outRect) {
    if (!IsWindow(hwnd)) return false;
    HRESULT hr = DwmGetWindowAttribute(hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &outRect, sizeof(outRect));
    if (SUCCEEDED(hr) && outRect.right > outRect.left && outRect.bottom > outRect.top) {
        return true;
    }
    return GetWindowRect(hwnd, &outRect) != 0 && outRect.right > outRect.left && outRect.bottom > outRect.top;
}

std::wstring GetProcNameLower(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid == 0) return {};
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return {};
    wchar_t path[MAX_PATH]{};
    DWORD n = MAX_PATH;
    std::wstring res;
    if (QueryFullProcessImageNameW(h, 0, path, &n)) {
        res = std::filesystem::path(path).filename().wstring();
        for (auto& c : res) c = static_cast<wchar_t>(towlower(c));
    }
    CloseHandle(h);
    return res;
}

std::wstring GetClassNameStr(HWND hwnd) {
    wchar_t buf[256]{};
    int n = GetClassNameW(hwnd, buf, 256);
    return std::wstring(buf, static_cast<size_t>(std::max(0, n)));
}

struct MonitorOutput {
    int index = 0;
    HMONITOR hmon = nullptr;
    RECT bounds{};
    uint32_t width = 0;
    uint32_t height = 0;
};

struct CapturedGpuFrame {
    double acquiredMs = 0.0;
    double dwmPresentMs = 0.0;
    winrt::com_ptr<ID3D11Texture2D> texture;
};

struct RoiFrame {
    double acquiredMs = 0.0;
    double dwmPresentMs = 0.0;
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> bgra;
    double totalDiffPct = 0.0;
    double borderDiffPct = 0.0;
    double interiorDiffPct = 0.0;
    double interiorBlackPct = 0.0;
};

class SharedD3D {
public:
    bool Init() {
        D3D_FEATURE_LEVEL levels[] = { D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0 };
        D3D_FEATURE_LEVEL got{};
        HRESULT hr = D3D11CreateDevice(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr,
            D3D11_CREATE_DEVICE_BGRA_SUPPORT, levels, _countof(levels),
            D3D11_SDK_VERSION, device.put(), &got, context.put());
        if (FAILED(hr)) return false;

        winrt::com_ptr<ID3D11Multithread> mt;
        if (SUCCEEDED(device->QueryInterface(IID_PPV_ARGS(mt.put())))) {
            mt->SetMultithreadProtected(TRUE);
        }
        auto dxgiDev = device.as<IDXGIDevice>();
        winrt::com_ptr<::IInspectable> insp;
        if (FAILED(CreateDirect3D11DeviceFromDXGIDevice(dxgiDev.get(), insp.put()))) return false;
        winrtDevice = insp.as<wgd3d::IDirect3DDevice>();

        // Request borderless capture on an MTA thread
        try {
            auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(
                wgc::GraphicsCaptureAccessKind::Borderless).get();
            borderless = (status == winrt::Windows::Security::Authorization::AppCapabilityAccess::AppCapabilityAccessStatus::Allowed);
        } catch (...) {
            borderless = false;
        }
        return true;
    }

    winrt::com_ptr<ID3D11Device> device;
    winrt::com_ptr<ID3D11DeviceContext> context;
    wgd3d::IDirect3DDevice winrtDevice{ nullptr };
    bool borderless = false;
};

class MonitorWgcRecorder {
public:
    explicit MonitorWgcRecorder(SharedD3D& d3d) : d3d_(d3d) {}

    bool StartRecording(const MonitorOutput& mon, size_t maxFrames = 90) {
        StopRecording();
        monBounds_ = mon.bounds;
        monW_ = mon.width;
        monH_ = mon.height;
        maxFrames_ = maxFrames;
        frames_.clear();
        frames_.reserve(maxFrames);

        try {
            auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
            HRESULT hr = interop->CreateForMonitor(
                mon.hmon,
                winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
                winrt::put_abi(item_));
            if (FAILED(hr) || !item_) {
                std::printf("[DIAG] CreateForMonitor failed on mon %d: 0x%08X\n", mon.index, static_cast<unsigned>(hr));
                return false;
            }

            auto sz = item_.Size();
            framePool_ = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
                d3d_.winrtDevice,
                wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                2,
                sz);
            session_ = framePool_.CreateCaptureSession(item_);
            try { session_.IsCursorCaptureEnabled(false); } catch (...) {}
            try { session_.IsBorderRequired(false); } catch (...) {}
            try { session_.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{ 0ms }); } catch (...) {}

            recording_.store(true);
            token_ = framePool_.FrameArrived(
                [this](wgc::Direct3D11CaptureFramePool const& sender,
                       winrt::Windows::Foundation::IInspectable const&) {
                    auto frame = sender.TryGetNextFrame();
                    if (!frame || !recording_.load()) return;

                    double acqMs = QpcNowMs();
                    // SystemRelativeTime is in 100ns units on the exact QPC clock!
                    double srtMs = static_cast<double>(frame.SystemRelativeTime().count()) / 10000.0;

                    auto surf = frame.Surface();
                    auto access = surf.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                    winrt::com_ptr<ID3D11Texture2D> src;
                    if (FAILED(access->GetInterface(IID_PPV_ARGS(src.put()))) || !src) return;

                    D3D11_TEXTURE2D_DESC td{};
                    src->GetDesc(&td);
                    td.Usage = D3D11_USAGE_DEFAULT;
                    td.BindFlags = 0;
                    td.CPUAccessFlags = 0;
                    td.MiscFlags = 0;

                    std::lock_guard lock(mtx_);
                    if (frames_.size() >= maxFrames_) return;
                    winrt::com_ptr<ID3D11Texture2D> copy;
                    if (SUCCEEDED(d3d_.device->CreateTexture2D(&td, nullptr, copy.put()))) {
                        d3d_.context->CopyResource(copy.get(), src.get());
                        frames_.push_back(CapturedGpuFrame{ acqMs, srtMs > 0.0 ? srtMs : acqMs, std::move(copy) });
                    }
                });

            session_.StartCapture();
            // Wait up to 300ms for baseline frame 0
            for (int w = 0; w < 60; ++w) {
                {
                    std::lock_guard lock(mtx_);
                    if (!frames_.empty()) return true;
                }
                Sleep(5);
            }
            return true;
        } catch (const winrt::hresult_error& e) {
            std::printf("[DIAG] WGC monitor capture threw 0x%08X: %ls\n",
                        static_cast<unsigned>(e.code()), e.message().c_str());
            StopRecording();
            return false;
        }
    }

    void StopRecording() {
        recording_.store(false);
        if (framePool_ && token_) {
            try { framePool_.FrameArrived(token_); } catch (...) {}
            token_ = {};
        }
        if (session_) {
            try { session_.Close(); } catch (...) {}
            session_ = nullptr;
        }
        if (framePool_) {
            try { framePool_.Close(); } catch (...) {}
            framePool_ = nullptr;
        }
        item_ = nullptr;
    }

    std::vector<RoiFrame> ExtractRoiFrames(const RECT& windowScreenRect, int marginPx = 36) {
        std::lock_guard lock(mtx_);
        std::vector<RoiFrame> out;
        if (frames_.empty()) return out;

        D3D11_TEXTURE2D_DESC firstDesc{};
        frames_[0].texture->GetDesc(&firstDesc);
        uint32_t texW = firstDesc.Width;
        uint32_t texH = firstDesc.Height;

        int rx0 = std::clamp(static_cast<int>(windowScreenRect.left - monBounds_.left) - marginPx, 0, static_cast<int>(texW - 1));
        int ry0 = std::clamp(static_cast<int>(windowScreenRect.top - monBounds_.top) - marginPx, 0, static_cast<int>(texH - 1));
        int rx1 = std::clamp(static_cast<int>(windowScreenRect.right - monBounds_.left) + marginPx, rx0 + 1, static_cast<int>(texW));
        int ry1 = std::clamp(static_cast<int>(windowScreenRect.bottom - monBounds_.top) + marginPx, ry0 + 1, static_cast<int>(texH));

        uint32_t roiW = static_cast<uint32_t>(rx1 - rx0);
        uint32_t roiH = static_cast<uint32_t>(ry1 - ry0);
        if (roiW < 16 || roiH < 16) return out;

        D3D11_TEXTURE2D_DESC stDesc{};
        stDesc.Width = roiW;
        stDesc.Height = roiH;
        stDesc.MipLevels = 1;
        stDesc.ArraySize = 1;
        stDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        stDesc.SampleDesc.Count = 1;
        stDesc.Usage = D3D11_USAGE_STAGING;
        stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

        winrt::com_ptr<ID3D11Texture2D> staging;
        if (FAILED(d3d_.device->CreateTexture2D(&stDesc, nullptr, staging.put()))) return out;

        D3D11_BOX box{ static_cast<UINT>(rx0), static_cast<UINT>(ry0), 0, static_cast<UINT>(rx1), static_cast<UINT>(ry1), 1 };

        out.reserve(frames_.size());
        for (const auto& gf : frames_) {
            d3d_.context->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, gf.texture.get(), 0, &box);
            D3D11_MAPPED_SUBRESOURCE mapped{};
            if (FAILED(d3d_.context->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) continue;

            RoiFrame rf{};
            rf.acquiredMs = gf.acquiredMs;
            rf.dwmPresentMs = gf.dwmPresentMs;
            rf.width = roiW;
            rf.height = roiH;
            rf.bgra.resize(static_cast<size_t>(roiW) * static_cast<size_t>(roiH) * 4);
            for (uint32_t y = 0; y < roiH; ++y) {
                const uint8_t* srcRow = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
                uint8_t* dstRow = rf.bgra.data() + static_cast<size_t>(y) * roiW * 4;
                std::memcpy(dstRow, srcRow, static_cast<size_t>(roiW) * 4);
            }
            d3d_.context->Unmap(staging.get(), 0);
            out.push_back(std::move(rf));
        }

        if (out.size() >= 2) {
            const auto& base = out[0].bgra;
            int winX0 = std::clamp(static_cast<int>(windowScreenRect.left - monBounds_.left) - rx0, 0, static_cast<int>(roiW - 1));
            int winY0 = std::clamp(static_cast<int>(windowScreenRect.top - monBounds_.top) - ry0, 0, static_cast<int>(roiH - 1));
            int winX1 = std::clamp(static_cast<int>(windowScreenRect.right - monBounds_.left) - rx0, winX0 + 1, static_cast<int>(roiW));
            int winY1 = std::clamp(static_cast<int>(windowScreenRect.bottom - monBounds_.top) - ry0, winY0 + 1, static_cast<int>(roiH));
            int winW = winX1 - winX0;
            int winH = winY1 - winY0;
            int coreX0 = winX0 + winW / 5;
            int coreX1 = winX1 - winW / 5;
            int coreY0 = winY0 + winH / 5;
            int coreY1 = winY1 - winH / 5;

            for (size_t i = 1; i < out.size(); ++i) {
                auto& f = out[i];
                uint64_t totalPx = 0, totalDiff = 0;
                uint64_t borderPx = 0, borderDiff = 0;
                uint64_t corePx = 0, coreDiff = 0, coreBlackDiff = 0;

                for (uint32_t y = 0; y < roiH; y += 2) {
                    for (uint32_t x = 0; x < roiW; x += 2) {
                        size_t idx = (static_cast<size_t>(y) * roiW + x) * 4;
                        int db = std::abs(static_cast<int>(f.bgra[idx + 0]) - static_cast<int>(base[idx + 0]));
                        int dg = std::abs(static_cast<int>(f.bgra[idx + 1]) - static_cast<int>(base[idx + 1]));
                        int dr = std::abs(static_cast<int>(f.bgra[idx + 2]) - static_cast<int>(base[idx + 2]));
                        bool changed = (dr + dg + db) > 24;

                        totalPx++;
                        if (changed) totalDiff++;

                        int ix = static_cast<int>(x), iy = static_cast<int>(y);
                        bool inCore = (ix >= coreX0 && ix < coreX1 && iy >= coreY0 && iy < coreY1);
                        bool inBorderBand = (ix >= winX0 - 16 && ix < winX1 + 16 && iy >= winY0 - 16 && iy < winY1 + 16) &&
                                            !(ix >= winX0 + 16 && ix < winX1 - 16 && iy >= winY0 + 40 && iy < winY1 - 16);

                        if (inBorderBand) {
                            borderPx++;
                            if (changed) borderDiff++;
                        }
                        if (inCore) {
                            corePx++;
                            if (changed) {
                                coreDiff++;
                                if (f.bgra[idx + 0] < 14 && f.bgra[idx + 1] < 14 && f.bgra[idx + 2] < 14) {
                                    coreBlackDiff++;
                                }
                            }
                        }
                    }
                }
                f.totalDiffPct = totalPx ? (100.0 * totalDiff / totalPx) : 0.0;
                f.borderDiffPct = borderPx ? (100.0 * borderDiff / borderPx) : 0.0;
                f.interiorDiffPct = corePx ? (100.0 * coreDiff / corePx) : 0.0;
                f.interiorBlackPct = corePx ? (100.0 * coreBlackDiff / corePx) : 0.0;
            }
        }
        return out;
    }

    ~MonitorWgcRecorder() { StopRecording(); }

private:
    SharedD3D& d3d_;
    RECT monBounds_{};
    uint32_t monW_ = 0;
    uint32_t monH_ = 0;
    size_t maxFrames_ = 90;

    wgc::GraphicsCaptureItem item_{ nullptr };
    wgc::Direct3D11CaptureFramePool framePool_{ nullptr };
    wgc::GraphicsCaptureSession session_{ nullptr };
    winrt::event_token token_{};
    std::atomic<bool> recording_{ false };
    std::mutex mtx_;
    std::vector<CapturedGpuFrame> frames_;
};

std::vector<MonitorOutput> EnumerateOutputs() {
    std::vector<MonitorOutput> result;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hMon, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto* list = reinterpret_cast<std::vector<MonitorOutput>*>(lp);
        MONITORINFO mi{ sizeof(mi) };
        if (GetMonitorInfoW(hMon, &mi)) {
            MonitorOutput mo{};
            mo.index = static_cast<int>(list->size());
            mo.hmon = hMon;
            mo.bounds = mi.rcMonitor;
            mo.width = static_cast<uint32_t>(mo.bounds.right - mo.bounds.left);
            mo.height = static_cast<uint32_t>(mo.bounds.bottom - mo.bounds.top);
            list->push_back(mo);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&result));
    return result;
}

int FindMonitorForRect(const std::vector<MonitorOutput>& mons, const RECT& r) {
    LONG cx = (r.left + r.right) / 2;
    LONG cy = (r.top + r.bottom) / 2;
    for (size_t i = 0; i < mons.size(); ++i) {
        if (cx >= mons[i].bounds.left && cx < mons[i].bounds.right &&
            cy >= mons[i].bounds.top && cy < mons[i].bounds.bottom) {
            return static_cast<int>(i);
        }
    }
    return 0;
}

bool SaveBgraPng(const std::filesystem::path& path, const uint8_t* bgra, uint32_t w, uint32_t h) {
    winrt::com_ptr<IWICImagingFactory> factory;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(factory.put())))) {
        return false;
    }
    winrt::com_ptr<IWICStream> stream;
    if (FAILED(factory->CreateStream(stream.put()))) return false;
    if (FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;

    winrt::com_ptr<IWICBitmapEncoder> encoder;
    if (FAILED(factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, encoder.put()))) return false;
    if (FAILED(encoder->Initialize(stream.get(), WICBitmapEncoderNoCache))) return false;

    winrt::com_ptr<IWICBitmapFrameEncode> frame;
    if (FAILED(encoder->CreateNewFrame(frame.put(), nullptr))) return false;
    if (FAILED(frame->Initialize(nullptr))) return false;
    if (FAILED(frame->SetSize(w, h))) return false;

    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(frame->SetPixelFormat(&fmt))) return false;
    if (FAILED(frame->WritePixels(h, w * 4, w * h * 4, const_cast<BYTE*>(bgra)))) return false;
    if (FAILED(frame->Commit())) return false;
    if (FAILED(encoder->Commit())) return false;
    return true;
}

bool SaveFilmstripPng(const std::filesystem::path& path,
                      const std::string& headerTitle,
                      const std::vector<RoiFrame>& allFrames,
                      double triggerMs,
                      double firstPlayMs) {
    if (allFrames.empty()) return false;

    std::vector<size_t> picks;
    picks.push_back(0);
    size_t firstChanged = 1;
    bool foundChange = false;
    for (size_t i = 1; i < allFrames.size(); ++i) {
        if (allFrames[i].totalDiffPct >= 2.5 || allFrames[i].borderDiffPct >= 3.5 || allFrames[i].interiorBlackPct >= 20.0) {
            firstChanged = i;
            foundChange = true;
            break;
        }
    }
    if (!foundChange && firstPlayMs > 0.0) {
        for (size_t i = 1; i < allFrames.size(); ++i) {
            if (allFrames[i].dwmPresentMs >= firstPlayMs - 50.0) {
                firstChanged = i;
                break;
            }
        }
    }
    if (firstChanged > 1) picks.push_back(firstChanged - 1);
    double lastPickedDwm = -1e18;
    for (size_t i = firstChanged; i < allFrames.size() && picks.size() < 16; ++i) {
        // Deduplicate identical DWM present timestamps so all 16 tiles show distinct VSyncs
        if (std::fabs(allFrames[i].dwmPresentMs - lastPickedDwm) < 0.5) continue;
        picks.push_back(i);
        lastPickedDwm = allFrames[i].dwmPresentMs;
    }

    constexpr int kCols = 4;
    int rows = static_cast<int>((picks.size() + kCols - 1) / kCols);
    constexpr int kTileW = 420;
    constexpr int kTileImgH = 260;
    constexpr int kTileHdrH = 42;
    constexpr int kTileH = kTileImgH + kTileHdrH;
    constexpr int kPad = 8;
    constexpr int kTopBanner = 34;

    int sheetW = kCols * (kTileW + kPad) + kPad;
    int sheetH = kTopBanner + rows * (kTileH + kPad) + kPad;

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = sheetW;
    bmi.bmiHeader.biHeight = -sheetH;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    HBITMAP dib = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ oldBmp = SelectObject(memDc, dib);

    HBRUSH bgBrush = CreateSolidBrush(RGB(22, 24, 30));
    RECT fullRc{ 0, 0, sheetW, sheetH };
    FillRect(memDc, &fullRc, bgBrush);
    DeleteObject(bgBrush);

    HFONT font = CreateFontW(15, 0, 0, 0, FW_SEMIBOLD, FALSE, FALSE, FALSE,
                             DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                             CLEARTYPE_QUALITY, FIXED_PITCH, L"Consolas");
    HGDIOBJ oldFont = SelectObject(memDc, font);
    SetBkMode(memDc, TRANSPARENT);
    SetTextColor(memDc, RGB(230, 238, 250));
    RECT bannerRc{ kPad, 6, sheetW - kPad, kTopBanner };
    DrawTextA(memDc, headerTitle.c_str(), -1, &bannerRc, DT_LEFT | DT_VCENTER | DT_SINGLELINE);

    SetStretchBltMode(memDc, HALFTONE);
    for (size_t idx = 0; idx < picks.size(); ++idx) {
        size_t fi = picks[idx];
        const auto& rf = allFrames[fi];
        int col = static_cast<int>(idx % kCols);
        int row = static_cast<int>(idx / kCols);
        int x0 = kPad + col * (kTileW + kPad);
        int y0 = kTopBanner + kPad + row * (kTileH + kPad);

        bool isBlinkCandidate = (fi > 0) && (rf.totalDiffPct >= 3.0 || rf.borderDiffPct >= 4.0 || rf.interiorBlackPct >= 20.0) &&
                                (firstPlayMs > 0.0 && rf.dwmPresentMs < firstPlayMs - 1.0);
        bool isPostPlay = (firstPlayMs > 0.0 && rf.dwmPresentMs >= firstPlayMs - 1.0);

        COLORREF hdrCol = (fi == 0) ? RGB(45, 52, 66)
                        : isBlinkCandidate ? RGB(155, 32, 38)
                        : isPostPlay ? RGB(28, 92, 62)
                        : RGB(58, 64, 78);
        HBRUSH hb = CreateSolidBrush(hdrCol);
        RECT hdrRc{ x0, y0, x0 + kTileW, y0 + kTileHdrH };
        FillRect(memDc, &hdrRc, hb);
        DeleteObject(hb);

        char line1[128], line2[128];
        std::snprintf(line1, sizeof(line1), "F#%02zu  dwm=%+.1fms  acq=%+.1fms %s",
                      fi, rf.dwmPresentMs - triggerMs, rf.acquiredMs - triggerMs,
                      isBlinkCandidate ? "[PRE-PLAY!]" : (fi == 0 ? "[BASE]" : ""));
        std::snprintf(line2, sizeof(line2), "diff=%.1f%%  bdr=%.1f%%  core=%.1f%%  blk=%.1f%%",
                      rf.totalDiffPct, rf.borderDiffPct, rf.interiorDiffPct, rf.interiorBlackPct);

        SetTextColor(memDc, RGB(245, 248, 255));
        RECT r1{ x0 + 6, y0 + 2, x0 + kTileW - 6, y0 + 21 };
        RECT r2{ x0 + 6, y0 + 21, x0 + kTileW - 6, y0 + 40 };
        DrawTextA(memDc, line1, -1, &r1, DT_LEFT | DT_SINGLELINE);
        DrawTextA(memDc, line2, -1, &r2, DT_LEFT | DT_SINGLELINE);

        double scale = std::min(static_cast<double>(kTileW) / rf.width,
                                static_cast<double>(kTileImgH) / rf.height);
        int dw = std::max(1, static_cast<int>(rf.width * scale));
        int dh = std::max(1, static_cast<int>(rf.height * scale));
        int dx = x0 + (kTileW - dw) / 2;
        int dy = y0 + kTileHdrH + (kTileImgH - dh) / 2;

        BITMAPINFO srcBmi{};
        srcBmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
        srcBmi.bmiHeader.biWidth = static_cast<LONG>(rf.width);
        srcBmi.bmiHeader.biHeight = -static_cast<LONG>(rf.height);
        srcBmi.bmiHeader.biPlanes = 1;
        srcBmi.bmiHeader.biBitCount = 32;
        srcBmi.bmiHeader.biCompression = BI_RGB;

        StretchDIBits(memDc, dx, dy, dw, dh,
                      0, 0, static_cast<int>(rf.width), static_cast<int>(rf.height),
                      rf.bgra.data(), &srcBmi, DIB_RGB_COLORS, SRCCOPY);
    }

    auto* outPx = static_cast<uint8_t*>(bits);
    size_t totalBytes = static_cast<size_t>(sheetW) * static_cast<size_t>(sheetH) * 4;
    for (size_t i = 3; i < totalBytes; i += 4) {
        outPx[i] = 255;
    }

    bool ok = SaveBgraPng(path, outPx, static_cast<uint32_t>(sheetW), static_cast<uint32_t>(sheetH));

    SelectObject(memDc, oldFont);
    DeleteObject(font);
    SelectObject(memDc, oldBmp);
    DeleteObject(dib);
    DeleteDC(memDc);
    ReleaseDC(nullptr, screenDc);
    return ok;
}

struct LogLine {
    double qpcMs = -1.0;
    std::string text;
};

std::vector<LogLine> ReadWinVfxLogWindow(const std::filesystem::path& logPath, double minMs, double maxMs) {
    std::vector<LogLine> out;
    std::ifstream ifs(logPath);
    std::string line;
    while (std::getline(ifs, line)) {
        double ts = -1.0;
        if (line.rfind("[t=", 0) == 0) {
            ts = std::strtod(line.c_str() + 3, nullptr);
        }
        if (ts >= minMs && ts <= maxMs) {
            out.push_back({ ts, line });
        }
    }
    return out;
}

void WriteTimelineAndSummary(const std::filesystem::path& outDir,
                             const std::string& scenarioName,
                             const std::vector<RoiFrame>& frames,
                             const std::vector<LogLine>& logs,
                             double triggerMs) {
    double firstPlayMs = -1.0;
    for (const auto& l : logs) {
        if (l.text.find("[PLAY") != std::string::npos) {
            firstPlayMs = l.qpcMs;
            break;
        }
    }

    int prePlayChangedFrames = 0;
    int prePlayEmptyFrameHits = 0;
    int prePlayBlackRectHits = 0;
    int rawFlashSpikes = 0;

    std::ofstream ofs(outDir / (scenarioName + "_timeline.txt"));
    char hdrBuf[256];
    std::snprintf(hdrBuf, sizeof(hdrBuf), "=== Scenario: %s (trigger=%.1f ms, firstPlay=%+.1f ms) ===\n\n",
                  scenarioName.c_str(), triggerMs, firstPlayMs > 0 ? (firstPlayMs - triggerMs) : -999.0);
    ofs << hdrBuf;

    ofs << "--- WinVfx Events ---\n";
    for (const auto& l : logs) {
        char buf[64];
        std::snprintf(buf, sizeof(buf), "[%+7.1fms] ", l.qpcMs - triggerMs);
        ofs << buf << l.text << "\n";
    }

    ofs << "\n--- DWM Compositor Frames ---\n";
    bool isOpenOrRestore = (scenarioName.find("open") != std::string::npos ||
                            scenarioName.find("restore") != std::string::npos);
    bool isCloseOrMin = (scenarioName.find("close") != std::string::npos ||
                         scenarioName.find("min") != std::string::npos);
    for (size_t i = 0; i < frames.size(); ++i) {
        const auto& f = frames[i];
        // Ignore tiny <3% background console text scroll; flag real window frame / rect changes
        bool significantChange = (i > 0) && (f.totalDiffPct >= 3.0 || f.borderDiffPct >= 4.0 || f.interiorBlackPct >= 20.0);
        bool prePlay = (firstPlayMs > 0.0) && (f.dwmPresentMs < firstPlayMs - 1.0);
        // Detect a 1-2 frame raw flash on Open/Restore OR a 1-2 frame disappearance hole on Close/Min!
        bool spikeThenDrop = false;
        if (isOpenOrRestore && i > 0 && i + 2 < frames.size() && (f.totalDiffPct >= 20.0 || f.borderDiffPct >= 10.0)) {
            if (frames[i + 1].totalDiffPct < 5.0 || frames[i + 2].totalDiffPct < 5.0) {
                spikeThenDrop = true;
            }
        } else if (isCloseOrMin && i > 0 && i + 2 < frames.size() && f.interiorDiffPct >= 40.0) {
            if (frames[i + 1].interiorDiffPct < f.interiorDiffPct * 0.5 ||
                frames[i + 2].interiorDiffPct < f.interiorDiffPct * 0.5) {
                spikeThenDrop = true;
            }
        }
        bool isBlink = (significantChange && prePlay) || spikeThenDrop;
        if (isBlink) {
            prePlayChangedFrames++;
            if (spikeThenDrop && !prePlay) rawFlashSpikes++;
            if (f.interiorBlackPct >= 25.0) prePlayBlackRectHits++;
            else if (f.borderDiffPct >= 4.0 && f.interiorDiffPct < f.borderDiffPct * 0.5) prePlayEmptyFrameHits++;
        }
        char buf[256];
        std::snprintf(buf, sizeof(buf),
                      "F#%02zu  dwm=%+7.1fms  acq=%+7.1fms  diff=%5.1f%%  bdr=%5.1f%%  core=%5.1f%%  blk=%5.1f%% %s\n",
                      i, f.dwmPresentMs - triggerMs, f.acquiredMs - triggerMs,
                      f.totalDiffPct, f.borderDiffPct, f.interiorDiffPct, f.interiorBlackPct,
                      spikeThenDrop ? "<-- FLASH SPIKE!" : ((significantChange && prePlay) ? "<-- PRE-PLAY BLINK!" : ""));
        ofs << buf;
    }

    std::string verdict = (prePlayChangedFrames == 0)
        ? (firstPlayMs > 0.0 ? "CLEAN (0 blink frames)" : "CLEAN-SKIP (0 blink frames)")
        : ("BLINK DETECTED (" + std::to_string(prePlayChangedFrames) +
           " blink frames, emptyFrame=" + std::to_string(prePlayEmptyFrameHits) +
           ", blackRect=" + std::to_string(prePlayBlackRectHits) +
           ", rawSpike=" + std::to_string(rawFlashSpikes) + ")");
    ofs << "\nVERDICT: " << verdict << "\n";

    std::printf("[RESULT] %-28s | %s | play=%+.1fms | frames=%zu\n",
                scenarioName.c_str(), verdict.c_str(),
                firstPlayMs > 0 ? (firstPlayMs - triggerMs) : -999.0, frames.size());

    std::string header = scenarioName + " | " + verdict;
    SaveFilmstripPng(outDir / (scenarioName + ".png"), header, frames, triggerMs, firstPlayMs);
}

int RunDummySteam() {
    WNDCLASSEXW wc{ sizeof(wc) };
    wc.lpfnWndProc = [](HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) -> LRESULT {
        static bool s_ready = false;
        switch (msg) {
        case WM_CREATE:
            SetTimer(hwnd, 1, 90, nullptr);
            return 0;
        case WM_SIZE:
            if (wp == SIZE_MINIMIZED) {
                s_ready = false;
            } else if (wp == SIZE_RESTORED || wp == SIZE_MAXIMIZED) {
                s_ready = false;
                SetTimer(hwnd, 1, 90, nullptr);
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        case WM_TIMER:
            if (wp == 1) {
                KillTimer(hwnd, 1);
                s_ready = true;
                InvalidateRect(hwnd, nullptr, TRUE);
            }
            return 0;
        case WM_PAINT: {
            PAINTSTRUCT ps{};
            HDC hdc = BeginPaint(hwnd, &ps);
            RECT rc{};
            GetClientRect(hwnd, &rc);
            HBRUSH b = CreateSolidBrush(s_ready ? RGB(27, 40, 56) : RGB(0, 0, 0));
            FillRect(hdc, &rc, b);
            DeleteObject(b);
            if (s_ready) {
                RECT hdr{ 0, 0, rc.right, 48 };
                HBRUSH hb = CreateSolidBrush(RGB(23, 29, 37));
                FillRect(hdc, &hdr, hb);
                DeleteObject(hb);
                SetBkMode(hdc, TRANSPARENT);
                SetTextColor(hdc, RGB(102, 192, 244));
                DrawTextW(hdc, L"STEAM SIM (SDL_app borderless - black surface on first 90ms)", -1, &rc, DT_CENTER | DT_VCENTER | DT_SINGLELINE);
            }
            EndPaint(hwnd, &ps);
            return 0;
        }
        case WM_DESTROY:
            PostQuitMessage(0);
            return 0;
        }
        return DefWindowProcW(hwnd, msg, wp, lp);
    };
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"SDL_app";
    RegisterClassExW(&wc);

    DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU | WS_THICKFRAME;
    HWND hwnd = CreateWindowExW(WS_EX_APPWINDOW, L"SDL_app", L"WinVfx SteamSim",
                                style, 220, 140, 900, 600, nullptr, nullptr, wc.hInstance, nullptr);
    ShowWindow(hwnd, SW_SHOW);
    UpdateWindow(hwnd);

    MSG msg{};
    while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    return 0;
}

HWND FindTopWindowByProcAndClass(const std::wstring& procLower, const std::wstring& classContains,
                                 const std::vector<HWND>& exclude = {}) {
    struct Ctx {
        std::wstring procLower;
        std::wstring classContains;
        const std::vector<HWND>* exclude;
        HWND found = nullptr;
    } ctx{ procLower, classContains, &exclude, nullptr };

    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        for (HWND ex : *c->exclude) if (ex == h) return TRUE;
        if (!IsWindowVisible(h) && !IsIconic(h)) return TRUE;
        if (GetWindow(h, GW_OWNER) != nullptr) return TRUE;
        if (!c->classContains.empty()) {
            std::wstring cls = GetClassNameStr(h);
            if (cls.find(c->classContains) == std::wstring::npos) return TRUE;
        }
        if (!c->procLower.empty()) {
            std::wstring p = GetProcNameLower(h);
            if (p != c->procLower) return TRUE;
        }
        RECT r{};
        GetWindowRect(h, &r);
        if (!IsIconic(h) && ((r.right - r.left) < 150 || (r.bottom - r.top) < 100)) return TRUE;
        c->found = h;
        return FALSE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.found;
}

std::vector<HWND> CollectExistingWindowsByProc(const std::wstring& procLower) {
    std::vector<HWND> out;
    struct Ctx { std::wstring proc; std::vector<HWND>* out; } ctx{ procLower, &out };
    EnumWindows([](HWND h, LPARAM lp) -> BOOL {
        auto* c = reinterpret_cast<Ctx*>(lp);
        if (GetProcNameLower(h) == c->proc) c->out->push_back(h);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return out;
}

struct PendingScenario {
    std::string name;
    std::vector<RoiFrame> frames;
    double triggerMs = 0.0;
    double minLogMs = 0.0;
    double maxLogMs = 0.0;
};

void RunRestoreCapture(SharedD3D& d3d,
                       const std::vector<MonitorOutput>& mons,
                       std::vector<PendingScenario>& pending,
                       HWND hwnd,
                       const std::string& label,
                       int expectedMonIdx) {
    RECT restoreRect{};
    WINDOWPLACEMENT wp{ sizeof(wp) };
    if (GetWindowPlacement(hwnd, &wp)) {
        restoreRect = wp.rcNormalPosition;
    }
    int monIdx = (expectedMonIdx >= 0 && expectedMonIdx < static_cast<int>(mons.size()))
        ? expectedMonIdx
        : FindMonitorForRect(mons, restoreRect);

    MonitorWgcRecorder rec(d3d);
    if (!rec.StartRecording(mons[monIdx], 100)) return;

    Sleep(60);
    double tTrigger = QpcNowMs();
    ShowWindowAsync(hwnd, SW_RESTORE);
    Sleep(750);
    rec.StopRecording();

    RECT actualRect{};
    if (!GetDwmBounds(hwnd, actualRect)) actualRect = restoreRect;
    auto frames = rec.ExtractRoiFrames(actualRect, 36);
    pending.push_back({ label, std::move(frames), tTrigger, tTrigger - 80.0, tTrigger + 900.0 });
}

void RunMinimizeCapture(SharedD3D& d3d,
                        const std::vector<MonitorOutput>& mons,
                        std::vector<PendingScenario>& pending,
                        HWND hwnd,
                        const std::string& label) {
    RECT beforeRect{};
    if (!GetDwmBounds(hwnd, beforeRect)) return;
    int monIdx = FindMonitorForRect(mons, beforeRect);

    MonitorWgcRecorder rec(d3d);
    if (!rec.StartRecording(mons[monIdx], 100)) return;

    Sleep(60);
    double tTrigger = QpcNowMs();
    ShowWindowAsync(hwnd, SW_MINIMIZE);
    Sleep(650);
    rec.StopRecording();

    auto frames = rec.ExtractRoiFrames(beforeRect, 36);
    pending.push_back({ label, std::move(frames), tTrigger, tTrigger - 80.0, tTrigger + 800.0 });
}

void RunCloseCapture(SharedD3D& d3d,
                     const std::vector<MonitorOutput>& mons,
                     std::vector<PendingScenario>& pending,
                     HWND hwnd,
                     const std::string& label) {
    RECT beforeRect{};
    if (!GetDwmBounds(hwnd, beforeRect)) return;
    int monIdx = FindMonitorForRect(mons, beforeRect);

    MonitorWgcRecorder rec(d3d);
    if (!rec.StartRecording(mons[monIdx], 100)) return;

    Sleep(60);
    double tTrigger = QpcNowMs();
    PostMessageW(hwnd, WM_CLOSE, 0, 0);
    Sleep(650);
    rec.StopRecording();

    auto frames = rec.ExtractRoiFrames(beforeRect, 36);
    pending.push_back({ label, std::move(frames), tTrigger, tTrigger - 80.0, tTrigger + 800.0 });
}

} // namespace

int main(int argc, char** argv) {
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--dummy-steam") == 0) {
            return RunDummySteam();
        }
    }

    std::filesystem::path outDir = std::filesystem::current_path() / "diag_out";
    bool runNotepad = true;
    bool runSteamSim = true;
    bool runRealSteam = true;
    bool runCalc = false;

    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--out") == 0 && i + 1 < argc) {
            outDir = argv[++i];
        } else if (std::strcmp(argv[i], "--only") == 0 && i + 1 < argc) {
            std::string s = argv[++i];
            runNotepad = (s == "notepad");
            runSteamSim = (s == "steam-sim");
            runRealSteam = (s == "steam");
            runCalc = (s == "calc");
        } else if (std::strcmp(argv[i], "--with-calc") == 0) {
            runCalc = true;
        }
    }
    std::filesystem::create_directories(outDir);

    SharedD3D d3d;
    if (!d3d.Init()) {
        std::printf("[DIAG] Failed to init D3D11/WGC.\n");
        return 1;
    }

    auto mons = EnumerateOutputs();
    std::printf("[DIAG] Borderless WGC=%d | Detected %zu monitor(s):\n", d3d.borderless ? 1 : 0, mons.size());
    for (const auto& m : mons) {
        std::printf("       Monitor %d: (%ld,%ld)-(%ld,%ld) %ux%u\n",
                    m.index, m.bounds.left, m.bounds.top, m.bounds.right, m.bounds.bottom, m.width, m.height);
    }
    if (mons.empty()) return 1;

    wchar_t exePath[MAX_PATH]{};
    GetModuleFileNameW(nullptr, exePath, MAX_PATH);
    auto exeDir = std::filesystem::path(exePath).parent_path();
    auto winvfxExe = exeDir / "WinVfx.exe";
    auto logPath = outDir / "winvfx_diag.log";

    HWND existingTray = FindWindowW(L"WinVfxTrayClass", nullptr);
    if (existingTray) {
        std::printf("[DIAG] Closing existing WinVfx.exe tray instance cleanly for diagnostic capture...\n");
        PostMessageW(existingTray, WM_CLOSE, 0, 0);
        for (int w = 0; w < 30 && FindWindowW(L"WinVfxTrayClass", nullptr) != nullptr; ++w) {
            Sleep(100);
        }
        Sleep(250);
    }

    PROCESS_INFORMATION vfxPi{};
    bool launchedVfx = false;
    {
        std::wstring cmd = L"\"" + winvfxExe.wstring() + L"\" --allow-capture-overlay --diag-log \"" + logPath.wstring() + L"\"";
        STARTUPINFOW si{ sizeof(si) };
        std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
        cmdBuf.push_back(L'\0');
        if (!CreateProcessW(nullptr, cmdBuf.data(), nullptr, nullptr, FALSE, 0, nullptr, exeDir.c_str(), &si, &vfxPi)) {
            std::printf("[DIAG] Failed to launch WinVfx.exe (%lu)\n", GetLastError());
            return 1;
        }
        launchedVfx = true;
        std::printf("[DIAG] Launched WinVfx.exe (pid=%lu), waiting 1500ms for hook + WGC warmup...\n", vfxPi.dwProcessId);
        Sleep(1500);
    }

    auto shutdownVfx = [&]() {
        if (launchedVfx) {
            HWND tray = FindWindowW(L"WinVfxTrayClass", nullptr);
            if (tray) PostMessageW(tray, WM_CLOSE, 0, 0);
            if (WaitForSingleObject(vfxPi.hProcess, 3000) == WAIT_TIMEOUT) {
                TerminateProcess(vfxPi.hProcess, 0);
            }
            CloseHandle(vfxPi.hProcess);
            CloseHandle(vfxPi.hThread);
            launchedVfx = false;
        }
    };

    std::vector<PendingScenario> pendingReports;

    // 1. REAL WIN11 NOTEPAD: Open (record ALL monitors simultaneously so whichever monitor it opens on is captured!)
    if (runNotepad) {
        auto beforeNotepads = CollectExistingWindowsByProc(L"notepad.exe");
        std::vector<std::unique_ptr<MonitorWgcRecorder>> openRecs;
        for (const auto& m : mons) {
            auto r = std::make_unique<MonitorWgcRecorder>(d3d);
            r->StartRecording(m, 140);
            openRecs.push_back(std::move(r));
        }
        Sleep(60);
        double tLaunch = QpcNowMs();

        STARTUPINFOW nsi{ sizeof(nsi) };
        PROCESS_INFORMATION npi{};
        wchar_t npCmd[] = L"notepad.exe";
        CreateProcessW(nullptr, npCmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &nsi, &npi);

        HWND npHwnd = nullptr;
        for (int wait = 0; wait < 90; ++wait) {
            Sleep(20);
            npHwnd = FindTopWindowByProcAndClass(L"notepad.exe", L"Notepad", beforeNotepads);
            if (npHwnd && IsWindowVisible(npHwnd)) {
                DWORD cl = 0;
                DwmGetWindowAttribute(npHwnd, DWMWA_CLOAKED, &cl, sizeof(cl));
                if (cl == 0) break;
            }
        }
        Sleep(550);
        for (auto& r : openRecs) r->StopRecording();

        if (npHwnd) {
            RECT npRect{};
            GetDwmBounds(npHwnd, npRect);
            int actualOpenMon = FindMonitorForRect(mons, npRect);
            std::printf("[DIAG] Notepad HWND=0x%p class=%ls style=0x%llX exStyle=0x%llX rect=(%ld,%ld,%ld,%ld) mon=%d\n",
                        npHwnd, GetClassNameStr(npHwnd).c_str(),
                        static_cast<unsigned long long>(GetWindowLongPtrW(npHwnd, GWL_STYLE)),
                        static_cast<unsigned long long>(GetWindowLongPtrW(npHwnd, GWL_EXSTYLE)),
                        npRect.left, npRect.top, npRect.right, npRect.bottom, actualOpenMon);
            {
                auto frames = openRecs[actualOpenMon]->ExtractRoiFrames(npRect, 36);
                pendingReports.push_back({ "01_notepad_open_mon" + std::to_string(actualOpenMon), std::move(frames), tLaunch, tLaunch - 50.0, tLaunch + 2200.0 });
            }
            openRecs.clear();

            // Wait for Open animation to finish and WGC to cache a crisp frame
            Sleep(900);
            RunMinimizeCapture(d3d, mons, pendingReports, npHwnd, "02_notepad_min_1_mon" + std::to_string(actualOpenMon));
            Sleep(500);
            RunRestoreCapture(d3d, mons, pendingReports, npHwnd, "03_notepad_restore_1_mon" + std::to_string(actualOpenMon), actualOpenMon);
            Sleep(800);
            ShowWindowAsync(npHwnd, SW_MINIMIZE);
            Sleep(700);
            RunRestoreCapture(d3d, mons, pendingReports, npHwnd, "04_notepad_restore_2_mon" + std::to_string(actualOpenMon), actualOpenMon);

            if (mons.size() >= 2) {
                int otherMon = (actualOpenMon == 0) ? 1 : 0;
                const auto& om = mons[otherMon];
                int w = std::min<int>(900, static_cast<int>(om.width) - 200);
                int h = std::min<int>(650, static_cast<int>(om.height) - 200);
                SetWindowPos(npHwnd, nullptr, om.bounds.left + 140, om.bounds.top + 100, w, h, SWP_NOZORDER);
                Sleep(700);
                ShowWindowAsync(npHwnd, SW_MINIMIZE);
                Sleep(700);
                RunRestoreCapture(d3d, mons, pendingReports, npHwnd, "05_notepad_restore_1_mon" + std::to_string(otherMon), otherMon);
            }

            Sleep(600);
            RunCloseCapture(d3d, mons, pendingReports, npHwnd, "05b_notepad_close");
        } else {
            std::printf("[DIAG] Could not find newly launched Notepad window.\n");
        }
        if (npi.hProcess) { CloseHandle(npi.hProcess); CloseHandle(npi.hThread); }
    }

    // 2. REAL STEAM (if open)
    if (runRealSteam) {
        HWND steamHwnd = FindTopWindowByProcAndClass(L"steamwebhelper.exe", L"SDL_app");
        if (!steamHwnd) steamHwnd = FindTopWindowByProcAndClass(L"", L"SDL_app");
        if (steamHwnd) {
            RECT sr{};
            GetDwmBounds(steamHwnd, sr);
            std::printf("[DIAG] Real Steam HWND=0x%p proc=%ls class=%ls style=0x%llX exStyle=0x%llX iconic=%d rect=(%ld,%ld,%ld,%ld)\n",
                        steamHwnd, GetProcNameLower(steamHwnd).c_str(), GetClassNameStr(steamHwnd).c_str(),
                        static_cast<unsigned long long>(GetWindowLongPtrW(steamHwnd, GWL_STYLE)),
                        static_cast<unsigned long long>(GetWindowLongPtrW(steamHwnd, GWL_EXSTYLE)),
                        IsIconic(steamHwnd) ? 1 : 0, sr.left, sr.top, sr.right, sr.bottom);
            if (IsIconic(steamHwnd)) {
                RunRestoreCapture(d3d, mons, pendingReports, steamHwnd, "06_real_steam_restore_1", -1);
                Sleep(800);
            } else {
                Sleep(600);
                RunMinimizeCapture(d3d, mons, pendingReports, steamHwnd, "06_real_steam_min_1");
                Sleep(600);
                RunRestoreCapture(d3d, mons, pendingReports, steamHwnd, "07_real_steam_restore_1", -1);
            }
        } else {
            std::printf("[DIAG] Real Steam window (SDL_app) not currently open — skipping real Steam test.\n");
        }
    }

    // 3. SYNTHETIC STEAM-SIM (borderless SDL_app without WS_CAPTION + 90ms black surface)
    if (runSteamSim) {
        MonitorWgcRecorder simOpenRec(d3d);
        bool simOpenOk = simOpenRec.StartRecording(mons[0], 140);
        Sleep(60);
        double tSim = QpcNowMs();

        std::wstring simCmd = L"\"" + std::wstring(exePath) + L"\" --dummy-steam";
        std::vector<wchar_t> simBuf(simCmd.begin(), simCmd.end());
        simBuf.push_back(L'\0');
        STARTUPINFOW ssi{ sizeof(ssi) };
        PROCESS_INFORMATION spi{};
        CreateProcessW(nullptr, simBuf.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &ssi, &spi);

        HWND simHwnd = nullptr;
        for (int wait = 0; wait < 70; ++wait) {
            Sleep(20);
            simHwnd = FindWindowW(L"SDL_app", L"WinVfx SteamSim");
            if (simHwnd && IsWindowVisible(simHwnd)) {
                DWORD cl = 0;
                DwmGetWindowAttribute(simHwnd, DWMWA_CLOAKED, &cl, sizeof(cl));
                if (cl == 0) break;
            }
        }
        Sleep(550);
        if (simOpenOk) simOpenRec.StopRecording();

        if (simHwnd) {
            RECT sr{};
            GetDwmBounds(simHwnd, sr);
            if (simOpenOk) {
                auto frames = simOpenRec.ExtractRoiFrames(sr, 36);
                pendingReports.push_back({ "08_steamsim_open", std::move(frames), tSim, tSim - 50.0, tSim + 2000.0 });
            }
            Sleep(850);
            ShowWindowAsync(simHwnd, SW_MINIMIZE);
            Sleep(700);
            RunRestoreCapture(d3d, mons, pendingReports, simHwnd, "09_steamsim_restore_1", 0);
            Sleep(600);
            RunCloseCapture(d3d, mons, pendingReports, simHwnd, "10_steamsim_close");
        }
        if (spi.hProcess) {
            if (WaitForSingleObject(spi.hProcess, 1500) == WAIT_TIMEOUT) TerminateProcess(spi.hProcess, 0);
            CloseHandle(spi.hProcess);
            CloseHandle(spi.hThread);
        }
    }

    // 4. REAL WIN11 UWP CALCULATOR (ApplicationFrameWindow)
    if (runCalc) {
        auto beforeCalcs = CollectExistingWindowsByProc(L"applicationframehost.exe");
        std::vector<std::unique_ptr<MonitorWgcRecorder>> openRecs;
        for (const auto& m : mons) {
            auto r = std::make_unique<MonitorWgcRecorder>(d3d);
            r->StartRecording(m, 140);
            openRecs.push_back(std::move(r));
        }
        Sleep(60);
        double tLaunch = QpcNowMs();

        STARTUPINFOW csi{ sizeof(csi) };
        PROCESS_INFORMATION cpi{};
        wchar_t calcCmd[] = L"calc.exe";
        CreateProcessW(nullptr, calcCmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &csi, &cpi);

        HWND calcHwnd = nullptr;
        for (int wait = 0; wait < 100; ++wait) {
            Sleep(20);
            // Find ApplicationFrameWindow whose title contains "Calculator"
            struct CalcFind { const std::vector<HWND>* ex; HWND found = nullptr; } cf{ &beforeCalcs, nullptr };
            EnumWindows([](HWND h, LPARAM lp) -> BOOL {
                auto* c = reinterpret_cast<CalcFind*>(lp);
                for (HWND e : *c->ex) if (e == h) return TRUE;
                if (!IsWindowVisible(h)) return TRUE;
                if (GetClassNameStr(h) != L"ApplicationFrameWindow") return TRUE;
                wchar_t title[128]{};
                GetWindowTextW(h, title, 128);
                if (wcsstr(title, L"Calculator") != nullptr) {
                    c->found = h;
                    return FALSE;
                }
                return TRUE;
            }, reinterpret_cast<LPARAM>(&cf));
            if (cf.found) {
                DWORD cl = 0;
                DwmGetWindowAttribute(cf.found, DWMWA_CLOAKED, &cl, sizeof(cl));
                if (cl == 0) {
                    calcHwnd = cf.found;
                    break;
                }
            }
        }
        Sleep(600);
        for (auto& r : openRecs) r->StopRecording();

        if (calcHwnd) {
            RECT cr{};
            GetDwmBounds(calcHwnd, cr);
            int actualMon = FindMonitorForRect(mons, cr);
            std::printf("[DIAG] Calc HWND=0x%p proc=%ls class=%ls style=0x%llX exStyle=0x%llX rect=(%ld,%ld,%ld,%ld) mon=%d\n",
                        calcHwnd, GetProcNameLower(calcHwnd).c_str(), GetClassNameStr(calcHwnd).c_str(),
                        static_cast<unsigned long long>(GetWindowLongPtrW(calcHwnd, GWL_STYLE)),
                        static_cast<unsigned long long>(GetWindowLongPtrW(calcHwnd, GWL_EXSTYLE)),
                        cr.left, cr.top, cr.right, cr.bottom, actualMon);
            {
                auto frames = openRecs[actualMon]->ExtractRoiFrames(cr, 36);
                pendingReports.push_back({ "11_calc_open_mon" + std::to_string(actualMon), std::move(frames), tLaunch, tLaunch - 50.0, tLaunch + 2400.0 });
            }
            openRecs.clear();

            Sleep(900);
            RunMinimizeCapture(d3d, mons, pendingReports, calcHwnd, "12_calc_min_1");
            Sleep(500);
            RunRestoreCapture(d3d, mons, pendingReports, calcHwnd, "13_calc_restore_1", actualMon);
            Sleep(900);
            RunCloseCapture(d3d, mons, pendingReports, calcHwnd, "14_calc_close");
        } else {
            std::printf("[DIAG] Could not find newly launched Calculator window.\n");
        }
        if (cpi.hProcess) { CloseHandle(cpi.hProcess); CloseHandle(cpi.hThread); }
    }

    shutdownVfx();

    // Now that WinVfx.exe has cleanly flushed & closed winvfx_diag.log, correlate every scenario!
    std::printf("\n[DIAG] Correlating %zu captured scenario(s) with WinVfx log...\n", pendingReports.size());
    for (const auto& p : pendingReports) {
        auto logs = ReadWinVfxLogWindow(logPath, p.minLogMs, p.maxLogMs);
        WriteTimelineAndSummary(outDir, p.name, p.frames, logs, p.triggerMs);
    }
    std::printf("[DIAG] Complete! Artifacts written to: %s\n", outDir.string().c_str());
    return 0;
}
