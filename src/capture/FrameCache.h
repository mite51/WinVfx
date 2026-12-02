#pragma once

#include "capture/D3DContext.h"
#include "platform/WindowMasker.h"

#include <windows.h>
#include <d3d11_4.h>
#include <winrt/base.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <chrono>
#include <condition_variable>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace winvfx {

struct CachedSnapshot {
    winrt::com_ptr<ID3D11Texture2D> texture;
    winrt::com_ptr<ID3D11ShaderResourceView> srv;
    uint32_t width = 0;
    uint32_t height = 0;
    uint64_t frameSeq = 0;

    bool IsValid() const { return texture != nullptr && srv != nullptr && width > 0 && height > 0; }
};

class FrameCache {
public:
    FrameCache(D3DContext& d3d, const WindowMasker& masker);
    ~FrameCache();

    // Ensure a throttled background WGC session is running for hwnd (LRU capped).
    // When urgentFast=true (newly opened windows), pins MinUpdateInterval=0ms until
    // explicitly cleared via SetUrgentFast(hwnd, false) so foreground events never
    // accidentally re-throttle to 80ms while waiting for the first painted frame!
    void EnsureSession(HWND hwnd, bool isForeground, bool urgentFast = false);
    void SetUrgentFast(HWND hwnd, bool urgentFast);

    // Stop active WGC capture (e.g. on minimize) while keeping last GPU snapshot cached.
    void PauseSessionKeepSnapshot(HWND hwnd);

    // Return latest cached GPU snapshot immediately (<0.01ms).
    CachedSnapshot GetSnapshot(HWND hwnd) const;

    // Wait briefly (up to timeoutMs) for a fresh frame (used on new Open or post-Maximize).
    CachedSnapshot CaptureFreshSnapshot(HWND hwnd, uint64_t minSeqExclusive, std::chrono::milliseconds timeoutMs);

    // Capture a full-opacity snapshot of a pre-masked (LWA_ALPHA=0) newly opened window
    // using PrintWindow(PW_RENDERFULLCONTENT), cropped to DWMWA_EXTENDED_FRAME_BOUNDS.
    // Returns valid snapshot + outOpaqueRatio if painted.
    CachedSnapshot CaptureMaskedSnapshot(HWND hwnd, float* outOpaqueRatio = nullptr) const;

    // Fast diagnostic check (used only for newly opened windows) to ensure the first WGC
    // frame isn't an unpainted/transparent (alpha=0) initial DWM surface.
    float EstimateOpaqueRatio(const CachedSnapshot& snap) const;

    // Fully remove session and snapshot (after Close).
    void EvictWindow(HWND hwnd);

    // Stop all WGC sessions cleanly.
    void StopAll();

    // Prune sessions for dead windows.
    void PruneDeadWindows();

private:
    struct Entry {
        HWND hwnd = nullptr;
        winrt::Windows::Graphics::Capture::GraphicsCaptureItem item{ nullptr };
        winrt::Windows::Graphics::Capture::Direct3D11CaptureFramePool framePool{ nullptr };
        winrt::Windows::Graphics::Capture::GraphicsCaptureSession session{ nullptr };
        winrt::event_token frameToken{};
        winrt::Windows::Graphics::SizeInt32 poolSize{};
        bool sessionActive = false;
        bool urgentFast = false;

        CachedSnapshot snapshot;
        std::chrono::steady_clock::time_point lastUsed{};

        std::mutex frameMtx;
        std::condition_variable frameCv;

        void StopSession();
    };

    bool StartSessionForEntry(const std::shared_ptr<Entry>& entry, bool isForeground, bool urgentFast);
    void EvictLruSessionsUnlocked(HWND keepHwnd);

    static constexpr size_t kMaxActiveSessions = 12;

    D3DContext& d3d_;
    const WindowMasker& masker_;
    mutable std::mutex mtx_;
    std::unordered_map<HWND, std::shared_ptr<Entry>> entries_;
};

} // namespace winvfx
