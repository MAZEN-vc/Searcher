#pragma once

#include <string>

namespace searcher {

bool isProcessElevated();
bool isInstalledInProtectedLocation(const std::wstring& exePath = L"");

bool isRunAtStartupEnabled();
bool setRunAtStartup(bool enable);

bool isElevatedTaskInstalled();
bool installElevatedTaskSelf();
bool removeElevatedTaskSelf();

bool launchElevatedTaskHelper(const std::wstring& flag);
bool relaunchElevated(const std::wstring& extraArgs = L"--relaunch");

}  // namespace searcher
