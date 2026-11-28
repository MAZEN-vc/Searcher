#include "app/widget_window.hpp"

#include "app/window_backdrop.hpp"
#include "app/window_manager.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <dwmapi.h>
#include <windowsx.h>
#include <wrl.h>

#include <algorithm>
#include <cmath>
#include <cwchar>

namespace searcher {
namespace {

constexpr wchar_t kWidgetWindowClassName[] = L"SearcherWidgetWindowClass";
constexpr wchar_t kWidgetWindowTitle[] = L"Searcher Widget";
constexpr wchar_t kAllowedOriginSlash[] = L"https://searcher.localhost/";
constexpr size_t kAllowedOriginSlashLen = sizeof(kAllowedOriginSlash) / sizeof(wchar_t) - 1;

bool isAllowedOriginUrl(LPCWSTR uri) {
    return uri != nullptr && _wcsnicmp(uri, kAllowedOriginSlash, kAllowedOriginSlashLen) == 0;
}

constexpr UINT WM_APP_UI_TASK = WM_APP + 211;
constexpr UINT WM_APP_START_DRAG = WM_APP + 212;
constexpr UINT WM_APP_START_RESIZE = WM_APP + 213;

constexpr UINT_PTR kZOrderTimerId = 1;
constexpr UINT_PTR kSuspendTimerId = 2;
constexpr UINT_PTR kLowMemTimerId = 3;
constexpr UINT_PTR kDragAltPollTimerId = 4;
constexpr UINT_PTR kResizeCoalesceTimerId = 5;

constexpr int kMinWidgetWidthDip = 260;
constexpr int kMinWidgetHeightDip = 220;
constexpr int kResizeBorderHitDip = 6;
constexpr int kDragSnapThresholdDip = 7;
constexpr int kResizeSnapThresholdDip = 8;
constexpr int kSafeMarginDip = 24;

WidgetWindow* g_activeWidgetWindow = nullptr;
std::vector<WidgetWindow*> g_widgetWindows;

struct PeerEnumContext {
    HWND selfHwnd = nullptr;
    std::vector<HWND>* seenHwnds = nullptr;
    std::vector<SnapRect>* peerRects = nullptr;
};

BOOL CALLBACK enumPeerWidgetProc(HWND hwnd, LPARAM lParam) {
    auto* ctx = reinterpret_cast<PeerEnumContext*>(lParam);
    if (ctx == nullptr || hwnd == nullptr || hwnd == ctx->selfHwnd ||
        !IsWindowVisible(hwnd) || IsIconic(hwnd)) {
        return TRUE;
    }
    if (std::find(ctx->seenHwnds->begin(), ctx->seenHwnds->end(), hwnd) != ctx->seenHwnds->end()) {
        return TRUE;
    }
    wchar_t cls[64]{};
    if (GetClassNameW(hwnd, cls, 64) > 0 && wcscmp(cls, kWidgetWindowClassName) == 0) {
        RECT rc{};
        if (GetWindowRect(hwnd, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
            ctx->seenHwnds->push_back(hwnd);
            ctx->peerRects->push_back(SnapRect{rc.left, rc.top, rc.right, rc.bottom});
        }
    }
    return TRUE;
}

void snapRectSizing(WPARAM edge, RECT* rc, int snapPx, int minW, int minH) {
    if (rc == nullptr) {
        return;
    }
    HMONITOR mon = MonitorFromRect(rc, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }

    const bool isLeft = (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT);
    const bool isRight = (edge == WMSZ_RIGHT || edge == WMSZ_TOPRIGHT || edge == WMSZ_BOTTOMRIGHT);
    const bool isTop = (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT);
    const bool isBottom = (edge == WMSZ_BOTTOM || edge == WMSZ_BOTTOMLEFT || edge == WMSZ_BOTTOMRIGHT);

    if (isLeft && std::abs(rc->left - mi.rcWork.left) <= snapPx && (rc->right - mi.rcWork.left) >= minW) {
        rc->left = mi.rcWork.left;
    }
    if (isRight && std::abs(rc->right - mi.rcWork.right) <= snapPx && (mi.rcWork.right - rc->left) >= minW) {
        rc->right = mi.rcWork.right;
    }
    if (isTop && std::abs(rc->top - mi.rcWork.top) <= snapPx && (rc->bottom - mi.rcWork.top) >= minH) {
        rc->top = mi.rcWork.top;
    }
    if (isBottom && std::abs(rc->bottom - mi.rcWork.bottom) <= snapPx && (mi.rcWork.bottom - rc->top) >= minH) {
        rc->bottom = mi.rcWork.bottom;
    }
}

}  // namespace

WidgetWindow::WidgetWindow(
    HINSTANCE hInstance,
    WindowManager& mainHost,
    FileIndex& index,
    FrecencyStore& frecency,
    IndexManager& indexManager,
    SearchEngine& searchEngine,
    AppSettings& settings,
    IconCache& iconCache,
    std::wstring devUiDir)
    : hInstance_(hInstance),
      mainHost_(mainHost),
      index_(index),
      frecency_(frecency),
      indexManager_(indexManager),
      searchEngine_(searchEngine),
      settings_(settings),
      iconCache_(iconCache),
      devUiDir_(std::move(devUiDir)),
      widgetBounds_(settings.widget.bounds),
      currentSystemTheme_(mainHost.systemTheme()) {}

WidgetWindow::~WidgetWindow() {
    shutdown();
}

bool WidgetWindow::initialize() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.style = 0;
    wc.lpfnWndProc = &WidgetWindow::wndProcSetup;
    wc.hInstance = hInstance_;
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
    wc.lpszClassName = kWidgetWindowClassName;

    if (RegisterClassExW(&wc) == 0 && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) {
        return false;
    }

    const DWORD style = WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN | WS_CLIPSIBLINGS;
    const DWORD exStyle = WS_EX_TOOLWINDOW;

    hwnd_ = CreateWindowExW(
        exStyle,
        kWidgetWindowClassName,
        kWidgetWindowTitle,
        style,
        CW_USEDEFAULT,
        CW_USEDEFAULT,
        kMinWidgetWidthDip,
        kMinWidgetHeightDip,
        nullptr,
        nullptr,
        hInstance_,
        this);
    if (hwnd_ == nullptr) {
        return false;
    }

    dpi_ = GetDpiForWindow(hwnd_);
    if (dpi_ == 0) {
        dpi_ = 96;
    }

    ipcBridge_ = std::make_unique<IpcBridge>(
        *this, index_, frecency_, indexManager_, searchEngine_, settings_);

    alignmentOverlay_.initialize(hInstance_);
    applyDwmAttributes();

    g_activeWidgetWindow = this;
    if (std::find(g_widgetWindows.begin(), g_widgetWindows.end(), this) == g_widgetWindows.end()) {
        g_widgetWindows.push_back(this);
    }

    if (settings_.widget.enabled) {
        showWidget();
    } else {
        ShowWindow(hwnd_, SW_HIDE);
    }

    return true;
}

void WidgetWindow::shutdown() {
    alive_->store(false, std::memory_order_release);
    if (shuttingDown_.exchange(true)) {
        return;
    }
    quitting_ = true;

    std::erase(g_widgetWindows, this);
    if (g_activeWidgetWindow == this) {
        g_activeWidgetWindow = nullptr;
    }
    removeForegroundHook();

    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kZOrderTimerId);
        KillTimer(hwnd_, kSuspendTimerId);
        KillTimer(hwnd_, kLowMemTimerId);
        KillTimer(hwnd_, kDragAltPollTimerId);
        KillTimer(hwnd_, kResizeCoalesceTimerId);
    }
    alignmentOverlay_.destroy();

    for (auto& [tok, pending] : pendingResources_) {
        (void)tok;
        if (pending.deferral) {
            pending.deferral->Complete();
        }
    }
    pendingResources_.clear();

    if (ipcBridge_) {
        ipcBridge_->stop();
    }

    if (webview_) {
        if (hasNavStartToken_) {
            webview_->remove_NavigationStarting(navStartToken_);
            hasNavStartToken_ = false;
        }
        if (hasResToken_) {
            webview_->remove_WebResourceRequested(resToken_);
            hasResToken_ = false;
        }
        if (hasMsgToken_) {
            webview_->remove_WebMessageReceived(msgToken_);
            hasMsgToken_ = false;
        }
        if (hasNewWinToken_) {
            webview_->remove_NewWindowRequested(newWinToken_);
            hasNewWinToken_ = false;
        }
        if (hasNavDoneToken_) {
            webview_->remove_NavigationCompleted(navDoneToken_);
            hasNavDoneToken_ = false;
        }
    }

    if (controller_) {
        controller_->Close();
        controller_.Reset();
    }
    webview19_.Reset();
    webview3_.Reset();
    webview_.Reset();
    webviewEnv_.Reset();

    if (hwnd_ != nullptr && IsWindow(hwnd_)) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

void WidgetWindow::setEnabled(bool enabled) {
    settings_.widget.enabled = enabled;
    if (enabled) {
        showWidget();
    } else {
        hideWidget();
    }
}

void WidgetWindow::applyWidgetSettings(const AppSettings& next) {
    currentSystemTheme_ = mainHost_.systemTheme();

    const bool resetPos = (next.widget.bounds.x == -1 || next.widget.bounds.y == -1);
    const bool boundsChanged = (next.widget.bounds != widgetBounds_);
    const bool wasEnabled = settings_.widget.enabled;
    const bool lockChanged = (settings_.widget.locked != next.widget.locked);
    settings_.widget.enabled = next.widget.enabled;
    settings_.widget.locked = next.widget.locked;
    settings_.widget.opacity = next.widget.opacity;
    settings_.widget.sectionOrder = next.widget.sectionOrder;
    settings_.widget.sectionVisible = next.widget.sectionVisible;
    settings_.widget.sectionCollapsed = next.widget.sectionCollapsed;

    applyDwmAttributes();

    if (next.widget.enabled) {
        if (resetPos || boundsChanged) {
            widgetBounds_ = next.widget.bounds;
        }
        if (!wasEnabled || !IsWindowVisible(hwnd_)) {
            showWidget();
        } else if (resetPos || boundsChanged) {
            positionWidgetWindow();
        } else if (lockChanged) {
            layoutWebView();
        }
        settings_.widget.bounds = widgetBounds_;
    } else {
        if (wasEnabled || IsWindowVisible(hwnd_)) {
            hideWidget();
        }
        if (resetPos || boundsChanged) {
            widgetBounds_ = next.widget.bounds;
        }
        settings_.widget.bounds = widgetBounds_;
    }
}

void WidgetWindow::updateSystemTheme(const std::string& theme) {
    if (theme == currentSystemTheme_) {
        return;
    }
    currentSystemTheme_ = theme;
    applyDwmAttributes();
    if (!isWidgetVisible() || isSuspended_ || !webViewReady_) {
        pendingSyncOnShow_ = true;
        return;
    }
    if (ipcBridge_) {
        ipcBridge_->emitSystemThemeChanged(theme);
    }
}

void WidgetWindow::emitIndexStatus(const IndexStatus& st) {
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    postToUiThread([this, st]() {
        if (shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        if (!isWidgetVisible() || isSuspended_ || !webViewReady_) {
            pendingSyncOnShow_ = true;
            return;
        }
        if (ipcBridge_) {
            ipcBridge_->emitIndexStatus(st);
        }
    });
}

void WidgetWindow::emitSettingsChanged(const AppSettings& settings) {
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (!isWidgetVisible() || isSuspended_ || !webViewReady_) {
        pendingSyncOnShow_ = true;
        return;
    }
    if (ipcBridge_) {
        ipcBridge_->emitSettingsChanged(settings);
    }
}

void WidgetWindow::emitFrecencyChanged() {
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (!isWidgetVisible() || isSuspended_ || !webViewReady_) {
        pendingFrecencyOnShow_ = true;
        return;
    }
    if (ipcBridge_) {
        ipcBridge_->emitFrecencyChanged();
    }
}

void WidgetWindow::emitDrivesChanged(const std::vector<DriveInfo>& drives) {
    if (shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (!isWidgetVisible() || isSuspended_ || !webViewReady_) {
        pendingDrivesOnShow_ = drives;
        return;
    }
    if (ipcBridge_) {
        ipcBridge_->emitDrivesChanged(drives);
    }
}

bool WidgetWindow::isWidgetVisible() const {
    return hwnd_ != nullptr && IsWindowVisible(hwnd_) != FALSE;
}

void WidgetWindow::postToUiThread(std::function<void()> fn) {
    if (shuttingDown_.load(std::memory_order_acquire) || hwnd_ == nullptr) {
        return;
    }
    {
        std::lock_guard<std::mutex> lock(uiQueueMutex_);
        uiQueue_.push_back(std::move(fn));
    }
    PostMessageW(hwnd_, WM_APP_UI_TASK, 0, 0);
}

void WidgetWindow::drainUiTasks() {
    std::deque<std::function<void()>> tasks;
    {
        std::lock_guard<std::mutex> lock(uiQueueMutex_);
        tasks.swap(uiQueue_);
    }
    for (auto& fn : tasks) {
        if (fn && !shuttingDown_.load(std::memory_order_acquire)) {
            fn();
        }
    }
}

void WidgetWindow::sendToWeb(std::string_view jsonMessage) {
    if (!webview_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    std::wstring wide = utf8ToWide(jsonMessage);
    if (!wide.empty()) {
        sendToWebWide(wide);
    }
}

void WidgetWindow::sendToWebWide(const std::wstring& jsonWide) {
    if (!webview_ || shuttingDown_.load(std::memory_order_acquire) || jsonWide.empty()) {
        return;
    }
    webview_->PostWebMessageAsJson(jsonWide.c_str());
}

std::string WidgetWindow::systemTheme() const {
    return mainHost_.systemTheme();
}

WindowBounds WidgetWindow::currentExpandedBounds() const {
    return mainHost_.currentExpandedBounds();
}

bool WidgetWindow::applySettings(const AppSettings& settings, std::string* hotkeyWarningOut) {
    return mainHost_.applySettings(settings, hotkeyWarningOut);
}

void WidgetWindow::onSettingsOrStateMutated(bool frecencyChanged) {
    mainHost_.broadcastStateChange(frecencyChanged);
}

void WidgetWindow::handleWindowControl(const std::string& op) {
    if (op == "hide" || op == "close") {
        handleWidgetControl("hide", Json::object());
    } else if (op == "startDrag") {
        handleWidgetControl("startDrag", Json::object());
    }
}

void WidgetWindow::requestQuit() {
    mainHost_.requestQuit();
}

void WidgetWindow::persistSettingsAsync() {
    mainHost_.persistSettingsAsync();
}

void WidgetWindow::handleWidgetControl(const std::string& op, const Json& payload) {
    if (op == "lock") {
        settings_.widget.locked = true;
        alignmentOverlay_.hide();
        layoutWebView();
        persistSettingsAsync();
        onSettingsOrStateMutated(false);
    } else if (op == "unlock") {
        settings_.widget.locked = false;
        layoutWebView();
        persistSettingsAsync();
        onSettingsOrStateMutated(false);
    } else if (op == "toggleLock") {
        settings_.widget.locked = !settings_.widget.locked;
        if (settings_.widget.locked) {
            alignmentOverlay_.hide();
        }
        layoutWebView();
        persistSettingsAsync();
        onSettingsOrStateMutated(false);
    } else if (op == "hide") {
        setEnabled(false);
        persistSettingsAsync();
        onSettingsOrStateMutated(false);
    } else if (op == "show") {
        setEnabled(true);
        persistSettingsAsync();
        onSettingsOrStateMutated(false);
    } else if (op == "openInMain") {
        const std::string query = payload.at("query").asString();
        mainHost_.openSearchInMainWindow(query);
    } else if (op == "openSettings") {
        std::string tab = payload.at("tab").asString();
        if (tab.empty()) {
            tab = "widget";
        }
        mainHost_.openSettingsTab(tab);
    } else if (op == "resetPosition") {
        widgetBounds_ = WidgetBounds{};
        settings_.widget.bounds = widgetBounds_;
        settings_.widget.locked = false;
        if (settings_.widget.enabled) {
            positionWidgetWindow();
            settings_.widget.bounds = widgetBounds_;
        } else {
            layoutWebView();
        }
        persistSettingsAsync();
        onSettingsOrStateMutated(false);
    } else if (op == "saveWidgetState") {
        const Json& w = payload.at("widget");
        if (w.isObject()) {
            Json wrapper = Json::object();
            wrapper["widget"] = w;
            AppSettings parsed = AppSettings::fromJson(wrapper);
            settings_.widget.sectionOrder = std::move(parsed.widget.sectionOrder);
            settings_.widget.sectionVisible = parsed.widget.sectionVisible;
            settings_.widget.sectionCollapsed = parsed.widget.sectionCollapsed;
            if (w.at("locked").isBool()) {
                settings_.widget.locked = parsed.widget.locked;
                layoutWebView();
            }
            if (w.at("opacity").isNumber()) {
                settings_.widget.opacity = parsed.widget.opacity;
            }
            persistSettingsAsync();
            onSettingsOrStateMutated(false);
        }
    } else if (op == "startDrag") {
        if (!settings_.widget.locked && hwnd_ != nullptr) {
            PostMessageW(hwnd_, WM_APP_START_DRAG, 0, 0);
        }
    } else if (op == "startResize") {
        if (!settings_.widget.locked && hwnd_ != nullptr) {
            const std::string& edge = payload.at("edge").asString();
            UINT htCode = 0;
            if (edge == "left") htCode = HTLEFT;
            else if (edge == "right") htCode = HTRIGHT;
            else if (edge == "top") htCode = HTTOP;
            else if (edge == "bottom") htCode = HTBOTTOM;
            else if (edge == "topLeft") htCode = HTTOPLEFT;
            else if (edge == "topRight") htCode = HTTOPRIGHT;
            else if (edge == "bottomLeft") htCode = HTBOTTOMLEFT;
            else if (edge == "bottomRight") htCode = HTBOTTOMRIGHT;
            if (htCode != 0) {
                PostMessageW(hwnd_, WM_APP_START_RESIZE, static_cast<WPARAM>(htCode), 0);
            }
        }
    }
}

int WidgetWindow::dipToPx(int dip) const {
    return MulDiv(dip, static_cast<int>(dpi_), 96);
}

int WidgetWindow::pxToDip(int px) const {
    return MulDiv(px, 96, static_cast<int>(dpi_));
}

HWND WidgetWindow::computeDesktopInsertAfter() const {
    HWND progman = FindWindowW(L"Progman", nullptr);
    if (progman == nullptr) {
        return HWND_BOTTOM;
    }

    const DWORD desktopTid = GetWindowThreadProcessId(progman, nullptr);
    HWND topDesktopHwnd = nullptr;
    for (HWND cur = GetTopWindow(nullptr); cur != nullptr; cur = GetWindow(cur, GW_HWNDNEXT)) {
        if (cur == hwnd_ || alignmentOverlay_.ownsHwnd(cur)) {
            continue;
        }
        if (!IsWindowVisible(cur)) {
            continue;
        }
        if (GetWindowThreadProcessId(cur, nullptr) != desktopTid) {
            continue;
        }
        wchar_t cls[64]{};
        if (GetClassNameW(cur, cls, 64) > 0 &&
            (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0)) {
            topDesktopHwnd = cur;
            break;
        }
    }
    if (topDesktopHwnd == nullptr) {
        topDesktopHwnd = progman;
    }

    HWND above = GetWindow(topDesktopHwnd, GW_HWNDPREV);
    while (above != nullptr && alignmentOverlay_.ownsHwnd(above)) {
        above = GetWindow(above, GW_HWNDPREV);
    }
    if (above == hwnd_) {
        return hwnd_;
    }
    if (above == nullptr) {
        return HWND_TOP;
    }
    const LONG_PTR aboveEx = GetWindowLongPtrW(above, GWL_EXSTYLE);
    const LONG_PTR desktopEx = GetWindowLongPtrW(topDesktopHwnd, GWL_EXSTYLE);
    if ((aboveEx & WS_EX_TOPMOST) != 0 && (desktopEx & WS_EX_TOPMOST) == 0) {
        return HWND_TOP;
    }
    return above;
}

void WidgetWindow::enforceDesktopZOrder() {
    if (hwnd_ == nullptr || inZOrderEnforcement_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (!settings_.widget.enabled || !IsWindowVisible(hwnd_)) {
        return;
    }

    HWND insertAfter = computeDesktopInsertAfter();
    if (insertAfter == hwnd_) {
        return;
    }

    inZOrderEnforcement_ = true;
    SetWindowPos(
        hwnd_,
        insertAfter,
        0,
        0,
        0,
        0,
        SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    inZOrderEnforcement_ = false;
}

void WidgetWindow::onForegroundChanged() {
    if (hwnd_ == nullptr || shuttingDown_.load(std::memory_order_acquire) || !settings_.widget.enabled) {
        return;
    }
    if (IsIconic(hwnd_) || !IsWindowVisible(hwnd_)) {
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
    enforceDesktopZOrder();
    SetTimer(hwnd_, kZOrderTimerId, 60, nullptr);
}

void CALLBACK WidgetWindow::winEventProc(
    HWINEVENTHOOK /*hook*/,
    DWORD event,
    HWND hwnd,
    LONG /*idObject*/,
    LONG /*idChild*/,
    DWORD /*eventThread*/,
    DWORD /*eventTime*/) {
    if (event != EVENT_SYSTEM_FOREGROUND) {
        return;
    }
    WidgetWindow* self = g_activeWidgetWindow;
    if (self == nullptr || self->hwnd_ == nullptr ||
        self->shuttingDown_.load(std::memory_order_acquire) ||
        !self->settings_.widget.enabled) {
        return;
    }

    bool relevant = false;
    if (hwnd == self->hwnd_ || (hwnd != nullptr && GetAncestor(hwnd, GA_ROOT) == self->hwnd_)) {
        relevant = true;
    } else if (IsIconic(self->hwnd_) || !IsWindowVisible(self->hwnd_)) {
        relevant = true;
    } else if (hwnd != nullptr) {
        wchar_t cls[64]{};
        if (GetClassNameW(hwnd, cls, 64) > 0) {
            if (wcscmp(cls, L"Progman") == 0 ||
                wcscmp(cls, L"WorkerW") == 0 ||
                wcscmp(cls, L"Shell_TrayWnd") == 0 ||
                wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0) {
                relevant = true;
            }
        }
    }

    if (!relevant) {
        return;
    }
    self->onForegroundChanged();
}

void WidgetWindow::positionWidgetWindow() {
    if (hwnd_ == nullptr) {
        return;
    }

    const int baseWDip = std::clamp(widgetBounds_.width, kMinWidgetWidthDip, 3840);
    const int baseHDip = std::clamp(widgetBounds_.height, kMinWidgetHeightDip, 2160);
    const bool firstPlacement = (widgetBounds_.x == -1 || widgetBounds_.y == -1);

    HMONITOR mon = nullptr;
    if (firstPlacement) {
        mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    } else {
        const int estW = dipToPx(baseWDip);
        const int estH = dipToPx(baseHDip);
        RECT candidate{widgetBounds_.x, widgetBounds_.y, widgetBounds_.x + estW, widgetBounds_.y + estH};
        mon = MonitorFromRect(&candidate, MONITOR_DEFAULTTONEAREST);
    }

    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) {
        return;
    }

    const int workW = mi.rcWork.right - mi.rcWork.left;
    const int workH = mi.rcWork.bottom - mi.rcWork.top;

    int wPx = dipToPx(baseWDip);
    int hPx = dipToPx(baseHDip);
    if (firstPlacement) {
        wPx = std::min(wPx, std::max(dipToPx(kMinWidgetWidthDip), workW - dipToPx(32)));
        hPx = std::min(hPx, std::max(dipToPx(kMinWidgetHeightDip), workH - dipToPx(32)));
    } else {
        wPx = std::min(wPx, workW);
        hPx = std::min(hPx, workH);
    }

    int x = widgetBounds_.x;
    int y = widgetBounds_.y;
    if (firstPlacement) {
        x = mi.rcWork.right - wPx - dipToPx(kSafeMarginDip);
        y = mi.rcWork.top + dipToPx(kSafeMarginDip);
    }

    x = std::clamp<int>(x, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - wPx));
    y = std::clamp<int>(y, mi.rcWork.top, std::max<int>(mi.rcWork.top, mi.rcWork.bottom - hPx));

    SetWindowPos(hwnd_, nullptr, x, y, wPx, hPx, SWP_NOZORDER | SWP_NOACTIVATE);

    const UINT newDpi = GetDpiForWindow(hwnd_);
    if (newDpi != 0 && newDpi != dpi_) {
        dpi_ = newDpi;
        wPx = std::min(dipToPx(baseWDip), workW);
        hPx = std::min(dipToPx(baseHDip), workH);
        if (firstPlacement) {
            x = mi.rcWork.right - wPx - dipToPx(kSafeMarginDip);
            y = mi.rcWork.top + dipToPx(kSafeMarginDip);
        }
        x = std::clamp<int>(x, mi.rcWork.left, std::max<int>(mi.rcWork.left, mi.rcWork.right - wPx));
        y = std::clamp<int>(y, mi.rcWork.top, std::max<int>(mi.rcWork.top, mi.rcWork.bottom - hPx));
        SetWindowPos(hwnd_, nullptr, x, y, wPx, hPx, SWP_NOZORDER | SWP_NOACTIVATE);
    }

    widgetBounds_.x = x;
    widgetBounds_.y = y;
    widgetBounds_.width = std::max(kMinWidgetWidthDip, pxToDip(wPx));
    widgetBounds_.height = std::max(kMinWidgetHeightDip, pxToDip(hPx));

    enforceDesktopZOrder();
    layoutWebView();
}

void WidgetWindow::captureWidgetBounds() {
    if (hwnd_ == nullptr || IsIconic(hwnd_)) {
        return;
    }
    RECT rc{};
    if (GetWindowRect(hwnd_, &rc)) {
        widgetBounds_.x = rc.left;
        widgetBounds_.y = rc.top;
        widgetBounds_.width = std::max(kMinWidgetWidthDip, pxToDip(rc.right - rc.left));
        widgetBounds_.height = std::max(kMinWidgetHeightDip, pxToDip(rc.bottom - rc.top));
    }
}

void WidgetWindow::installForegroundHook() {
    if (fgHook_ != nullptr || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    fgHook_ = SetWinEventHook(
        EVENT_SYSTEM_FOREGROUND,
        EVENT_SYSTEM_FOREGROUND,
        nullptr,
        &WidgetWindow::winEventProc,
        0,
        0,
        WINEVENT_OUTOFCONTEXT);
}

void WidgetWindow::removeForegroundHook() {
    if (fgHook_ != nullptr) {
        UnhookWinEvent(fgHook_);
        fgHook_ = nullptr;
    }
}

void WidgetWindow::setMemoryUsageTarget(bool low) {
    if (!webview19_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    webview19_->put_MemoryUsageTargetLevel(
        low ? COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_LOW
            : COREWEBVIEW2_MEMORY_USAGE_TARGET_LEVEL_NORMAL);
}

void WidgetWindow::scheduleIdleLowMemory() {
    if (hwnd_ == nullptr || !webview19_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (IsWindowVisible(hwnd_) && !isSuspended_) {
        SetTimer(hwnd_, kLowMemTimerId, 5000, nullptr);
    }
}

void WidgetWindow::cancelIdleLowMemory() {
    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kLowMemTimerId);
    }
}

void WidgetWindow::scheduleSuspendIfHidden() {
    if (hwnd_ == nullptr || !settings_.autoSuspendWebView || !webview3_) {
        return;
    }
    if (!IsWindowVisible(hwnd_)) {
        SetTimer(hwnd_, kSuspendTimerId, 5000, nullptr);
    }
}

void WidgetWindow::cancelSuspendTimer() {
    if (hwnd_ != nullptr) {
        KillTimer(hwnd_, kSuspendTimerId);
    }
}

void WidgetWindow::flushPendingSyncOnShow() {
    if (!webViewReady_ || !ipcBridge_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    if (pendingSyncOnShow_) {
        pendingSyncOnShow_ = false;
        ipcBridge_->emitIndexStatus(indexManager_.status());
        ipcBridge_->emitSettingsChanged(settings_);
        ipcBridge_->emitSystemThemeChanged(currentSystemTheme_);
    }
    if (pendingFrecencyOnShow_) {
        pendingFrecencyOnShow_ = false;
        ipcBridge_->emitFrecencyChanged();
    }
    if (pendingDrivesOnShow_.has_value()) {
        ipcBridge_->emitDrivesChanged(*pendingDrivesOnShow_);
        pendingDrivesOnShow_.reset();
    }
}

void WidgetWindow::showWidget() {
    if (hwnd_ == nullptr || quitting_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }

    cancelSuspendTimer();
    if (webview3_ && isSuspended_) {
        webview3_->Resume();
        isSuspended_ = false;
    }
    setMemoryUsageTarget(false);
    installForegroundHook();

    positionWidgetWindow();
    settings_.widget.bounds = widgetBounds_;

    if (controller_) {
        controller_->put_IsVisible(TRUE);
    }

    ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    enforceDesktopZOrder();
    layoutWebView();
    scheduleIdleLowMemory();

    if (!webviewInitStarted_) {
        initWebView2();
    } else if (webViewReady_) {
        flushPendingSyncOnShow();
    }
}

void WidgetWindow::hideWidget() {
    if (hwnd_ == nullptr) {
        return;
    }
    removeForegroundHook();
    KillTimer(hwnd_, kZOrderTimerId);
    KillTimer(hwnd_, kDragAltPollTimerId);
    alignmentOverlay_.hide();
    cancelIdleLowMemory();
    if (IsWindowVisible(hwnd_)) {
        captureWidgetBounds();
        settings_.widget.bounds = widgetBounds_;
    }
    ShowWindow(hwnd_, SW_HIDE);
    if (controller_) {
        controller_->put_IsVisible(FALSE);
    }
    setMemoryUsageTarget(true);
    scheduleSuspendIfHidden();
}

bool WidgetWindow::isDarkTheme() const {
    if (settings_.theme == "light") {
        return false;
    }
    if (settings_.theme == "dark") {
        return true;
    }
    return currentSystemTheme_ != "light";
}

void WidgetWindow::collectPeerWidgetRects() {
    dragPeerRects_.clear();
    if (hwnd_ == nullptr) {
        return;
    }

    std::vector<HWND> seenHwnds;
    seenHwnds.push_back(hwnd_);

    for (WidgetWindow* peer : g_widgetWindows) {
        if (peer == nullptr || peer == this || peer->hwnd_ == nullptr) {
            continue;
        }
        if (!IsWindowVisible(peer->hwnd_) || IsIconic(peer->hwnd_)) {
            continue;
        }
        RECT rc{};
        if (GetWindowRect(peer->hwnd_, &rc) && rc.right > rc.left && rc.bottom > rc.top) {
            seenHwnds.push_back(peer->hwnd_);
            dragPeerRects_.push_back(SnapRect{rc.left, rc.top, rc.right, rc.bottom});
        }
    }

    PeerEnumContext ctx{hwnd_, &seenHwnds, &dragPeerRects_};
    EnumWindows(&enumPeerWidgetProc, reinterpret_cast<LPARAM>(&ctx));
}

void WidgetWindow::applyDwmAttributes(bool draggingOrResizing) {
    if (hwnd_ == nullptr) {
        return;
    }

    BackdropOptions opts{};
    opts.material = draggingOrResizing ? BackdropMaterial::BlurBehind : BackdropMaterial::Acrylic;
    opts.darkTheme = isDarkTheme();
    opts.roundedCorners = true;
    opts.hideNativeBorder = true;
    applyWindowBackdrop(hwnd_, opts);
}

void WidgetWindow::initWebView2() {
    if (webviewInitStarted_ || shuttingDown_.load(std::memory_order_acquire)) {
        return;
    }
    webviewInitStarted_ = true;

    mainHost_.requestSharedWebViewEnvironment([this, alive = alive_](ICoreWebView2Environment* env) {
        if (!alive->load(std::memory_order_acquire) || env == nullptr ||
            shuttingDown_.load(std::memory_order_acquire)) {
            return;
        }
        webviewEnv_ = env;
        auto ctrlCallback = Microsoft::WRL::Callback<ICoreWebView2CreateCoreWebView2ControllerCompletedHandler>(
            [this, alive](HRESULT ctrlHr, ICoreWebView2Controller* controller) -> HRESULT {
                if (!alive->load(std::memory_order_acquire)) {
                    return S_OK;
                }
                if (FAILED(ctrlHr) || controller == nullptr || shuttingDown_.load(std::memory_order_acquire)) {
                    webviewInitStarted_ = false;
                    return ctrlHr;
                }
                onWebViewCreated(controller);
                return S_OK;
            });
        if (FAILED(env->CreateCoreWebView2Controller(hwnd_, ctrlCallback.Get()))) {
            webviewInitStarted_ = false;
        }
    });
}

void WidgetWindow::onWebViewCreated(ICoreWebView2Controller* controller) {
    controller_ = controller;
    controller_->get_CoreWebView2(&webview_);
    if (!webview_) {
        return;
    }

    webview_.As(&webview3_);
    webview_.As(&webview19_);

    Microsoft::WRL::ComPtr<ICoreWebView2Controller2> ctrl2;
    if (SUCCEEDED(controller_.As(&ctrl2)) && ctrl2) {
        COREWEBVIEW2_COLOR transparent{0, 0, 0, 0};
        ctrl2->put_DefaultBackgroundColor(transparent);
    }

    Microsoft::WRL::ComPtr<ICoreWebView2Settings> wvSettings;
    if (SUCCEEDED(webview_->get_Settings(&wvSettings)) && wvSettings) {
        wvSettings->put_IsStatusBarEnabled(FALSE);
        wvSettings->put_AreDefaultContextMenusEnabled(FALSE);
        wvSettings->put_IsZoomControlEnabled(FALSE);
        wvSettings->put_IsBuiltInErrorPageEnabled(TRUE);
        wvSettings->put_AreDevToolsEnabled(devUiDir_.empty() ? FALSE : TRUE);

        Microsoft::WRL::ComPtr<ICoreWebView2Settings3> wvSettings3;
        if (SUCCEEDED(wvSettings.As(&wvSettings3)) && wvSettings3) {
            wvSettings3->put_AreBrowserAcceleratorKeysEnabled(FALSE);
        }
    }

    webview_->AddWebResourceRequestedFilter(
        L"https://searcher.localhost/*", COREWEBVIEW2_WEB_RESOURCE_CONTEXT_ALL);

    if (SUCCEEDED(webview_->add_NavigationStarting(
            Microsoft::WRL::Callback<ICoreWebView2NavigationStartingEventHandler>(
                [alive = alive_](ICoreWebView2* /*sender*/, ICoreWebView2NavigationStartingEventArgs* args) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire) || !args) {
                        return S_OK;
                    }
                    LPWSTR uri = nullptr;
                    const HRESULT hr = args->get_Uri(&uri);
                    const bool allowed = (SUCCEEDED(hr) && isAllowedOriginUrl(uri));
                    if (uri != nullptr) {
                        CoTaskMemFree(uri);
                    }
                    if (!allowed) {
                        args->put_Cancel(TRUE);
                    }
                    return S_OK;
                }).Get(),
            &navStartToken_))) {
        hasNavStartToken_ = true;
    }

    if (SUCCEEDED(webview_->add_WebResourceRequested(
            Microsoft::WRL::Callback<ICoreWebView2WebResourceRequestedEventHandler>(
                [this, alive = alive_](ICoreWebView2* sender, ICoreWebView2WebResourceRequestedEventArgs* args) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire)) {
                        return S_OK;
                    }
                    return handleWebResourceRequested(sender, args);
                }).Get(),
            &resToken_))) {
        hasResToken_ = true;
    }

    if (SUCCEEDED(webview_->add_WebMessageReceived(
            Microsoft::WRL::Callback<ICoreWebView2WebMessageReceivedEventHandler>(
                [this, alive = alive_](ICoreWebView2* /*sender*/, ICoreWebView2WebMessageReceivedEventArgs* args) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire) || !args ||
                        shuttingDown_.load(std::memory_order_acquire)) {
                        return S_OK;
                    }
                    LPWSTR source = nullptr;
                    const HRESULT srcHr = args->get_Source(&source);
                    const bool allowed = (SUCCEEDED(srcHr) && isAllowedOriginUrl(source));
                    if (source != nullptr) {
                        CoTaskMemFree(source);
                    }
                    if (!allowed) {
                        return S_OK;
                    }
                    LPWSTR rawJsonWide = nullptr;
                    if (SUCCEEDED(args->get_WebMessageAsJson(&rawJsonWide)) && rawJsonWide != nullptr) {
                        std::string utf8 = wideToUtf8(rawJsonWide);
                        CoTaskMemFree(rawJsonWide);
                        postToUiThread([this, msg = std::move(utf8)]() {
                            if (ipcBridge_ && !shuttingDown_.load(std::memory_order_acquire)) {
                                ipcBridge_->handleWebMessage(msg);
                            }
                        });
                    }
                    return S_OK;
                }).Get(),
            &msgToken_))) {
        hasMsgToken_ = true;
    }

    if (SUCCEEDED(webview_->add_NewWindowRequested(
            Microsoft::WRL::Callback<ICoreWebView2NewWindowRequestedEventHandler>(
                [](ICoreWebView2* /*sender*/, ICoreWebView2NewWindowRequestedEventArgs* args) -> HRESULT {
                    if (args) {
                        args->put_Handled(TRUE);
                    }
                    return S_OK;
                }).Get(),
            &newWinToken_))) {
        hasNewWinToken_ = true;
    }

    if (SUCCEEDED(webview_->add_NavigationCompleted(
            Microsoft::WRL::Callback<ICoreWebView2NavigationCompletedEventHandler>(
                [this, alive = alive_](ICoreWebView2* /*sender*/, ICoreWebView2NavigationCompletedEventArgs* /*args*/) -> HRESULT {
                    if (!alive->load(std::memory_order_acquire)) {
                        return S_OK;
                    }
                    webViewReady_ = true;
                    layoutWebView();
                    if (controller_) {
                        controller_->put_IsVisible(settings_.widget.enabled ? TRUE : FALSE);
                    }
                    if (settings_.widget.enabled && IsWindowVisible(hwnd_)) {
                        enforceDesktopZOrder();
                        scheduleIdleLowMemory();
                        flushPendingSyncOnShow();
                    } else {
                        setMemoryUsageTarget(true);
                        scheduleSuspendIfHidden();
                    }
                    return S_OK;
                }).Get(),
            &navDoneToken_))) {
        hasNavDoneToken_ = true;
    }

    layoutWebView();
    controller_->put_IsVisible(settings_.widget.enabled ? TRUE : FALSE);
    webview_->Navigate(L"https://searcher.localhost/widget.html");
}

HRESULT WidgetWindow::handleWebResourceRequested(
    ICoreWebView2* /*sender*/,
    ICoreWebView2WebResourceRequestedEventArgs* args) {
    return mainHost_.serveWebResource(
        webviewEnv_.Get(),
        args,
        *this,
        pendingResources_,
        nextResourceToken_,
        shuttingDown_);
}

void WidgetWindow::layoutWebView() {
    if (!controller_ || hwnd_ == nullptr) {
        return;
    }
    RECT rc{};
    GetClientRect(hwnd_, &rc);
    controller_->put_Bounds(rc);
}

LRESULT CALLBACK WidgetWindow::wndProcSetup(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_NCCREATE) {
        auto* cs = reinterpret_cast<CREATESTRUCTW*>(lParam);
        auto* self = static_cast<WidgetWindow*>(cs->lpCreateParams);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&WidgetWindow::wndProcThunk));
        self->hwnd_ = hwnd;
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT CALLBACK WidgetWindow::wndProcThunk(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam) {
    auto* self = reinterpret_cast<WidgetWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self != nullptr) {
        return self->handleMessage(msg, wParam, lParam);
    }
    return DefWindowProcW(hwnd, msg, wParam, lParam);
}

LRESULT WidgetWindow::handleMessage(UINT msg, WPARAM wParam, LPARAM lParam) {
    switch (msg) {
        case WM_NCCALCSIZE: {
            if (wParam == TRUE) {
                return 0;
            }
            break;
        }

        case WM_NCPAINT:
            return 0;

        case WM_NCACTIVATE:
            return TRUE;

        case WM_ERASEBKGND: {
            HDC hdc = reinterpret_cast<HDC>(wParam);
            if (hdc != nullptr) {
                RECT rc{};
                GetClientRect(hwnd_, &rc);
                FillRect(hdc, &rc, static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH)));
            }
            return 1;
        }

        case WM_PAINT: {
            PAINTSTRUCT ps{};
            BeginPaint(hwnd_, &ps);
            EndPaint(hwnd_, &ps);
            return 0;
        }

        case WM_NCHITTEST: {
            if (settings_.widget.locked) {
                return HTCLIENT;
            }
            RECT rc{};
            GetWindowRect(hwnd_, &rc);
            const int x = GET_X_LPARAM(lParam);
            const int y = GET_Y_LPARAM(lParam);
            const int border = dipToPx(kResizeBorderHitDip);

            const bool left = (x >= rc.left && x < rc.left + border);
            const bool right = (x <= rc.right && x > rc.right - border);
            const bool top = (y >= rc.top && y < rc.top + border);
            const bool bottom = (y <= rc.bottom && y > rc.bottom - border);

            if (top && left) return HTTOPLEFT;
            if (top && right) return HTTOPRIGHT;
            if (bottom && left) return HTBOTTOMLEFT;
            if (bottom && right) return HTBOTTOMRIGHT;
            if (left) return HTLEFT;
            if (right) return HTRIGHT;
            if (top) return HTTOP;
            if (bottom) return HTBOTTOM;
            return HTCLIENT;
        }

        case WM_GETMINMAXINFO: {
            auto* mmi = reinterpret_cast<MINMAXINFO*>(lParam);
            mmi->ptMinTrackSize.x = dipToPx(kMinWidgetWidthDip);
            mmi->ptMinTrackSize.y = dipToPx(kMinWidgetHeightDip);
            return 0;
        }

        case WM_WINDOWPOSCHANGING: {
            auto* wp = reinterpret_cast<WINDOWPOS*>(lParam);
            if (wp != nullptr && !inSizeMove_ && !inZOrderEnforcement_ && (wp->flags & SWP_NOZORDER) == 0 &&
                settings_.widget.enabled && IsWindowVisible(hwnd_)) {
                HWND insertAfter = computeDesktopInsertAfter();
                if (insertAfter == hwnd_) {
                    wp->flags |= SWP_NOZORDER;
                } else {
                    wp->hwndInsertAfter = insertAfter;
                }
            }
            return 0;
        }

        case WM_SYSCOMMAND: {
            const UINT cmd = static_cast<UINT>(wParam & 0xFFF0);
            if (cmd == SC_MINIMIZE || cmd == SC_MAXIMIZE) {
                return 0;
            }
            break;
        }

        case WM_ACTIVATE: {
            if (LOWORD(wParam) != WA_INACTIVE && !shuttingDown_.load(std::memory_order_acquire)) {
                cancelIdleLowMemory();
                setMemoryUsageTarget(false);
                enforceDesktopZOrder();
                postToUiThread([this]() {
                    enforceDesktopZOrder();
                });
            } else if (LOWORD(wParam) == WA_INACTIVE && !shuttingDown_.load(std::memory_order_acquire)) {
                scheduleIdleLowMemory();
            }
            return 0;
        }

        case WM_ENTERSIZEMOVE: {
            inSizeMove_ = true;
            isMouseSizeMove_ = ((GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0);
            if (isMouseSizeMove_) {
                GetWindowRect(hwnd_, &dragStartRect_);
                GetCursorPos(&dragStartCursor_);
            }
            isResizingMove_ = false;
            pendingWebViewLayout_ = false;
            hasMovedDuringDrag_ = false;
            collectPeerWidgetRects();
            // Switch to TransparentTint (EnableTransparentGradient = 2) during drag/resize so DWM
            // does zero blur-shader work per frame (eliminates drag/resize stutter) and restore
            // full Acrylic on WM_EXITSIZEMOVE.
            BackdropOptions dragOpts{};
            dragOpts.material = BackdropMaterial::TransparentTint;
            dragOpts.darkTheme = isDarkTheme();
            updateWindowBackdropAccentOnly(hwnd_, dragOpts);
            SetTimer(hwnd_, kDragAltPollTimerId, 30, nullptr);
            return 0;
        }

        case WM_MOVING: {
            if (!settings_.widget.locked) {
                auto* rc = reinterpret_cast<RECT*>(lParam);
                if (isMouseSizeMove_ && rc != nullptr) {
                    POINT pt{};
                    if (GetCursorPos(&pt)) {
                        const int dx = pt.x - dragStartCursor_.x;
                        const int dy = pt.y - dragStartCursor_.y;
                        if (dx != 0 || dy != 0) {
                            hasMovedDuringDrag_ = true;
                        }
                        rc->left = dragStartRect_.left + dx;
                        rc->top = dragStartRect_.top + dy;
                        rc->right = dragStartRect_.right + dx;
                        rc->bottom = dragStartRect_.bottom + dy;
                    }
                } else if (rc != nullptr) {
                    hasMovedDuringDrag_ = true;
                }

                if (rc != nullptr) {
                    if (!hasMovedDuringDrag_) {
                        alignmentOverlay_.hide();
                        return TRUE;
                    }

                    HMONITOR mon = MonitorFromRect(rc, MONITOR_DEFAULTTONEAREST);
                    MONITORINFO mi{sizeof(mi)};
                    if (GetMonitorInfoW(mon, &mi)) {
                        const SnapRect candidate{rc->left, rc->top, rc->right, rc->bottom};
                        const SnapRect workArea{mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom};
                        const bool altHeld = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0;
                        const SnapOptions opts{
                            dipToPx(kDragSnapThresholdDip),
                            dipToPx(kSafeMarginDip),
                            !altHeld
                        };
                        const SnapResult snap = computeWidgetSnap(candidate, workArea, dragPeerRects_, opts);
                        rc->left = snap.snappedRect.left;
                        rc->top = snap.snappedRect.top;
                        rc->right = snap.snappedRect.right;
                        rc->bottom = snap.snappedRect.bottom;

                        if (!snap.guides.empty() || alignmentOverlay_.isVisible()) {
                            alignmentOverlay_.update(
                                hwnd_,
                                snap.guides,
                                workArea,
                                settings_.accentColor,
                                isDarkTheme(),
                                dpi_);
                        }
                    } else {
                        alignmentOverlay_.hide();
                    }
                }
                return TRUE;
            }
            break;
        }

        case WM_SIZING: {
            alignmentOverlay_.hide();
            if (!settings_.widget.locked) {
                isResizingMove_ = true;
                auto* rc = reinterpret_cast<RECT*>(lParam);
                const int minW = dipToPx(kMinWidgetWidthDip);
                const int minH = dipToPx(kMinWidgetHeightDip);
                if (isMouseSizeMove_ && rc != nullptr) {
                    POINT pt{};
                    if (GetCursorPos(&pt)) {
                        const int dx = pt.x - dragStartCursor_.x;
                        const int dy = pt.y - dragStartCursor_.y;
                        *rc = dragStartRect_;

                        const bool isLeft = (wParam == WMSZ_LEFT || wParam == WMSZ_TOPLEFT || wParam == WMSZ_BOTTOMLEFT);
                        const bool isRight = (wParam == WMSZ_RIGHT || wParam == WMSZ_TOPRIGHT || wParam == WMSZ_BOTTOMRIGHT);
                        const bool isTop = (wParam == WMSZ_TOP || wParam == WMSZ_TOPLEFT || wParam == WMSZ_TOPRIGHT);
                        const bool isBottom = (wParam == WMSZ_BOTTOM || wParam == WMSZ_BOTTOMLEFT || wParam == WMSZ_BOTTOMRIGHT);

                        if (isLeft) {
                            rc->left = std::min<LONG>(dragStartRect_.left + dx, dragStartRect_.right - minW);
                        }
                        if (isRight) {
                            rc->right = std::max<LONG>(dragStartRect_.right + dx, dragStartRect_.left + minW);
                        }
                        if (isTop) {
                            rc->top = std::min<LONG>(dragStartRect_.top + dy, dragStartRect_.bottom - minH);
                        }
                        if (isBottom) {
                            rc->bottom = std::max<LONG>(dragStartRect_.bottom + dy, dragStartRect_.top + minH);
                        }
                    }
                }
                if ((GetAsyncKeyState(VK_MENU) & 0x8000) == 0) {
                    snapRectSizing(wParam, rc, dipToPx(kResizeSnapThresholdDip), minW, minH);
                }
                return TRUE;
            }
            break;
        }

        case WM_SIZE: {
            if (wParam == SIZE_MINIMIZED && settings_.widget.enabled && !quitting_) {
                ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                enforceDesktopZOrder();
                return 0;
            }
            if (inSizeMove_) {
                if (!pendingWebViewLayout_) {
                    pendingWebViewLayout_ = true;
                    SetTimer(hwnd_, kResizeCoalesceTimerId, 33, nullptr);
                }
            } else {
                layoutWebView();
            }
            return 0;
        }

        case WM_EXITSIZEMOVE: {
            inSizeMove_ = false;
            KillTimer(hwnd_, kDragAltPollTimerId);
            KillTimer(hwnd_, kResizeCoalesceTimerId);
            if (pendingWebViewLayout_) {
                pendingWebViewLayout_ = false;
            }
            layoutWebView();
            alignmentOverlay_.hide();
            hasMovedDuringDrag_ = false;
            dragPeerRects_.clear();
            isMouseSizeMove_ = false;
            isResizingMove_ = false;
            BackdropOptions restOpts{};
            restOpts.material = BackdropMaterial::Acrylic;
            restOpts.darkTheme = isDarkTheme();
            updateWindowBackdropAccentOnly(hwnd_, restOpts);
            captureWidgetBounds();
            settings_.widget.bounds = widgetBounds_;
            persistSettingsAsync();
            onSettingsOrStateMutated(false);
            enforceDesktopZOrder();
            return 0;
        }

        case WM_CANCELMODE: {
            inSizeMove_ = false;
            KillTimer(hwnd_, kDragAltPollTimerId);
            KillTimer(hwnd_, kResizeCoalesceTimerId);
            if (pendingWebViewLayout_) {
                pendingWebViewLayout_ = false;
                layoutWebView();
            }
            alignmentOverlay_.hide();
            hasMovedDuringDrag_ = false;
            dragPeerRects_.clear();
            isMouseSizeMove_ = false;
            isResizingMove_ = false;
            BackdropOptions restOpts{};
            restOpts.material = BackdropMaterial::Acrylic;
            restOpts.darkTheme = isDarkTheme();
            updateWindowBackdropAccentOnly(hwnd_, restOpts);
            break;
        }

        case WM_DISPLAYCHANGE: {
            if (settings_.widget.enabled) {
                positionWidgetWindow();
                settings_.widget.bounds = widgetBounds_;
                persistSettingsAsync();
                onSettingsOrStateMutated(false);
            }
            return 0;
        }

        case WM_DPICHANGED: {
            dpi_ = HIWORD(wParam);
            if (dpi_ == 0) {
                dpi_ = 96;
            }
            const auto* suggested = reinterpret_cast<const RECT*>(lParam);
            if (suggested != nullptr) {
                SetWindowPos(
                    hwnd_,
                    nullptr,
                    suggested->left,
                    suggested->top,
                    suggested->right - suggested->left,
                    suggested->bottom - suggested->top,
                    SWP_NOZORDER | SWP_NOACTIVATE);
            }
            captureWidgetBounds();
            layoutWebView();
            enforceDesktopZOrder();
            return 0;
        }

        case WM_TIMER: {
            if (wParam == kZOrderTimerId) {
                KillTimer(hwnd_, kZOrderTimerId);
                if (settings_.widget.enabled && !shuttingDown_.load(std::memory_order_acquire)) {
                    if (IsIconic(hwnd_) || !IsWindowVisible(hwnd_)) {
                        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
                    }
                    enforceDesktopZOrder();
                }
            } else if (wParam == kSuspendTimerId) {
                KillTimer(hwnd_, kSuspendTimerId);
                if (!IsWindowVisible(hwnd_) && settings_.autoSuspendWebView && webview3_ && !isSuspended_) {
                    webview3_->TrySuspend(
                        Microsoft::WRL::Callback<ICoreWebView2TrySuspendCompletedHandler>(
                            [this, alive = alive_](HRESULT hr, BOOL succeeded) -> HRESULT {
                                if (!alive->load(std::memory_order_acquire)) {
                                    return S_OK;
                                }
                                if (SUCCEEDED(hr) && succeeded) {
                                    if (shuttingDown_.load(std::memory_order_acquire) ||
                                        (hwnd_ != nullptr && IsWindowVisible(hwnd_))) {
                                        if (webview3_) {
                                            webview3_->Resume();
                                        }
                                        isSuspended_ = false;
                                    } else {
                                        isSuspended_ = true;
                                    }
                                }
                                return S_OK;
                            }).Get());
                }
            } else if (wParam == kLowMemTimerId) {
                KillTimer(hwnd_, kLowMemTimerId);
                if (IsWindowVisible(hwnd_) && !isSuspended_) {
                    HWND fg = GetForegroundWindow();
                    const bool isOwnFg = (fg != nullptr) &&
                        (fg == hwnd_ || GetAncestor(fg, GA_ROOT) == hwnd_);
                    if (!isOwnFg) {
                        setMemoryUsageTarget(true);
                    }
                }
            } else if (wParam == kDragAltPollTimerId) {
                if (alignmentOverlay_.isVisible() && (GetAsyncKeyState(VK_MENU) & 0x8000) != 0) {
                    alignmentOverlay_.hide();
                }
            } else if (wParam == kResizeCoalesceTimerId) {
                KillTimer(hwnd_, kResizeCoalesceTimerId);
                if (pendingWebViewLayout_) {
                    pendingWebViewLayout_ = false;
                    layoutWebView();
                }
            }
            return 0;
        }

        case WM_APP_UI_TASK: {
            drainUiTasks();
            return 0;
        }

        case WM_APP_START_DRAG: {
            if (hwnd_ != nullptr && !settings_.widget.locked &&
                (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
                ReleaseCapture();
                SendMessageW(hwnd_, WM_NCLBUTTONDOWN, HTCAPTION, 0);
            }
            return 0;
        }

        case WM_APP_START_RESIZE: {
            if (hwnd_ != nullptr && !settings_.widget.locked &&
                (GetAsyncKeyState(VK_LBUTTON) & 0x8000) != 0) {
                ReleaseCapture();
                SendMessageW(hwnd_, WM_NCLBUTTONDOWN, wParam, 0);
            }
            return 0;
        }

        case WM_CLOSE: {
            if (quitting_) {
                DestroyWindow(hwnd_);
                return 0;
            }
            handleWidgetControl("hide", Json::object());
            return 0;
        }

        default:
            break;
    }

    return DefWindowProcW(hwnd_, msg, wParam, lParam);
}

}  // namespace searcher
