#pragma once

#include <objbase.h>

namespace searcher {

class ComInitGuard {
public:
    ComInitGuard() {
        hr_ = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        shouldUninit_ = (hr_ == S_OK || hr_ == S_FALSE);
    }

    ~ComInitGuard() {
        if (shouldUninit_) {
            CoUninitialize();
        }
    }

    ComInitGuard(const ComInitGuard&) = delete;
    ComInitGuard& operator=(const ComInitGuard&) = delete;

    HRESULT hr() const noexcept { return hr_; }

private:
    HRESULT hr_ = E_FAIL;
    bool shouldUninit_ = false;
};

} // namespace searcher
