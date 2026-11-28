#include "app/updater.hpp"
#include "app/window_manager.hpp"
#include "config/frecency.hpp"
#include "config/settings.hpp"
#include "index/file_index.hpp"
#include "index/index_manager.hpp"
#include "search/search_engine.hpp"
#include "shell/startup_manager.hpp"
#include "util/paths.hpp"

#include <windows.h>
#include <objbase.h>
#include <sddl.h>
#include <shellapi.h>

#include <string>

namespace {

constexpr wchar_t kSingleInstanceMutex[] = L"Local\\Searcher_App_Mutex";
constexpr wchar_t kMainWindowClass[] = L"SearcherMainWindowClass";

struct MutexSecurity {
    PSECURITY_DESCRIPTOR sd = nullptr;
    SECURITY_ATTRIBUTES sa{};
    bool valid = false;

    MutexSecurity() {
        // Grant SYNCHRONIZE (0x00100000) | MUTEX_MODIFY_STATE (0x00000001) to Authenticated Users
        // so non-elevated and elevated instances can reliably detect each other.
        if (ConvertStringSecurityDescriptorToSecurityDescriptorW(
                L"D:(A;;0x00100001;;;AU)", SDDL_REVISION_1, &sd, nullptr)) {
            sa.nLength = sizeof(sa);
            sa.lpSecurityDescriptor = sd;
            sa.bInheritHandle = FALSE;
            valid = true;
        }
    }
    ~MutexSecurity() {
        if (sd != nullptr) {
            LocalFree(sd);
        }
    }
    MutexSecurity(const MutexSecurity&) = delete;
    MutexSecurity& operator=(const MutexSecurity&) = delete;

    SECURITY_ATTRIBUTES* get() { return valid ? &sa : nullptr; }
};

HANDLE acquireSingleInstanceMutex(MutexSecurity& sec, bool& alreadyExistsOut) {
    SetLastError(ERROR_SUCCESS);
    HANDLE hMutex = CreateMutexW(sec.get(), FALSE, kSingleInstanceMutex);
    const DWORD lastErr = GetLastError();
    alreadyExistsOut =
        (hMutex != nullptr && lastErr == ERROR_ALREADY_EXISTS) ||
        (hMutex == nullptr && lastErr == ERROR_ACCESS_DENIED);
    return hMutex;
}

struct CliFlags {
    bool minimized = false;
    bool installElevatedTask = false;
    bool removeElevatedTask = false;
    bool quit = false;
    bool relaunch = false;
    bool applyUpdate = false;
    unsigned long applyUpdatePid = 0;
    std::wstring applyUpdateTargetDir;
    std::wstring applyUpdateStageDir;
    std::wstring cleanupUpdateDir;
    std::wstring devUiDir;
};

CliFlags parseCliFlags() {
    CliFlags flags;
    int argc = 0;
    LPWSTR* argv = CommandLineToArgvW(GetCommandLineW(), &argc);
    if (argv == nullptr) {
        return flags;
    }
    for (int i = 1; i < argc; ++i) {
        std::wstring arg = argv[i];
        if (arg == L"--minimized") {
            flags.minimized = true;
        } else if (arg == L"--install-elevated-task") {
            flags.installElevatedTask = true;
        } else if (arg == L"--remove-elevated-task") {
            flags.removeElevatedTask = true;
        } else if (arg == L"--quit") {
            flags.quit = true;
        } else if (arg == L"--relaunch") {
            flags.relaunch = true;
        } else if (arg == L"--apply-update" && i + 3 < argc) {
            flags.applyUpdate = true;
            flags.applyUpdatePid = wcstoul(argv[++i], nullptr, 10);
            flags.applyUpdateTargetDir = argv[++i];
            flags.applyUpdateStageDir = argv[++i];
        } else if (arg == L"--cleanup-update" && i + 1 < argc) {
            flags.cleanupUpdateDir = argv[++i];
        } else if (arg == L"--dev-ui" && i + 1 < argc) {
            flags.devUiDir = argv[++i];
        }
    }
    LocalFree(argv);
    return flags;
}

int sendQuitToExistingInstance() {
    HWND existing = FindWindowW(kMainWindowClass, nullptr);
    if (existing == nullptr) {
        return 0;
    }

    DWORD pid = 0;
    GetWindowThreadProcessId(existing, &pid);
    HANDLE hProc = (pid != 0) ? OpenProcess(SYNCHRONIZE, FALSE, pid) : nullptr;

    PostMessageW(existing, searcher::WindowManager::quitWindowMessage(), 0, 0);

    if (hProc != nullptr) {
        WaitForSingleObject(hProc, 5000);
        CloseHandle(hProc);
    }
    return 0;
}

bool isProcessPidElevated(DWORD pid) {
    if (pid == 0) {
        return false;
    }
    HANDLE hProc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (hProc == nullptr) {
        return true;
    }
    bool elevated = true;
    HANDLE hToken = nullptr;
    if (OpenProcessToken(hProc, TOKEN_QUERY, &hToken)) {
        TOKEN_ELEVATION elevation{};
        DWORD size = 0;
        if (GetTokenInformation(hToken, TokenElevation, &elevation, sizeof(elevation), &size)) {
            elevated = (elevation.TokenIsElevated != 0);
        }
        CloseHandle(hToken);
    }
    CloseHandle(hProc);
    return elevated;
}

}  // namespace

int WINAPI wWinMain(HINSTANCE hInstance, HINSTANCE /*hPrevInstance*/, PWSTR /*pCmdLine*/, int /*nCmdShow*/) {
    HRESULT comHr = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);

    const CliFlags cli = parseCliFlags();

    if (cli.installElevatedTask) {
        const bool ok = searcher::installElevatedTaskSelf();
        if (SUCCEEDED(comHr)) CoUninitialize();
        return ok ? 0 : 1;
    }

    if (cli.removeElevatedTask) {
        const bool ok = searcher::removeElevatedTaskSelf();
        if (SUCCEEDED(comHr)) CoUninitialize();
        return ok ? 0 : 1;
    }

    if (cli.quit) {
        const int rc = sendQuitToExistingInstance();
        if (SUCCEEDED(comHr)) CoUninitialize();
        return rc;
    }

    if (cli.applyUpdate) {
        const bool ok = searcher::applyStagedPortableUpdate(
            cli.applyUpdatePid, cli.applyUpdateTargetDir, cli.applyUpdateStageDir);
        if (SUCCEEDED(comHr)) CoUninitialize();
        return ok ? 0 : 1;
    }

    MutexSecurity mutexSec;
    bool alreadyExists = false;
    HANDLE hMutex = acquireSingleInstanceMutex(mutexSec, alreadyExists);
    if (alreadyExists) {
        if (cli.relaunch) {
            // Wait up to 5 seconds for previous instance to exit during elevation handoff.
            for (int attempt = 0; attempt < 100; ++attempt) {
                if (hMutex != nullptr) {
                    CloseHandle(hMutex);
                    hMutex = nullptr;
                }
                Sleep(50);
                hMutex = acquireSingleInstanceMutex(mutexSec, alreadyExists);
                if (!alreadyExists) {
                    break;
                }
            }
        } else if (cli.minimized && searcher::isProcessElevated()) {
            bool quitSent = false;
            for (int waitWin = 0; waitWin < 10 && alreadyExists; ++waitWin) {
                HWND existing = FindWindowW(kMainWindowClass, nullptr);
                if (existing != nullptr) {
                    DWORD pid = 0;
                    GetWindowThreadProcessId(existing, &pid);
                    if (pid != 0 && pid != GetCurrentProcessId() && !isProcessPidElevated(pid)) {
                        PostMessageW(existing, searcher::WindowManager::quitWindowMessage(), 0, 0);
                        quitSent = true;
                    }
                    break;
                }
                if (hMutex != nullptr) {
                    CloseHandle(hMutex);
                    hMutex = nullptr;
                }
                Sleep(50);
                hMutex = acquireSingleInstanceMutex(mutexSec, alreadyExists);
            }
            if (quitSent && alreadyExists) {
                // Wait up to 3 seconds for the non-elevated instance to release the mutex.
                for (int attempt = 0; attempt < 60; ++attempt) {
                    if (hMutex != nullptr) {
                        CloseHandle(hMutex);
                        hMutex = nullptr;
                    }
                    Sleep(50);
                    hMutex = acquireSingleInstanceMutex(mutexSec, alreadyExists);
                    if (!alreadyExists) {
                        break;
                    }
                }
            }
        }
        if (alreadyExists) {
            if (!cli.minimized) {
                HWND existing = FindWindowW(kMainWindowClass, nullptr);
                if (existing != nullptr) {
                    AllowSetForegroundWindow(ASFW_ANY);
                    PostMessageW(existing, searcher::WindowManager::activateWindowMessage(), 0, 0);
                }
            }
            if (hMutex != nullptr) {
                CloseHandle(hMutex);
            }
            if (SUCCEEDED(comHr)) CoUninitialize();
            return 0;
        }
    }

    searcher::ensureDirExists(searcher::getDataDir());
    if (!cli.cleanupUpdateDir.empty()) {
        searcher::scheduleUpdateCleanup(cli.cleanupUpdateDir);
    }

    const std::wstring settingsPath = searcher::AppSettings::defaultFilePath();
    const bool settingsMissing = (GetFileAttributesW(settingsPath.c_str()) == INVALID_FILE_ATTRIBUTES);
    searcher::AppSettings settings = searcher::AppSettings::loadFromDisk(settingsPath);
    if (settingsMissing) {
        settings.saveToDisk(settingsPath);
    }

    searcher::FrecencyStore frecency;
    frecency.load();

    searcher::FileIndex index;
    searcher::IndexManager indexManager(index, settings);
    searcher::SearchEngine searchEngine(index, frecency);
    searchEngine.updateSettings(settings);

    searcher::LaunchOptions launchOpts;
    launchOpts.minimized = cli.minimized;
    launchOpts.devUiDir = cli.devUiDir;

    int exitCode = 0;
    {
        searcher::WindowManager windowManager(
            hInstance, index, frecency, indexManager, searchEngine, settings, std::move(launchOpts));
        if (!windowManager.initialize()) {
            exitCode = 1;
        } else {
            MSG msg{};
            while (GetMessageW(&msg, nullptr, 0, 0) > 0) {
                TranslateMessage(&msg);
                DispatchMessageW(&msg);
            }
            exitCode = static_cast<int>(msg.wParam);
            windowManager.shutdown();
        }
    }

    if (hMutex != nullptr) {
        CloseHandle(hMutex);
    }
    if (SUCCEEDED(comHr)) {
        CoUninitialize();
    }
    return exitCode;
}
