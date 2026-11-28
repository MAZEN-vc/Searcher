#include "shell/shell_actions.hpp"
#include "shell/startup_manager.hpp"
#include "util/com_guard.hpp"

#include <exdisp.h>
#include <oleauto.h>
#include <servprov.h>
#include <shellapi.h>
#include <shldisp.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wrl/client.h>

#include <cstring>
#include <cwctype>
#include <vector>

namespace searcher {
namespace {

bool openClipboardWithRetry(HWND hwnd) {
    for (int attempt = 0; attempt < 5; ++attempt) {
        if (OpenClipboard(hwnd)) {
            return true;
        }
        if (attempt + 1 < 5) {
            Sleep(15);
        }
    }
    return false;
}

bool isDriveRoot(const std::wstring& p) {
    return p.size() == 3 && p[1] == L':' && (p[2] == L'\\' || p[2] == L'/');
}

std::wstring stripTrailingSlash(std::wstring p) {
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) {
        p.pop_back();
    }
    return p;
}

std::wstring normalizeExplorerPath(const std::wstring& raw) {
    if (raw.empty()) {
        return {};
    }
    std::wstring p = raw;
    if (p.rfind(L"\\\\?\\", 0) == 0 && p.size() < 264) {
        if (p.rfind(L"\\\\?\\UNC\\", 0) == 0) {
            p = L"\\\\" + p.substr(8);
        } else {
            p = p.substr(4);
        }
    }
    for (wchar_t& ch : p) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    // Collapse duplicate backslashes after index 1 (preserve UNC leading \\)
    std::wstring clean;
    clean.reserve(p.size());
    for (size_t i = 0; i < p.size(); ++i) {
        if (p[i] == L'\\' && !clean.empty() && clean.back() == L'\\' && i >= 2) {
            continue;
        }
        clean.push_back(p[i]);
    }
    return stripTrailingSlash(std::move(clean));
}

PIDLIST_ABSOLUTE createPidlForPath(const std::wstring& cleanPath) {
    if (cleanPath.empty()) {
        return nullptr;
    }
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (SUCCEEDED(SHParseDisplayName(cleanPath.c_str(), nullptr, &pidl, 0, nullptr)) && pidl != nullptr) {
        return pidl;
    }
    return ILCreateFromPathW(cleanPath.c_str());
}

std::wstring getParentDir(const std::wstring& path) {
    std::wstring p = stripTrailingSlash(path);
    const size_t pos = p.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return {};
    }
    if (pos == 2 && p[1] == L':') {
        return p.substr(0, 3);
    }
    if (pos == 0) {
        return p.substr(0, 1);
    }
    return p.substr(0, pos);
}

std::wstring escapeQuoteArg(const std::wstring& s) {
    // Strip control chars / quotes and double trailing backslashes so a closing '"' is never escaped.
    std::wstring out;
    out.reserve(s.size() + 4);
    for (wchar_t ch : s) {
        if (ch < 0x20 || ch == L'"') {
            continue;
        }
        out.push_back(ch);
    }
    size_t trailingSlashes = 0;
    for (auto it = out.rbegin(); it != out.rend() && *it == L'\\'; ++it) {
        ++trailingSlashes;
    }
    out.append(trailingSlashes, L'\\');
    return out;
}

class VariantGuard {
public:
    VariantGuard() { VariantInit(&v_); }
    ~VariantGuard() { VariantClear(&v_); }
    VariantGuard(const VariantGuard&) = delete;
    VariantGuard& operator=(const VariantGuard&) = delete;

    VARIANT* ptr() { return &v_; }
    VARIANT& ref() { return v_; }

    void setBstr(const std::wstring& s) {
        VariantClear(&v_);
        v_.vt = VT_BSTR;
        v_.bstrVal = SysAllocStringLen(s.data(), static_cast<UINT>(s.size()));
    }

    void setInt(int val) {
        VariantClear(&v_);
        v_.vt = VT_I4;
        v_.lVal = val;
    }

private:
    VARIANT v_{};
};

// Launches an application/file/URL through Explorer's medium-IL shell COM host so that when
// Searcher runs elevated for NTFS USN indexing, launched child apps run non-elevated.
bool launchDeElevated(
    const std::wstring& file,
    const std::wstring& args,
    const std::wstring& workDir) {
    if (file.empty()) {
        return false;
    }

    ComInitGuard com;
    AllowSetForegroundWindow(ASFW_ANY);

    auto tryShellDispatch = [&]() -> bool {
        Microsoft::WRL::ComPtr<IShellWindows> shellWindows;
        HRESULT hr = CoCreateInstance(
            CLSID_ShellWindows, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&shellWindows));
        if (FAILED(hr) || !shellWindows) {
            return false;
        }

        VariantGuard vLoc;
        vLoc.setInt(CSIDL_DESKTOP);
        VariantGuard vEmpty;
        long hwndDesktop = 0;
        Microsoft::WRL::ComPtr<IDispatch> disp;
        hr = shellWindows->FindWindowSW(
            vLoc.ptr(), vEmpty.ptr(), SWC_DESKTOP, &hwndDesktop, SWFO_NEEDDISPATCH, &disp);
        if (FAILED(hr) || !disp) {
            return false;
        }

        Microsoft::WRL::ComPtr<IServiceProvider> sp;
        hr = disp.As(&sp);
        if (FAILED(hr) || !sp) {
            return false;
        }

        Microsoft::WRL::ComPtr<IShellBrowser> browser;
        hr = sp->QueryService(SID_STopLevelBrowser, IID_PPV_ARGS(&browser));
        if (FAILED(hr) || !browser) {
            return false;
        }

        Microsoft::WRL::ComPtr<IShellView> view;
        hr = browser->QueryActiveShellView(&view);
        if (FAILED(hr) || !view) {
            return false;
        }

        Microsoft::WRL::ComPtr<IDispatch> bgDisp;
        hr = view->GetItemObject(SVGIO_BACKGROUND, IID_PPV_ARGS(&bgDisp));
        if (FAILED(hr) || !bgDisp) {
            return false;
        }

        Microsoft::WRL::ComPtr<IShellFolderViewDual> folderView;
        hr = bgDisp.As(&folderView);
        if (FAILED(hr) || !folderView) {
            return false;
        }

        Microsoft::WRL::ComPtr<IDispatch> appDisp;
        hr = folderView->get_Application(&appDisp);
        if (FAILED(hr) || !appDisp) {
            return false;
        }

        Microsoft::WRL::ComPtr<IShellDispatch2> shellDisp;
        hr = appDisp.As(&shellDisp);
        if (FAILED(hr) || !shellDisp) {
            return false;
        }

        BSTR bstrFile = SysAllocStringLen(file.data(), static_cast<UINT>(file.size()));
        if (bstrFile == nullptr) {
            return false;
        }

        VariantGuard vArgs;
        if (!args.empty()) {
            vArgs.setBstr(args);
        }
        VariantGuard vDir;
        if (!workDir.empty()) {
            vDir.setBstr(workDir);
        }
        VariantGuard vVerb;
        vVerb.setBstr(L"open");
        VariantGuard vShow;
        vShow.setInt(SW_SHOWNORMAL);

        hr = shellDisp->ShellExecute(bstrFile, vArgs.ref(), vDir.ref(), vVerb.ref(), vShow.ref());
        SysFreeString(bstrFile);
        return SUCCEEDED(hr);
    };

    if (tryShellDispatch()) {
        return true;
    }

    // Fallback to ShellExecuteExW if Explorer desktop shell is unavailable.
    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"open";
    sei.lpFile = file.c_str();
    sei.lpParameters = args.empty() ? nullptr : args.c_str();
    sei.lpDirectory = workDir.empty() ? nullptr : workDir.c_str();
    sei.nShow = SW_SHOWNORMAL;
    return ShellExecuteExW(&sei) != FALSE;
}

bool selectPathInExplorer(const std::wstring& path) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    ComInitGuard com;
    AllowSetForegroundWindow(ASFW_ANY);

    PIDLIST_ABSOLUTE fullPidl = createPidlForPath(clean);
    if (fullPidl != nullptr) {
        HRESULT hr = E_FAIL;
        if (!isDriveRoot(clean)) {
            PIDLIST_ABSOLUTE parentPidl = ILClone(fullPidl);
            PCUITEMID_CHILD childPidl = ILFindLastID(fullPidl);
            if (parentPidl != nullptr && childPidl != nullptr && ILRemoveLastID(parentPidl)) {
                hr = SHOpenFolderAndSelectItems(parentPidl, 1, &childPidl, 0);
            }
            if (parentPidl != nullptr) {
                ILFree(parentPidl);
            }
        }
        if (FAILED(hr)) {
            hr = SHOpenFolderAndSelectItems(fullPidl, 0, nullptr, 0);
        }
        ILFree(fullPidl);
        if (SUCCEEDED(hr)) {
            return true;
        }
    }

    std::wstring args = L"/select,\"" + clean + L"\"";
    HINSTANCE res = ShellExecuteW(nullptr, L"open", L"explorer.exe", args.c_str(), nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

}  // namespace

std::wstring escapePowerShellSingleQuoted(std::wstring_view s) {
    std::wstring out;
    out.reserve(s.size() + 8);
    for (wchar_t ch : s) {
        if (ch == L'\r' || ch == L'\n' || ch == L'\0') {
            continue;
        }
        // Windows PowerShell treats ASCII ' and Unicode smart single quotes (U+2018..U+201B)
        // as interchangeable single-quoted string delimiters.
        if (ch == L'\'' || ch == L'\u2018' || ch == L'\u2019' ||
            ch == L'\u201A' || ch == L'\u201B') {
            out.push_back(ch);
            out.push_back(ch);
        } else {
            out.push_back(ch);
        }
    }
    return out;
}

bool openExternalUrl(const std::wstring& url) {
    if (url.size() <= 8 || _wcsnicmp(url.c_str(), L"https://", 8) != 0) {
        return false;
    }
    for (wchar_t ch : url) {
        if (ch <= 0x20 || ch == 0x7F || std::iswspace(ch) ||
            ch == L'"' || ch == L'\'' || ch == L'\\' || ch == L'<' || ch == L'>') {
            return false;
        }
    }
    if (isProcessElevated()) {
        return launchDeElevated(url, L"", L"");
    }
    ComInitGuard com;
    AllowSetForegroundWindow(ASFW_ANY);
    HINSTANCE res = ShellExecuteW(nullptr, L"open", url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

bool revealInExplorer(const std::wstring& path, bool isDir) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(clean.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES) {
        isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    }
    if (isDir) {
        ComInitGuard com;
        AllowSetForegroundWindow(ASFW_ANY);

        PIDLIST_ABSOLUTE pidl = createPidlForPath(clean);
        if (pidl != nullptr) {
            SHELLEXECUTEINFOW sei{};
            sei.cbSize = sizeof(sei);
            sei.fMask = SEE_MASK_IDLIST;
            sei.lpVerb = L"open";
            sei.lpIDList = pidl;
            sei.nShow = SW_SHOWNORMAL;
            const BOOL ok = ShellExecuteExW(&sei);
            ILFree(pidl);
            if (ok) {
                return true;
            }
        }

        HINSTANCE res = ShellExecuteW(nullptr, L"open", clean.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        if (reinterpret_cast<INT_PTR>(res) <= 32) {
            res = ShellExecuteW(nullptr, L"explore", clean.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        }
        return reinterpret_cast<INT_PTR>(res) > 32;
    }
    return selectPathInExplorer(clean);
}

bool revealParentInExplorer(const std::wstring& path) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    if (isDriveRoot(clean)) {
        return revealInExplorer(clean, true);
    }
    return selectPathInExplorer(clean);
}

bool openItem(const std::wstring& path) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    std::wstring workDir = getParentDir(clean);
    if (isProcessElevated()) {
        return launchDeElevated(clean, L"", workDir);
    }
    ComInitGuard com;
    AllowSetForegroundWindow(ASFW_ANY);
    const wchar_t* workDirPtr = workDir.empty() ? nullptr : workDir.c_str();
    HINSTANCE res = ShellExecuteW(nullptr, L"open", clean.c_str(), nullptr, workDirPtr, SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

bool copyTextToClipboard(HWND hwnd, const std::wstring& text) {
    if (!openClipboardWithRetry(hwnd)) {
        return false;
    }
    EmptyClipboard();

    const size_t bytes = (text.size() + 1) * sizeof(wchar_t);
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (hMem == nullptr) {
        CloseClipboard();
        return false;
    }

    void* ptr = GlobalLock(hMem);
    if (ptr == nullptr) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    std::memcpy(ptr, text.c_str(), bytes);
    GlobalUnlock(hMem);

    if (SetClipboardData(CF_UNICODETEXT, hMem) == nullptr) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

bool copyFileToClipboard(HWND hwnd, const std::wstring& path) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    if (!openClipboardWithRetry(hwnd)) {
        return false;
    }
    EmptyClipboard();

    const size_t pathBytes = (clean.size() + 2) * sizeof(wchar_t);  // double null-terminated
    const size_t totalBytes = sizeof(DROPFILES) + pathBytes;
    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, totalBytes);
    if (hMem == nullptr) {
        CloseClipboard();
        return false;
    }

    void* ptr = GlobalLock(hMem);
    if (ptr == nullptr) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }

    auto* df = static_cast<DROPFILES*>(ptr);
    df->pFiles = sizeof(DROPFILES);
    df->pt = POINT{0, 0};
    df->fNC = FALSE;
    df->fWide = TRUE;

    auto* destPath = reinterpret_cast<wchar_t*>(static_cast<char*>(ptr) + sizeof(DROPFILES));
    std::memcpy(destPath, clean.c_str(), clean.size() * sizeof(wchar_t));
    destPath[clean.size()] = L'\0';
    destPath[clean.size() + 1] = L'\0';
    GlobalUnlock(hMem);

    if (SetClipboardData(CF_HDROP, hMem) == nullptr) {
        GlobalFree(hMem);
        CloseClipboard();
        return false;
    }
    CloseClipboard();
    return true;
}

bool openTerminalAt(const std::wstring& path, bool isDir) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    const DWORD attrs = GetFileAttributesW(clean.c_str());
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        return false;
    }
    isDir = (attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;
    std::wstring dir = isDir ? clean : getParentDir(clean);
    if (dir.empty()) {
        return false;
    }
    const DWORD dirAttrs = GetFileAttributesW(dir.c_str());
    if (dirAttrs == INVALID_FILE_ATTRIBUTES || (dirAttrs & FILE_ATTRIBUTE_DIRECTORY) == 0) {
        return false;
    }

    const bool hasWt = (SearchPathW(nullptr, L"wt.exe", nullptr, 0, nullptr, nullptr) > 0);
    const std::wstring wtArgs = L"-d \"" + escapeQuoteArg(dir) + L"\"";

    if (isProcessElevated()) {
        if (hasWt && launchDeElevated(L"wt.exe", wtArgs, dir)) {
            return true;
        }
        // Fallback: pass working directory via lpDirectory with zero command-line path interpolation.
        return launchDeElevated(L"powershell.exe", L"-NoExit", dir);
    }

    if (hasWt) {
        SHELLEXECUTEINFOW sei{};
        sei.cbSize = sizeof(sei);
        sei.fMask = SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"open";
        sei.lpFile = L"wt.exe";
        sei.lpParameters = wtArgs.c_str();
        sei.lpDirectory = dir.c_str();
        sei.nShow = SW_SHOWNORMAL;

        if (ShellExecuteExW(&sei)) {
            return true;
        }
    }

    // Fallback: start powershell.exe with lpDirectory set to dir (no path interpolation in -Command).
    HINSTANCE res = ShellExecuteW(
        nullptr, L"open", L"powershell.exe", L"-NoExit", dir.c_str(), SW_SHOWNORMAL);
    return reinterpret_cast<INT_PTR>(res) > 32;
}

bool showPropertiesDialog(HWND hwnd, const std::wstring& path) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    ComInitGuard com;

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_INVOKEIDLIST;
    sei.hwnd = hwnd;
    sei.lpVerb = L"properties";
    sei.lpFile = clean.c_str();
    sei.nShow = SW_SHOW;
    return ShellExecuteExW(&sei) != FALSE;
}

bool deleteToRecycleBin(HWND hwnd, const std::wstring& path) {
    std::wstring clean = normalizeExplorerPath(path);
    if (clean.empty()) {
        return false;
    }
    ComInitGuard com;

    Microsoft::WRL::ComPtr<IShellItem> item;
    HRESULT hr = SHCreateItemFromParsingName(clean.c_str(), nullptr, IID_PPV_ARGS(&item));
    if (SUCCEEDED(hr) && item) {
        Microsoft::WRL::ComPtr<IFileOperation> fileOp;
        hr = CoCreateInstance(CLSID_FileOperation, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&fileOp));
        if (SUCCEEDED(hr) && fileOp) {
            if (hwnd != nullptr) {
                fileOp->SetOwnerWindow(hwnd);
            }
            fileOp->SetOperationFlags(FOF_ALLOWUNDO | FOF_WANTNUKEWARNING | FOFX_RECYCLEONDELETE);
            hr = fileOp->DeleteItem(item.Get(), nullptr);
            if (SUCCEEDED(hr)) {
                hr = fileOp->PerformOperations();
                BOOL aborted = FALSE;
                fileOp->GetAnyOperationsAborted(&aborted);
                return SUCCEEDED(hr) && aborted == FALSE;
            }
        }
    }

    // Fallback to SHFileOperationW with double-null-terminated buffer.
    std::vector<wchar_t> fromBuf(clean.size() + 2, L'\0');
    std::memcpy(fromBuf.data(), clean.c_str(), clean.size() * sizeof(wchar_t));

    SHFILEOPSTRUCTW op{};
    op.hwnd = hwnd;
    op.wFunc = FO_DELETE;
    op.pFrom = fromBuf.data();
    op.fFlags = FOF_ALLOWUNDO | FOF_WANTNUKEWARNING;
    int rc = SHFileOperationW(&op);
    return rc == 0 && op.fAnyOperationsAborted == FALSE;
}

std::optional<std::wstring> pickFolderDialog(HWND hwnd, const std::wstring& title) {
    ComInitGuard com;

    Microsoft::WRL::ComPtr<IFileOpenDialog> dialog;
    HRESULT hr = CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dialog));
    if (FAILED(hr) || !dialog) {
        return std::nullopt;
    }

    DWORD opts = 0;
    if (SUCCEEDED(dialog->GetOptions(&opts))) {
        dialog->SetOptions(opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    }
    if (!title.empty()) {
        dialog->SetTitle(title.c_str());
    }

    hr = dialog->Show(hwnd);
    if (FAILED(hr)) {
        return std::nullopt;
    }

    Microsoft::WRL::ComPtr<IShellItem> item;
    hr = dialog->GetResult(&item);
    if (FAILED(hr) || !item) {
        return std::nullopt;
    }

    PWSTR pszPath = nullptr;
    hr = item->GetDisplayName(SIGDN_FILESYSPATH, &pszPath);
    if (FAILED(hr) || pszPath == nullptr) {
        return std::nullopt;
    }

    std::wstring result(pszPath);
    CoTaskMemFree(pszPath);
    return result;
}

}  // namespace searcher
