#include "app/tray_icon.hpp"

#include <shellapi.h>

#include <algorithm>
#include <cwchar>

namespace searcher {
namespace {

constexpr UINT kTrayIconId = 1;

void copyTruncated(wchar_t* dst, size_t dstChars, const std::wstring& src) {
    if (dstChars == 0) {
        return;
    }
    const size_t n = std::min(src.size(), dstChars - 1);
    if (n > 0) {
        wmemcpy(dst, src.data(), n);
    }
    dst[n] = L'\0';
}

}  // namespace

TrayIcon::~TrayIcon() {
    destroy();
}

bool TrayIcon::create(HWND hwnd, HICON icon) {
    hwnd_ = hwnd;
    icon_ = icon;
    if (hwnd_ == nullptr) {
        return false;
    }

    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_MESSAGE | NIF_ICON | NIF_TIP;
    nid.uCallbackMessage = WM_APP_TRAY;
    nid.hIcon = icon_;
    copyTruncated(nid.szTip, sizeof(nid.szTip) / sizeof(wchar_t), tooltip_);

    if (!Shell_NotifyIconW(NIM_ADD, &nid)) {
        created_ = false;
        return false;
    }
    created_ = true;
    return true;
}

void TrayIcon::destroy() {
    if (!created_ || hwnd_ == nullptr) {
        created_ = false;
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    Shell_NotifyIconW(NIM_DELETE, &nid);
    created_ = false;
}

void TrayIcon::recreate() {
    if (hwnd_ == nullptr) {
        return;
    }
    created_ = false;
    create(hwnd_, icon_);
}

std::wstring TrayIcon::formatCount(size_t n) {
    std::wstring raw = std::to_wstring(n);
    std::wstring out;
    out.reserve(raw.size() + raw.size() / 3);
    int group = 0;
    for (auto it = raw.rbegin(); it != raw.rend(); ++it) {
        if (group == 3) {
            out.push_back(L',');
            group = 0;
        }
        out.push_back(*it);
        ++group;
    }
    std::reverse(out.begin(), out.end());
    return out;
}

void TrayIcon::updateTooltip(size_t indexedCount, bool indexing, const std::wstring& note) {
    std::wstring tip = L"Searcher — ";
    if (indexing) {
        tip += L"Indexing (" + formatCount(indexedCount) + L" items)";
    } else {
        tip += formatCount(indexedCount) + L" items indexed";
    }
    if (!note.empty()) {
        tip += L" — " + note;
    }
    tooltip_ = std::move(tip);
    applyTooltip();
}

void TrayIcon::applyTooltip() {
    if (!created_ || hwnd_ == nullptr) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_TIP;
    copyTruncated(nid.szTip, sizeof(nid.szTip) / sizeof(wchar_t), tooltip_);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::showNotification(const std::wstring& title, const std::wstring& message) {
    if (!created_ || hwnd_ == nullptr) {
        return;
    }
    NOTIFYICONDATAW nid{};
    nid.cbSize = sizeof(nid);
    nid.hWnd = hwnd_;
    nid.uID = kTrayIconId;
    nid.uFlags = NIF_INFO;
    nid.dwInfoFlags = NIIF_INFO;
    copyTruncated(nid.szInfoTitle, sizeof(nid.szInfoTitle) / sizeof(wchar_t), title);
    copyTruncated(nid.szInfo, sizeof(nid.szInfo) / sizeof(wchar_t), message);
    Shell_NotifyIconW(NIM_MODIFY, &nid);
}

void TrayIcon::showContextMenu(HWND hwnd, bool windowVisible, bool widgetVisible) {
    HMENU menu = CreatePopupMenu();
    if (menu == nullptr) {
        return;
    }

    AppendMenuW(menu, MF_STRING, IDM_TRAY_SHOW, windowVisible ? L"Hide Search Bar" : L"Show Search Bar");
    AppendMenuW(
        menu,
        MF_STRING | (widgetVisible ? MF_CHECKED : MF_UNCHECKED),
        IDM_TRAY_TOGGLE_WIDGET,
        L"Show Desktop Widget");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_REBUILD, L"Rebuild Index");
    AppendMenuW(menu, MF_STRING, IDM_TRAY_SETTINGS, L"Settings...");
    AppendMenuW(menu, MF_SEPARATOR, 0, nullptr);
    AppendMenuW(menu, MF_STRING, IDM_TRAY_QUIT, L"Quit");

    SetMenuDefaultItem(menu, IDM_TRAY_SHOW, FALSE);

    POINT pt{};
    GetCursorPos(&pt);
    SetForegroundWindow(hwnd);
    TrackPopupMenu(menu, TPM_RIGHTBUTTON | TPM_BOTTOMALIGN | TPM_LEFTALIGN, pt.x, pt.y, 0, hwnd, nullptr);
    PostMessageW(hwnd, WM_NULL, 0, 0);
    DestroyMenu(menu);
}

}  // namespace searcher
