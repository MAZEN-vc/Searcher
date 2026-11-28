#include "shell/startup_manager.hpp"
#include "util/com_guard.hpp"

#include <windows.h>
#include <objbase.h>
#include <oleauto.h>
#include <sddl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <taskschd.h>
#include <wrl/client.h>

#include <string>
#include <vector>

namespace searcher {
namespace {

constexpr wchar_t kRunKeyPath[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kRunValueName[] = L"Searcher";
constexpr wchar_t kTaskFolderName[] = L"Searcher";
constexpr wchar_t kTaskFolderPath[] = L"\\Searcher";
constexpr wchar_t kTaskName[] = L"SearcherElevated";

class BstrGuard {
public:
    explicit BstrGuard(const wchar_t* s) : bstr_(s ? SysAllocString(s) : nullptr) {}
    explicit BstrGuard(const std::wstring& s) : bstr_(SysAllocStringLen(s.data(), static_cast<UINT>(s.size()))) {}
    ~BstrGuard() {
        if (bstr_ != nullptr) {
            SysFreeString(bstr_);
        }
    }
    BstrGuard(const BstrGuard&) = delete;
    BstrGuard& operator=(const BstrGuard&) = delete;

    BSTR get() const { return bstr_; }

private:
    BSTR bstr_ = nullptr;
};

std::wstring getCurrentExePath() {
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        DWORD len = GetModuleFileNameW(nullptr, buf.data(), static_cast<DWORD>(buf.size()));
        if (len == 0) {
            return {};
        }
        if (len < buf.size()) {
            buf.resize(len);
            return buf;
        }
        buf.resize(buf.size() * 2);
    }
}

std::wstring getParentDir(const std::wstring& path) {
    const size_t pos = path.find_last_of(L"\\/");
    if (pos == std::wstring::npos) {
        return {};
    }
    return path.substr(0, pos);
}

HRESULT connectTaskService(Microsoft::WRL::ComPtr<ITaskService>& service) {
    HRESULT hr = CoCreateInstance(
        CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&service));
    if (FAILED(hr) || !service) {
        return hr;
    }
    VARIANT empty{};
    VariantInit(&empty);
    return service->Connect(empty, empty, empty, empty);
}

std::wstring canonicalizeWinPath(const std::wstring& path) {
    if (path.empty()) {
        return {};
    }
    std::wstring input = path;
    for (wchar_t& ch : input) {
        if (ch == L'/') {
            ch = L'\\';
        }
    }
    DWORD needed = GetFullPathNameW(input.c_str(), 0, nullptr, nullptr);
    if (needed == 0) {
        return {};
    }
    std::wstring out(needed, L'\0');
    DWORD written = GetFullPathNameW(input.c_str(), needed, out.data(), nullptr);
    if (written == 0 || written >= needed) {
        return {};
    }
    out.resize(written);
    if (out.rfind(L"\\\\?\\", 0) == 0 && out.rfind(L"\\\\?\\UNC\\", 0) != 0) {
        out = out.substr(4);
    }
    return out;
}

std::wstring getKnownFolderPrefix(REFKNOWNFOLDERID folderId) {
    PWSTR raw = nullptr;
    if (FAILED(SHGetKnownFolderPath(folderId, 0, nullptr, &raw)) || raw == nullptr) {
        return {};
    }
    std::wstring folder(raw);
    CoTaskMemFree(raw);
    folder = canonicalizeWinPath(folder);
    if (folder.empty()) {
        return {};
    }
    if (folder.back() != L'\\') {
        folder.push_back(L'\\');
    }
    return folder;
}

std::wstring getCurrentUserSidString() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return {};
    }
    DWORD needed = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &needed);
    if (needed == 0) {
        CloseHandle(hToken);
        return {};
    }
    std::vector<BYTE> buf(needed);
    if (!GetTokenInformation(hToken, TokenUser, buf.data(), needed, &needed)) {
        CloseHandle(hToken);
        return {};
    }
    CloseHandle(hToken);

    const auto* user = reinterpret_cast<const TOKEN_USER*>(buf.data());
    if (user == nullptr || user->User.Sid == nullptr) {
        return {};
    }
    LPWSTR sidStr = nullptr;
    if (!ConvertSidToStringSidW(user->User.Sid, &sidStr) || sidStr == nullptr) {
        return {};
    }
    std::wstring result(sidStr);
    LocalFree(sidStr);
    return result;
}

}  // namespace

bool isProcessElevated() {
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        return false;
    }
    TOKEN_ELEVATION elevation{};
    DWORD size = 0;
    const BOOL ok = GetTokenInformation(hToken, TokenElevation, &elevation, sizeof(elevation), &size);
    CloseHandle(hToken);
    return ok != FALSE && elevation.TokenIsElevated != 0;
}

bool isInstalledInProtectedLocation(const std::wstring& exePath) {
    const std::wstring rawTarget = exePath.empty() ? getCurrentExePath() : exePath;
    const std::wstring target = canonicalizeWinPath(rawTarget);
    if (target.size() < 4 || target[1] != L':' || target[2] != L'\\') {
        return false;
    }

    auto hasPrefix = [&](const std::wstring& prefix) -> bool {
        if (prefix.empty() || target.size() <= prefix.size()) {
            return false;
        }
        return _wcsnicmp(target.c_str(), prefix.c_str(), prefix.size()) == 0;
    };

    if (hasPrefix(getKnownFolderPrefix(FOLDERID_ProgramFiles))) {
        return true;
    }
    if (hasPrefix(getKnownFolderPrefix(FOLDERID_ProgramFilesX86))) {
        return true;
    }
    return false;
}

bool isRunAtStartupEnabled() {
    DWORD size = 0;
    LSTATUS st = RegGetValueW(
        HKEY_CURRENT_USER, kRunKeyPath, kRunValueName, RRF_RT_REG_SZ, nullptr, nullptr, &size);
    return st == ERROR_SUCCESS && size > sizeof(wchar_t);
}

bool setRunAtStartup(bool enable) {
    if (!enable) {
        bool regOk = false;
        HKEY hKey = nullptr;
        LSTATUS st = RegOpenKeyExW(HKEY_CURRENT_USER, kRunKeyPath, 0, KEY_SET_VALUE, &hKey);
        if (st == ERROR_FILE_NOT_FOUND) {
            regOk = true;
        } else if (st == ERROR_SUCCESS) {
            st = RegDeleteValueW(hKey, kRunValueName);
            RegCloseKey(hKey);
            regOk = (st == ERROR_SUCCESS || st == ERROR_FILE_NOT_FOUND);
        }
        if (isProcessElevated()) {
            removeElevatedTaskSelf();
        }
        return regOk;
    }

    if (isElevatedTaskInstalled()) {
        return true;
    }

    std::wstring exePath = getCurrentExePath();
    if (exePath.empty()) {
        return false;
    }
    std::wstring cmd = L"\"" + exePath + L"\" --minimized";

    HKEY hKey = nullptr;
    LSTATUS st = RegCreateKeyExW(
        HKEY_CURRENT_USER, kRunKeyPath, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &hKey, nullptr);
    if (st != ERROR_SUCCESS) {
        return false;
    }
    const DWORD byteLen = static_cast<DWORD>((cmd.size() + 1) * sizeof(wchar_t));
    st = RegSetValueExW(
        hKey,
        kRunValueName,
        0,
        REG_SZ,
        reinterpret_cast<const BYTE*>(cmd.c_str()),
        byteLen);
    RegCloseKey(hKey);
    return st == ERROR_SUCCESS;
}

bool isElevatedTaskInstalled() {
    ComInitGuard com;
    Microsoft::WRL::ComPtr<ITaskService> service;
    if (FAILED(connectTaskService(service))) {
        return false;
    }

    Microsoft::WRL::ComPtr<ITaskFolder> appFolder;
    HRESULT hr = service->GetFolder(BstrGuard(kTaskFolderPath).get(), &appFolder);
    if (FAILED(hr) || !appFolder) {
        return false;
    }

    Microsoft::WRL::ComPtr<IRegisteredTask> task;
    hr = appFolder->GetTask(BstrGuard(kTaskName).get(), &task);
    return SUCCEEDED(hr) && task != nullptr;
}

bool installElevatedTaskSelf() {
    ComInitGuard com;
    std::wstring exePath = getCurrentExePath();
    if (exePath.empty() || !isInstalledInProtectedLocation(exePath)) {
        return false;
    }
    const std::wstring userSid = getCurrentUserSidString();
    if (userSid.empty()) {
        return false;
    }
    std::wstring exeDir = getParentDir(exePath);

    Microsoft::WRL::ComPtr<ITaskService> service;
    if (FAILED(connectTaskService(service))) {
        return false;
    }

    Microsoft::WRL::ComPtr<ITaskFolder> rootFolder;
    HRESULT hr = service->GetFolder(BstrGuard(L"\\").get(), &rootFolder);
    if (FAILED(hr) || !rootFolder) {
        return false;
    }

    VARIANT empty{};
    VariantInit(&empty);

    Microsoft::WRL::ComPtr<ITaskFolder> appFolder;
    hr = rootFolder->GetFolder(BstrGuard(kTaskFolderName).get(), &appFolder);
    if (FAILED(hr) || !appFolder) {
        hr = rootFolder->CreateFolder(BstrGuard(kTaskFolderName).get(), empty, &appFolder);
        if (FAILED(hr) || !appFolder) {
            return false;
        }
    }

    Microsoft::WRL::ComPtr<ITaskDefinition> taskDef;
    hr = service->NewTask(0, &taskDef);
    if (FAILED(hr) || !taskDef) {
        return false;
    }

    Microsoft::WRL::ComPtr<IRegistrationInfo> regInfo;
    if (SUCCEEDED(taskDef->get_RegistrationInfo(&regInfo)) && regInfo) {
        regInfo->put_Author(BstrGuard(L"Searcher").get());
        regInfo->put_Description(BstrGuard(L"Launch Searcher elevated for full NTFS USN indexing").get());
    }

    Microsoft::WRL::ComPtr<IPrincipal> principal;
    if (FAILED(taskDef->get_Principal(&principal)) || !principal) {
        return false;
    }
    principal->put_UserId(BstrGuard(userSid).get());
    principal->put_LogonType(TASK_LOGON_INTERACTIVE_TOKEN);
    principal->put_RunLevel(TASK_RUNLEVEL_HIGHEST);

    Microsoft::WRL::ComPtr<ITaskSettings> settings;
    if (SUCCEEDED(taskDef->get_Settings(&settings)) && settings) {
        settings->put_Enabled(VARIANT_TRUE);
        settings->put_AllowDemandStart(VARIANT_FALSE);
        settings->put_DisallowStartIfOnBatteries(VARIANT_FALSE);
        settings->put_StopIfGoingOnBatteries(VARIANT_FALSE);
        settings->put_StartWhenAvailable(VARIANT_TRUE);
        settings->put_ExecutionTimeLimit(BstrGuard(L"PT0S").get());
        settings->put_MultipleInstances(TASK_INSTANCES_IGNORE_NEW);
    }

    Microsoft::WRL::ComPtr<ITriggerCollection> triggers;
    if (SUCCEEDED(taskDef->get_Triggers(&triggers)) && triggers) {
        Microsoft::WRL::ComPtr<ITrigger> trigger;
        if (SUCCEEDED(triggers->Create(TASK_TRIGGER_LOGON, &trigger)) && trigger) {
            Microsoft::WRL::ComPtr<ILogonTrigger> logonTrigger;
            if (SUCCEEDED(trigger.As(&logonTrigger)) && logonTrigger) {
                logonTrigger->put_UserId(BstrGuard(userSid).get());
                logonTrigger->put_Enabled(VARIANT_TRUE);
            }
        }
    }

    Microsoft::WRL::ComPtr<IActionCollection> actions;
    if (FAILED(taskDef->get_Actions(&actions)) || !actions) {
        return false;
    }

    Microsoft::WRL::ComPtr<IAction> action;
    if (FAILED(actions->Create(TASK_ACTION_EXEC, &action)) || !action) {
        return false;
    }

    Microsoft::WRL::ComPtr<IExecAction> execAction;
    if (FAILED(action.As(&execAction)) || !execAction) {
        return false;
    }
    execAction->put_Path(BstrGuard(exePath).get());
    execAction->put_Arguments(BstrGuard(L"--minimized").get());
    if (!exeDir.empty()) {
        execAction->put_WorkingDirectory(BstrGuard(exeDir).get());
    }

    Microsoft::WRL::ComPtr<IRegisteredTask> registeredTask;
    hr = appFolder->RegisterTaskDefinition(
        BstrGuard(kTaskName).get(),
        taskDef.Get(),
        TASK_CREATE_OR_UPDATE,
        empty,
        empty,
        TASK_LOGON_INTERACTIVE_TOKEN,
        empty,
        &registeredTask);
    if (SUCCEEDED(hr) && registeredTask != nullptr) {
        setRunAtStartup(false);
        return true;
    }
    return false;
}

bool removeElevatedTaskSelf() {
    ComInitGuard com;
    Microsoft::WRL::ComPtr<ITaskService> service;
    if (FAILED(connectTaskService(service))) {
        return false;
    }

    Microsoft::WRL::ComPtr<ITaskFolder> rootFolder;
    HRESULT hr = service->GetFolder(BstrGuard(L"\\").get(), &rootFolder);
    if (FAILED(hr) || !rootFolder) {
        return false;
    }

    Microsoft::WRL::ComPtr<ITaskFolder> appFolder;
    hr = rootFolder->GetFolder(BstrGuard(kTaskFolderName).get(), &appFolder);
    if (FAILED(hr) || !appFolder) {
        return true;  // Already absent
    }

    hr = appFolder->DeleteTask(BstrGuard(kTaskName).get(), 0);
    if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND)) {
        return false;
    }

    rootFolder->DeleteFolder(BstrGuard(kTaskFolderName).get(), 0);  // Ignore if non-empty
    return true;
}

bool launchElevatedTaskHelper(const std::wstring& flag) {
    std::wstring exePath = getCurrentExePath();
    if (exePath.empty()) {
        return false;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.fMask = SEE_MASK_NOCLOSEPROCESS;
    sei.lpVerb = L"runas";
    sei.lpFile = exePath.c_str();
    sei.lpParameters = flag.c_str();
    sei.nShow = SW_HIDE;

    if (!ShellExecuteExW(&sei)) {
        return false;
    }

    if (sei.hProcess != nullptr) {
        WaitForSingleObject(sei.hProcess, 15000);
        DWORD exitCode = 1;
        GetExitCodeProcess(sei.hProcess, &exitCode);
        CloseHandle(sei.hProcess);
        return exitCode == 0;
    }
    return true;
}

bool relaunchElevated(const std::wstring& extraArgs) {
    std::wstring exePath = getCurrentExePath();
    if (exePath.empty()) {
        return false;
    }

    SHELLEXECUTEINFOW sei{};
    sei.cbSize = sizeof(sei);
    sei.lpVerb = L"runas";
    sei.lpFile = exePath.c_str();
    sei.lpParameters = extraArgs.empty() ? nullptr : extraArgs.c_str();
    sei.nShow = SW_SHOWNORMAL;

    return ShellExecuteExW(&sei) != FALSE;
}

}  // namespace searcher
