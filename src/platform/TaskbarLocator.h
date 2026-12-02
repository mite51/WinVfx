#pragma once

#include "common/Types.h"
#include <windows.h>
#include <atomic>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

struct IUIAutomation;

namespace winvfx {

struct TaskbarButtonInfo {
    std::wstring nameLower;
    RECT rect{};
    HMONITOR monitor = nullptr;
};

class TaskbarLocator {
public:
    TaskbarLocator() = default;
    ~TaskbarLocator();

    void Start();
    void Stop();
    void TriggerRefresh();

    // Instant (<0.01ms) lookup from cached taskbar rects + cursor/monitor fallback.
    RectF FindAnchorForWindow(const RECT& winRect,
                              const std::wstring& title,
                              const std::wstring& procName,
                              TransitionType type) const;

    // Pure helper for unit testing button matching logic
    static int ScoreButtonMatch(const std::wstring& buttonNameLower,
                                const std::wstring& titleLower,
                                const std::wstring& procLower);

private:
    void WorkerLoop();
    void ScanAllTaskbars(::IUIAutomation* uia);

    std::atomic<bool> running_{ false };
    std::atomic<bool> refreshRequested_{ false };
    std::thread worker_;
    std::mutex cvMtx_;
    std::condition_variable cv_;

    mutable std::mutex cacheMtx_;
    std::vector<TaskbarButtonInfo> buttons_;
};

} // namespace winvfx
