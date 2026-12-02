#include "capture/FrameCache.h"
#include "common/Types.h"

#include <Windows.Graphics.Capture.Interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace winvfx {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wgdx = winrt::Windows::Graphics::DirectX;
using namespace std::chrono_literals;

void FrameCache::Entry::StopSession() {
    sessionActive = false;
    if (framePool && frameToken) {
        try { framePool.FrameArrived(frameToken); } catch (...) {}
        frameToken = {};
    }
    if (session) {
        try { session.Close(); } catch (...) {}
        session = nullptr;
    }
    if (framePool) {
        try { framePool.Close(); } catch (...) {}
        framePool = nullptr;
    }
    item = nullptr;
}

FrameCache::FrameCache(D3DContext& d3d, const WindowMasker& masker)
    : d3d_(d3d), masker_(masker) {}

FrameCache::~FrameCache() {
    StopAll();
}

bool FrameCache::StartSessionForEntry(const std::shared_ptr<Entry>& entry, bool isForeground, bool urgentFast) {
    HWND hwnd = entry->hwnd;
    if (!IsWindow(hwnd) || IsIconic(hwnd)) return false;
    if (!urgentFast && !IsWindowVisible(hwnd)) return false;

    try {
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{ nullptr };
        HRESULT hr = interop->CreateForWindow(
            hwnd,
            winrt::guid_of<ABI::Windows::Graphics::Capture::IGraphicsCaptureItem>(),
            winrt::put_abi(item));
        if (FAILED(hr) || !item) return false;

        auto size = item.Size();
        if (size.Width <= 0 || size.Height <= 0) {
            RECT r{};
            if (GetDwmBounds(hwnd, r)) {
                size.Width = r.right - r.left;
                size.Height = r.bottom - r.top;
            }
        }
        if (size.Width <= 0 || size.Height <= 0) return false;

        auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            d3d_.WinrtDevice(),
            wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
            2,
            size);

        auto session = pool.CreateCaptureSession(item);
        try { session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { session.IsBorderRequired(false); } catch (...) {}
        try { session.IncludeSecondaryWindows(true); } catch (...) {}
        try {
            auto interval = urgentFast ? 0ms : (isForeground ? 80ms : 350ms);
            session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{ interval });
        } catch (...) {}

        entry->item = std::move(item);
        entry->framePool = std::move(pool);
        entry->session = std::move(session);
        entry->poolSize = size;
        entry->sessionActive = true;

        std::weak_ptr<Entry> weakEntry = entry;
        entry->frameToken = entry->framePool.FrameArrived(
            [this, weakEntry](wgc::Direct3D11CaptureFramePool const& sender,
                              winrt::Windows::Foundation::IInspectable const&) {
                auto e = weakEntry.lock();
                if (!e || !e->sessionActive) return;

                auto frame = sender.TryGetNextFrame();
                if (!frame) return;

                // CRITICAL Phase 0 finding: never overwrite crisp cached texture while window is alpha-masked!
                if (masker_.IsMasked(e->hwnd)) return;

                auto contentSize = frame.ContentSize();
                if (contentSize.Width <= 0 || contentSize.Height <= 0) return;

                if (contentSize.Width != e->poolSize.Width || contentSize.Height != e->poolSize.Height) {
                    e->poolSize = contentSize;
                    try {
                        sender.Recreate(
                            d3d_.WinrtDevice(),
                            wgdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,
                            2,
                            contentSize);
                    } catch (...) {}
                }

                auto surface = frame.Surface();
                auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                winrt::com_ptr<ID3D11Texture2D> srcTex;
                if (FAILED(access->GetInterface(IID_PPV_ARGS(srcTex.put()))) || !srcTex) return;

                D3D11_TEXTURE2D_DESC desc{};
                srcTex->GetDesc(&desc);
                if (desc.Width == 0 || desc.Height == 0) return;

                // Copy only the active content region (handles WGC textures larger than resized window)
                uint32_t copyW = std::min<uint32_t>(desc.Width, static_cast<uint32_t>(contentSize.Width));
                uint32_t copyH = std::min<uint32_t>(desc.Height, static_cast<uint32_t>(contentSize.Height));
                if (copyW == 0 || copyH == 0) return;

                D3D11_TEXTURE2D_DESC dstDesc{};
                dstDesc.Width = copyW;
                dstDesc.Height = copyH;
                dstDesc.MipLevels = 1;
                dstDesc.ArraySize = 1;
                dstDesc.Format = desc.Format;
                dstDesc.SampleDesc.Count = 1;
                dstDesc.Usage = D3D11_USAGE_DEFAULT;
                dstDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

                winrt::com_ptr<ID3D11Texture2D> dstTex;
                if (FAILED(d3d_.Device()->CreateTexture2D(&dstDesc, nullptr, dstTex.put()))) return;

                D3D11_BOX srcBox{ 0, 0, 0, copyW, copyH, 1 };
                d3d_.Context()->CopySubresourceRegion(dstTex.get(), 0, 0, 0, 0, srcTex.get(), 0, &srcBox);

                winrt::com_ptr<ID3D11ShaderResourceView> srv;
                if (FAILED(d3d_.Device()->CreateShaderResourceView(dstTex.get(), nullptr, srv.put()))) return;

                {
                    std::lock_guard lock(e->frameMtx);
                    e->snapshot.texture = std::move(dstTex);
                    e->snapshot.srv = std::move(srv);
                    e->snapshot.width = copyW;
                    e->snapshot.height = copyH;
                    e->snapshot.frameSeq++;
                }
                e->frameCv.notify_all();
            });

        entry->session.StartCapture();
        return true;
    } catch (...) {
        entry->StopSession();
        return false;
    }
}

void FrameCache::EvictLruSessionsUnlocked(HWND keepHwnd) {
    size_t activeCount = 0;
    for (auto& [h, e] : entries_) {
        if (e->sessionActive) activeCount++;
    }
    while (activeCount > kMaxActiveSessions) {
        std::shared_ptr<Entry> oldest;
        for (auto& [h, e] : entries_) {
            if (!e->sessionActive || h == keepHwnd) continue;
            if (!oldest || e->lastUsed < oldest->lastUsed) {
                oldest = e;
            }
        }
        if (!oldest) break;
        oldest->StopSession();
        activeCount--;
    }
}

void FrameCache::EnsureSession(HWND hwnd, bool isForeground, bool urgentFast) {
    if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return;

    std::shared_ptr<Entry> entry;
    bool needStart = false;
    bool effectiveUrgent = urgentFast;
    {
        std::lock_guard lock(mtx_);
        auto it = entries_.find(hwnd);
        if (it == entries_.end()) {
            entry = std::make_shared<Entry>();
            entry->hwnd = hwnd;
            entries_.emplace(hwnd, entry);
        } else {
            entry = it->second;
        }
        entry->lastUsed = std::chrono::steady_clock::now();
        if (urgentFast) {
            entry->urgentFast = true;
        }
        effectiveUrgent = entry->urgentFast;
        needStart = !entry->sessionActive;

        // Adjust throttling if already active (NEVER downgrade while urgentFast is locked!)
        if (!needStart && entry->session) {
            try {
                auto interval = effectiveUrgent ? 0ms : (isForeground ? 80ms : 350ms);
                entry->session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{ interval });
            } catch (...) {}
        }
    }

    if (needStart) {
        StartSessionForEntry(entry, isForeground, effectiveUrgent);
        std::lock_guard lock(mtx_);
        EvictLruSessionsUnlocked(hwnd);
    }
}

void FrameCache::SetUrgentFast(HWND hwnd, bool urgentFast) {
    std::lock_guard lock(mtx_);
    auto it = entries_.find(hwnd);
    if (it == entries_.end()) return;
    it->second->urgentFast = urgentFast;
    if (it->second->sessionActive && it->second->session) {
        try {
            auto interval = urgentFast ? 0ms : 80ms;
            it->second->session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{ interval });
        } catch (...) {}
    }
}

void FrameCache::PauseSessionKeepSnapshot(HWND hwnd) {
    std::shared_ptr<Entry> entry;
    {
        std::lock_guard lock(mtx_);
        auto it = entries_.find(hwnd);
        if (it != entries_.end()) entry = it->second;
    }
    if (entry) {
        entry->StopSession();
    }
}

CachedSnapshot FrameCache::GetSnapshot(HWND hwnd) const {
    std::shared_ptr<Entry> entry;
    {
        std::lock_guard lock(mtx_);
        auto it = entries_.find(hwnd);
        if (it == entries_.end()) return {};
        entry = it->second;
    }
    std::lock_guard fLock(entry->frameMtx);
    return entry->snapshot;
}

CachedSnapshot FrameCache::CaptureFreshSnapshot(HWND hwnd, uint64_t minSeqExclusive, std::chrono::milliseconds timeoutMs) {
    EnsureSession(hwnd, true);

    std::shared_ptr<Entry> entry;
    {
        std::lock_guard lock(mtx_);
        auto it = entries_.find(hwnd);
        if (it == entries_.end()) return {};
        entry = it->second;
    }

    std::unique_lock fLock(entry->frameMtx);
    entry->frameCv.wait_for(fLock, timeoutMs, [&] {
        return entry->snapshot.frameSeq > minSeqExclusive && entry->snapshot.IsValid();
    });
    return entry->snapshot;
}

CachedSnapshot FrameCache::CaptureMaskedSnapshot(HWND hwnd, float* outOpaqueRatio) const {
    if (outOpaqueRatio) *outOpaqueRatio = 0.0f;
    if (!hwnd || !IsWindow(hwnd) || IsIconic(hwnd)) return {};

    RECT wr{}, ext{};
    if (!GetWindowRect(hwnd, &wr)) return {};
    if (!GetDwmBounds(hwnd, ext)) ext = wr;

    int fullW = wr.right - wr.left;
    int fullH = wr.bottom - wr.top;
    int cropX = std::clamp(static_cast<int>(ext.left - wr.left), 0, std::max(0, fullW - 1));
    int cropY = std::clamp(static_cast<int>(ext.top - wr.top), 0, std::max(0, fullH - 1));
    int cropW = std::clamp(static_cast<int>(ext.right - ext.left), 0, fullW - cropX);
    int cropH = std::clamp(static_cast<int>(ext.bottom - ext.top), 0, fullH - cropY);
    if (fullW < 64 || fullH < 64 || cropW < 64 || cropH < 64) return {};

    HDC screenDc = GetDC(nullptr);
    HDC memDc = CreateCompatibleDC(screenDc);
    if (!memDc) {
        if (screenDc) ReleaseDC(nullptr, screenDc);
        return {};
    }

    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = fullW;
    bmi.bmiHeader.biHeight = -fullH; // top-down BGRA
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP bmp = CreateDIBSection(memDc, &bmi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp || !bits) {
        DeleteDC(memDc);
        if (screenDc) ReleaseDC(nullptr, screenDc);
        return {};
    }

    HGDIOBJ oldObj = SelectObject(memDc, bmp);
    // Clear to transparent black first so unpainted areas read as 0
    std::memset(bits, 0, static_cast<size_t>(fullW) * static_cast<size_t>(fullH) * 4);

    BOOL ok = PrintWindow(hwnd, memDc, PW_RENDERFULLCONTENT);
    SelectObject(memDc, oldObj);

    CachedSnapshot result{};
    if (ok) {
        // Measure visible painted pixels across a 32x32 center sample + detect if GDI left alpha=0
        const uint8_t* src = static_cast<const uint8_t*>(bits);
        uint32_t sampleNonBlack = 0;
        uint32_t sampleNonZeroAlpha = 0;
        uint32_t sampleTotal = 0;

        int sx0 = cropX + std::max(0, (cropW - 64) / 2);
        int sy0 = cropY + std::max(0, (cropH - 64) / 2);
        int sx1 = std::min(cropX + cropW, sx0 + 64);
        int sy1 = std::min(cropY + cropH, sy0 + 64);
        for (int y = sy0; y < sy1; y += 2) {
            const uint8_t* row = src + static_cast<size_t>(y) * static_cast<size_t>(fullW) * 4;
            for (int x = sx0; x < sx1; x += 2) {
                uint8_t b = row[x * 4 + 0];
                uint8_t g = row[x * 4 + 1];
                uint8_t r = row[x * 4 + 2];
                uint8_t a = row[x * 4 + 3];
                sampleTotal++;
                if ((r | g | b) > 0) sampleNonBlack++;
                if (a > 16) sampleNonZeroAlpha++;
            }
        }

        float ratio = sampleTotal > 0 ? static_cast<float>(sampleNonBlack) / static_cast<float>(sampleTotal) : 0.0f;
        if (outOpaqueRatio) *outOpaqueRatio = ratio;

        if (ratio >= 0.05f) {
            // Copy cropped region into tight BGRA buffer; ensure opaque alpha=255 if GDI left alpha byte 0
            bool forceOpaqueAlpha = (sampleNonZeroAlpha == 0);
            std::vector<uint8_t> tight(static_cast<size_t>(cropW) * static_cast<size_t>(cropH) * 4);
            for (int y = 0; y < cropH; ++y) {
                const uint8_t* sRow = src + (static_cast<size_t>(cropY + y) * static_cast<size_t>(fullW) + static_cast<size_t>(cropX)) * 4;
                uint8_t* dRow = tight.data() + static_cast<size_t>(y) * static_cast<size_t>(cropW) * 4;
                std::memcpy(dRow, sRow, static_cast<size_t>(cropW) * 4);
                if (forceOpaqueAlpha) {
                    for (int x = 0; x < cropW; ++x) {
                        dRow[x * 4 + 3] = 255;
                    }
                }
            }

            D3D11_TEXTURE2D_DESC td{};
            td.Width = static_cast<UINT>(cropW);
            td.Height = static_cast<UINT>(cropH);
            td.MipLevels = 1;
            td.ArraySize = 1;
            td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            td.SampleDesc.Count = 1;
            td.Usage = D3D11_USAGE_IMMUTABLE;
            td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

            D3D11_SUBRESOURCE_DATA initData{};
            initData.pSysMem = tight.data();
            initData.SysMemPitch = static_cast<UINT>(cropW * 4);

            winrt::com_ptr<ID3D11Texture2D> tex;
            winrt::com_ptr<ID3D11ShaderResourceView> srv;
            if (SUCCEEDED(d3d_.Device()->CreateTexture2D(&td, &initData, tex.put())) &&
                SUCCEEDED(d3d_.Device()->CreateShaderResourceView(tex.get(), nullptr, srv.put()))) {
                result.texture = std::move(tex);
                result.srv = std::move(srv);
                result.width = static_cast<uint32_t>(cropW);
                result.height = static_cast<uint32_t>(cropH);
                result.frameSeq = 1;
            }
        }
    }

    DeleteObject(bmp);
    DeleteDC(memDc);
    if (screenDc) ReleaseDC(nullptr, screenDc);
    return result;
}

float FrameCache::EstimateOpaqueRatio(const CachedSnapshot& snap) const {
    if (!snap.IsValid()) return 0.0f;

    // Sample a small 32x32 patch from the center of the window (<0.05ms GPU copy)
    constexpr uint32_t kPatch = 32;
    uint32_t w = std::min<uint32_t>(kPatch, snap.width);
    uint32_t h = std::min<uint32_t>(kPatch, snap.height);
    uint32_t sx = (snap.width > w) ? (snap.width - w) / 2 : 0;
    uint32_t sy = (snap.height > h) ? (snap.height - h) / 2 : 0;

    D3D11_TEXTURE2D_DESC stDesc{};
    stDesc.Width = w;
    stDesc.Height = h;
    stDesc.MipLevels = 1;
    stDesc.ArraySize = 1;
    stDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    stDesc.SampleDesc.Count = 1;
    stDesc.Usage = D3D11_USAGE_STAGING;
    stDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    winrt::com_ptr<ID3D11Texture2D> staging;
    if (FAILED(d3d_.Device()->CreateTexture2D(&stDesc, nullptr, staging.put()))) return 1.0f;

    D3D11_BOX box{ sx, sy, 0, sx + w, sy + h, 1 };
    d3d_.Context()->CopySubresourceRegion(staging.get(), 0, 0, 0, 0, snap.texture.get(), 0, &box);

    D3D11_MAPPED_SUBRESOURCE mapped{};
    if (FAILED(d3d_.Context()->Map(staging.get(), 0, D3D11_MAP_READ, 0, &mapped))) return 1.0f;

    uint32_t visible = 0;
    uint32_t total = w * h;
    for (uint32_t y = 0; y < h; ++y) {
        const uint8_t* row = static_cast<const uint8_t*>(mapped.pData) + y * mapped.RowPitch;
        for (uint32_t x = 0; x < w; ++x) {
            uint8_t b = row[x * 4 + 0];
            uint8_t g = row[x * 4 + 1];
            uint8_t r = row[x * 4 + 2];
            uint8_t a = row[x * 4 + 3];
            // Count pixels that have non-zero opacity AND non-black content
            if (a > 16 && (r | g | b) > 0) {
                visible++;
            }
        }
    }
    d3d_.Context()->Unmap(staging.get(), 0);
    return total > 0 ? static_cast<float>(visible) / static_cast<float>(total) : 0.0f;
}

void FrameCache::EvictWindow(HWND hwnd) {
    std::shared_ptr<Entry> entry;
    {
        std::lock_guard lock(mtx_);
        auto it = entries_.find(hwnd);
        if (it != entries_.end()) {
            entry = std::move(it->second);
            entries_.erase(it);
        }
    }
    if (entry) {
        entry->StopSession();
    }
}

void FrameCache::PruneDeadWindows() {
    std::vector<std::shared_ptr<Entry>> dead;
    {
        std::lock_guard lock(mtx_);
        for (auto it = entries_.begin(); it != entries_.end(); ) {
            if (!IsWindow(it->first)) {
                dead.push_back(std::move(it->second));
                it = entries_.erase(it);
            } else {
                ++it;
            }
        }
    }
    for (auto& e : dead) {
        e->StopSession();
    }
}

void FrameCache::StopAll() {
    std::unordered_map<HWND, std::shared_ptr<Entry>> all;
    {
        std::lock_guard lock(mtx_);
        all.swap(entries_);
    }
    for (auto& [h, e] : all) {
        e->StopSession();
    }
}

} // namespace winvfx
