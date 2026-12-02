#include "platform/TaskbarLocator.h"
#include "platform/WindowFilter.h"

#include <objbase.h>
#include <oleauto.h>
#include <uiautomation.h>
#include <winrt/base.h>
#include <algorithm>
#include <chrono>

namespace winvfx {

namespace {

bool IsSystemChromeButton(const std::wstring& nameLower) {
    return nameLower == L"start" ||
           nameLower == L"search" ||
           nameLower == L"task view" ||
           nameLower == L"show desktop" ||
           nameLower == L"widgets" ||
           nameLower == L"copilot" ||
           nameLower.find(L"notification") != std::wstring::npos ||
           nameLower.find(L"system tray") != std::wstring::npos;
}

std::wstring FriendlyKeywordForProcess(const std::wstring& procLower) {
    if (procLower == L"windowsterminal.exe") return L"terminal";
    if (procLower == L"msedge.exe") return L"edge";
    if (procLower == L"chrome.exe") return L"chrome";
    if (procLower == L"firefox.exe") return L"firefox";
    if (procLower == L"explorer.exe") return L"file explorer";
    if (procLower == L"code.exe") return L"visual studio code";
    if (procLower == L"notepad.exe") return L"notepad";
    if (procLower == L"devenv.exe") return L"visual studio";
    if (procLower == L"discord.exe") return L"discord";
    if (procLower == L"spotify.exe") return L"spotify";
    if (procLower == L"slack.exe") return L"slack";
    if (procLower == L"claude.exe") return L"claude";

    // Strip .exe suffix as generic keyword
    auto pos = procLower.rfind(L".exe");
    if (pos != std::wstring::npos && pos > 0) {
        return procLower.substr(0, pos);
    }
    return procLower;
}

} // namespace

TaskbarLocator::~TaskbarLocator() {
    Stop();
}

void TaskbarLocator::Start() {
    if (running_.exchange(true)) return;
    worker_ = std::thread(&TaskbarLocator::WorkerLoop, this);
}

void TaskbarLocator::Stop() {
    if (!running_.exchange(false)) return;
    {
        std::lock_guard lock(cvMtx_);
        refreshRequested_ = true;
    }
    cv_.notify_all();
    if (worker_.joinable()) {
        worker_.join();
    }
}

void TaskbarLocator::TriggerRefresh() {
    {
        std::lock_guard lock(cvMtx_);
        refreshRequested_ = true;
    }
    cv_.notify_one();
}

void TaskbarLocator::WorkerLoop() {
    HRESULT hrCom = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    winrt::com_ptr<IUIAutomation> uia;
    CoCreateInstance(CLSID_CUIAutomation, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(uia.put()));

    while (running_.load()) {
        refreshRequested_ = false;
        if (uia) {
            ScanAllTaskbars(uia.get());
        }

        std::unique_lock lock(cvMtx_);
        cv_.wait_for(lock, std::chrono::milliseconds(1500), [this] {
            return !running_.load() || refreshRequested_.load();
        });
    }

    uia = nullptr;
    if (SUCCEEDED(hrCom)) {
        CoUninitialize();
    }
}

void TaskbarLocator::ScanAllTaskbars(IUIAutomation* uia) {
    std::vector<HWND> trays;
    if (HWND primary = FindWindowW(L"Shell_TrayWnd", nullptr)) {
        trays.push_back(primary);
    }
    HWND secondary = nullptr;
    while ((secondary = FindWindowExW(nullptr, secondary, L"Shell_SecondaryTrayWnd", nullptr)) != nullptr) {
        trays.push_back(secondary);
    }

    if (trays.empty()) return;

    VARIANT propVal{};
    propVal.vt = VT_I4;
    propVal.lVal = UIA_ButtonControlTypeId;
    winrt::com_ptr<IUIAutomationCondition> cond;
    if (FAILED(uia->CreatePropertyCondition(UIA_ControlTypePropertyId, propVal, cond.put()))) return;

    std::vector<TaskbarButtonInfo> found;
    found.reserve(48);

    for (HWND tray : trays) {
        HMONITOR mon = MonitorFromWindow(tray, MONITOR_DEFAULTTONEAREST);
        winrt::com_ptr<IUIAutomationElement> trayElem;
        if (FAILED(uia->ElementFromHandle(tray, trayElem.put())) || !trayElem) continue;

        winrt::com_ptr<IUIAutomationElementArray> buttons;
        if (FAILED(trayElem->FindAll(TreeScope_Descendants, cond.get(), buttons.put())) || !buttons) continue;

        int count = 0;
        buttons->get_Length(&count);
        for (int i = 0; i < count; ++i) {
            winrt::com_ptr<IUIAutomationElement> btn;
            if (FAILED(buttons->GetElement(i, btn.put())) || !btn) continue;

            RECT r{};
            if (FAILED(btn->get_CurrentBoundingRectangle(&r))) continue;
            int w = r.right - r.left;
            int h = r.bottom - r.top;
            if (w < 16 || h < 16 || w > 320 || h > 120) continue;

            BSTR bstr = nullptr;
            btn->get_CurrentName(&bstr);
            std::wstring nameLower = bstr ? WindowFilter::ToLower(bstr) : L"";
            if (bstr) SysFreeString(bstr);

            if (nameLower.empty() || IsSystemChromeButton(nameLower)) continue;

            found.push_back(TaskbarButtonInfo{ std::move(nameLower), r, mon });
        }
    }

    std::lock_guard lock(cacheMtx_);
    buttons_ = std::move(found);
}

int TaskbarLocator::ScoreButtonMatch(const std::wstring& buttonNameLower,
                                     const std::wstring& titleLower,
                                     const std::wstring& procLower) {
    if (buttonNameLower.empty()) return 0;

    // 1. Exact or strong title match (Windows 11 taskbar names look like "Notepad - 1 running window" or exact title)
    if (!titleLower.empty()) {
        if (buttonNameLower == titleLower) return 100;
        if (buttonNameLower.find(titleLower) != std::wstring::npos) return 85;

        // Check last segment after " - " (e.g. "foo.txt - Notepad" -> "notepad")
        auto dash = titleLower.rfind(L" - ");
        if (dash != std::wstring::npos && dash + 3 < titleLower.size()) {
            std::wstring appPart = titleLower.substr(dash + 3);
            if (appPart.size() >= 3 && buttonNameLower.find(appPart) != std::wstring::npos) {
                return 75;
            }
        }
        // Check first 16 chars of title
        if (titleLower.size() >= 6) {
            std::wstring prefix = titleLower.substr(0, std::min<size_t>(16, titleLower.size()));
            if (buttonNameLower.find(prefix) != std::wstring::npos) return 65;
        }
    }

    // 2. Process-name keyword match
    if (!procLower.empty()) {
        std::wstring kw = FriendlyKeywordForProcess(procLower);
        if (kw.size() >= 3 && buttonNameLower.find(kw) != std::wstring::npos) {
            return 60;
        }
    }

    return 0;
}

RectF TaskbarLocator::FindAnchorForWindow(const RECT& winRect,
                                          const std::wstring& title,
                                          const std::wstring& procName,
                                          TransitionType type) const {
    HMONITOR winMon = MonitorFromRect(&winRect, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{ sizeof(mi) };
    GetMonitorInfoW(winMon, &mi);

    std::wstring titleLower = WindowFilter::ToLower(title);
    std::wstring procLower = WindowFilter::ToLower(procName);

    // Search cached taskbar buttons, preferring the same monitor as the window
    int bestScore = 0;
    RECT bestRect{};
    {
        std::lock_guard lock(cacheMtx_);
        for (const auto& btn : buttons_) {
            int score = ScoreButtonMatch(btn.nameLower, titleLower, procLower);
            if (score <= 0) continue;
            if (btn.monitor == winMon) score += 25;
            if (score > bestScore) {
                bestScore = score;
                bestRect = btn.rect;
            }
        }
    }

    // For brand-new Open, if the cursor is on the same monitor and NOT inside the taskbar (e.g., Desktop / Start / Explorer launch),
    // launching out of the cursor/icon click point feels super responsive!
    if (type == TransitionType::Open) {
        POINT pt{};
        if (GetCursorPos(&pt)) {
            HMONITOR curMon = MonitorFromPoint(pt, MONITOR_DEFAULTTONEAREST);
            if (curMon == winMon) {
                bool onTaskbar = (pt.y >= mi.rcWork.bottom || pt.y <= mi.rcWork.top ||
                                  pt.x >= mi.rcWork.right || pt.x <= mi.rcWork.left);
                if (!onTaskbar || bestScore == 0) {
                    return RectF{
                        static_cast<float>(pt.x - 24),
                        static_cast<float>(pt.y - 24),
                        static_cast<float>(pt.x + 24),
                        static_cast<float>(pt.y + 24)
                    };
                }
            }
        }
    }

    if (bestScore > 0) {
        return RectF::FromRECT(bestRect);
    }

    // Clean fallback: bottom-center of the window's monitor taskbar area
    float cx = 0.5f * static_cast<float>(mi.rcMonitor.left + mi.rcMonitor.right);
    float barTop = static_cast<float>(mi.rcWork.bottom);
    float barBot = static_cast<float>(mi.rcMonitor.bottom);
    if (barBot - barTop < 16.0f) {
        barTop = static_cast<float>(mi.rcMonitor.bottom - 44);
    }
    return RectF{ cx - 24.0f, barTop + 2.0f, cx + 24.0f, barBot - 2.0f };
}

} // namespace winvfx
