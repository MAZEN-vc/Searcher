#include "shell/icon_cache.hpp"
#include "util/com_guard.hpp"

#include <windows.h>
#include <objbase.h>
#include <shellapi.h>
#include <wincodec.h>
#include <wrl/client.h>

#include <algorithm>
#include <cstring>

namespace searcher {
namespace {

std::wstring utf8ToWideLocal(const std::string& s) {
    if (s.empty()) {
        return {};
    }
    int len = MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), nullptr, 0);
    if (len <= 0) {
        return {};
    }
    std::wstring out(static_cast<size_t>(len), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), static_cast<int>(s.size()), out.data(), len);
    return out;
}

std::string normalizeExt(const std::string& extLower) {
    std::string ext = extLower;
    if (!ext.empty() && ext[0] == '.') {
        ext.erase(ext.begin());
    }
    for (char& ch : ext) {
        if (ch >= 'A' && ch <= 'Z') {
            ch = static_cast<char>(ch - 'A' + 'a');
        }
    }
    return ext;
}

bool isDriveRootPath(const std::wstring& path) {
    return path.size() == 3 && path[1] == L':' && (path[2] == L'\\' || path[2] == L'/');
}

bool isPerFileIconExt(const std::string& cleanExt) {
    return cleanExt == "exe" || cleanExt == "lnk" || cleanExt == "ico" || cleanExt == "url";
}

std::wstring toLowerWideKey(std::wstring s) {
    for (wchar_t& ch : s) {
        if (ch >= L'A' && ch <= L'Z') {
            ch = static_cast<wchar_t>(ch - L'A' + L'a');
        }
    }
    return s;
}

std::vector<uint8_t> encodeBgraToPng(
    UINT width,
    UINT height,
    std::vector<uint8_t>& bgraPixels,
    IWICImagingFactory* existingFactory = nullptr) {
    if (width == 0 || height == 0 || bgraPixels.size() < static_cast<size_t>(width) * height * 4) {
        return {};
    }

    Microsoft::WRL::ComPtr<IWICImagingFactory> factory(existingFactory);
    if (!factory) {
        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(hr) || !factory) {
            return {};
        }
    }

    Microsoft::WRL::ComPtr<IStream> stream;
    HRESULT hr = CreateStreamOnHGlobal(nullptr, TRUE, &stream);
    if (FAILED(hr) || !stream) {
        return {};
    }

    Microsoft::WRL::ComPtr<IWICBitmapEncoder> encoder;
    hr = factory->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder);
    if (FAILED(hr) || !encoder) {
        return {};
    }

    hr = encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        return {};
    }

    Microsoft::WRL::ComPtr<IWICBitmapFrameEncode> frame;
    hr = encoder->CreateNewFrame(&frame, nullptr);
    if (FAILED(hr) || !frame) {
        return {};
    }

    hr = frame->Initialize(nullptr);
    if (FAILED(hr)) {
        return {};
    }

    hr = frame->SetSize(width, height);
    if (FAILED(hr)) {
        return {};
    }

    WICPixelFormatGUID pixelFormat = GUID_WICPixelFormat32bppBGRA;
    hr = frame->SetPixelFormat(&pixelFormat);
    if (FAILED(hr)) {
        return {};
    }

    const UINT stride = width * 4;
    hr = frame->WritePixels(
        height, stride, static_cast<UINT>(bgraPixels.size()), bgraPixels.data());
    if (FAILED(hr)) {
        return {};
    }

    hr = frame->Commit();
    if (FAILED(hr)) {
        return {};
    }

    hr = encoder->Commit();
    if (FAILED(hr)) {
        return {};
    }

    STATSTG stat{};
    hr = stream->Stat(&stat, STATFLAG_NONAME);
    if (FAILED(hr) || stat.cbSize.QuadPart == 0) {
        return {};
    }

    HGLOBAL hGlobal = nullptr;
    hr = GetHGlobalFromStream(stream.Get(), &hGlobal);
    if (FAILED(hr) || hGlobal == nullptr) {
        return {};
    }

    const SIZE_T allocSize = GlobalSize(hGlobal);
    const SIZE_T byteSize = std::min<SIZE_T>(
        static_cast<SIZE_T>(stat.cbSize.QuadPart), allocSize);
    if (byteSize == 0) {
        return {};
    }

    const void* data = GlobalLock(hGlobal);
    if (data == nullptr) {
        return {};
    }

    std::vector<uint8_t> out(byteSize);
    std::memcpy(out.data(), data, byteSize);
    GlobalUnlock(hGlobal);
    return out;
}

std::vector<uint8_t> hiconToPngViaWic(HICON hIcon, IWICImagingFactory* existingFactory = nullptr) {
    Microsoft::WRL::ComPtr<IWICImagingFactory> factory(existingFactory);
    if (!factory) {
        HRESULT hr = CoCreateInstance(
            CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory));
        if (FAILED(hr) || !factory) {
            return {};
        }
    }

    Microsoft::WRL::ComPtr<IWICBitmap> wicBitmap;
    HRESULT hr = factory->CreateBitmapFromHICON(hIcon, &wicBitmap);
    if (FAILED(hr) || !wicBitmap) {
        return {};
    }

    Microsoft::WRL::ComPtr<IWICFormatConverter> converter;
    hr = factory->CreateFormatConverter(&converter);
    if (FAILED(hr) || !converter) {
        return {};
    }

    hr = converter->Initialize(
        wicBitmap.Get(),
        GUID_WICPixelFormat32bppBGRA,
        WICBitmapDitherTypeNone,
        nullptr,
        0.0,
        WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) {
        return {};
    }

    UINT width = 0;
    UINT height = 0;
    hr = converter->GetSize(&width, &height);
    if (FAILED(hr) || width == 0 || height == 0) {
        return {};
    }

    const UINT stride = width * 4;
    std::vector<uint8_t> pixels(static_cast<size_t>(stride) * height, 0);
    hr = converter->CopyPixels(nullptr, stride, static_cast<UINT>(pixels.size()), pixels.data());
    if (FAILED(hr)) {
        return {};
    }

    return encodeBgraToPng(width, height, pixels, factory.Get());
}

std::vector<uint8_t> hiconToPng(HICON hIcon, IWICImagingFactory* wicFactory = nullptr) {
    if (hIcon == nullptr) {
        return {};
    }

    std::vector<uint8_t> wicPng = hiconToPngViaWic(hIcon, wicFactory);
    if (!wicPng.empty()) {
        return wicPng;
    }

    ICONINFO ii{};
    if (!GetIconInfo(hIcon, &ii)) {
        return {};
    }

    struct IconInfoGuard {
        ICONINFO& info;
        ~IconInfoGuard() {
            if (info.hbmColor) {
                DeleteObject(info.hbmColor);
            }
            if (info.hbmMask) {
                DeleteObject(info.hbmMask);
            }
        }
    } iiGuard{ii};

    BITMAP bm{};
    bool monochrome = false;
    if (ii.hbmColor != nullptr) {
        if (GetObjectW(ii.hbmColor, sizeof(bm), &bm) == 0) {
            return {};
        }
    } else if (ii.hbmMask != nullptr) {
        if (GetObjectW(ii.hbmMask, sizeof(bm), &bm) == 0) {
            return {};
        }
        monochrome = true;
    } else {
        return {};
    }

    const int width = bm.bmWidth;
    const int height = monochrome ? (bm.bmHeight / 2) : bm.bmHeight;
    if (width <= 0 || height <= 0) {
        return {};
    }

    HDC hdc = CreateCompatibleDC(nullptr);
    if (hdc == nullptr) {
        return {};
    }
    struct DcGuard {
        HDC dc;
        ~DcGuard() { DeleteDC(dc); }
    } dcGuard{hdc};

    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bi.bmiHeader.biWidth = width;
    bi.bmiHeader.biHeight = -height;  // top-down
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;

    const size_t pixelCount = static_cast<size_t>(width) * static_cast<size_t>(height);
    std::vector<uint8_t> pixels(pixelCount * 4, 0);

    if (ii.hbmColor != nullptr) {
        if (GetDIBits(hdc, ii.hbmColor, 0, static_cast<UINT>(height), pixels.data(), &bi, DIB_RGB_COLORS) == 0) {
            return {};
        }

        bool hasAlpha = false;
        for (size_t i = 3; i < pixels.size(); i += 4) {
            if (pixels[i] != 0) {
                hasAlpha = true;
                break;
            }
        }

        if (!hasAlpha && ii.hbmMask != nullptr) {
            std::vector<uint8_t> maskPixels(pixelCount * 4, 0);
            if (GetDIBits(hdc, ii.hbmMask, 0, static_cast<UINT>(height), maskPixels.data(), &bi, DIB_RGB_COLORS) != 0) {
                for (size_t i = 0; i < pixelCount; ++i) {
                    const size_t off = i * 4;
                    const bool maskOpaque = (maskPixels[off] == 0 && maskPixels[off + 1] == 0 && maskPixels[off + 2] == 0);
                    const bool hasColor = (pixels[off] != 0 || pixels[off + 1] != 0 || pixels[off + 2] != 0);
                    pixels[off + 3] = (maskOpaque || hasColor) ? 255 : 0;
                }
            } else {
                for (size_t i = 3; i < pixels.size(); i += 4) {
                    pixels[i] = 255;
                }
            }
        }
    } else {
        // Pure monochrome icon: top half is AND mask, bottom half is XOR mask.
        BITMAPINFO maskBi = bi;
        maskBi.bmiHeader.biHeight = -(height * 2);
        std::vector<uint8_t> mono(pixelCount * 2 * 4, 0);
        if (GetDIBits(hdc, ii.hbmMask, 0, static_cast<UINT>(height * 2), mono.data(), &maskBi, DIB_RGB_COLORS) == 0) {
            return {};
        }
        const size_t halfOffset = pixelCount * 4;
        for (size_t i = 0; i < pixelCount; ++i) {
            const size_t off = i * 4;
            const bool andZero = (mono[off] == 0);
            const bool xorNonZero = (mono[halfOffset + off] != 0);
            if (andZero) {
                const uint8_t v = xorNonZero ? 255 : 0;
                pixels[off + 0] = v;
                pixels[off + 1] = v;
                pixels[off + 2] = v;
                pixels[off + 3] = 255;
            } else {
                pixels[off + 0] = 0;
                pixels[off + 1] = 0;
                pixels[off + 2] = 0;
                pixels[off + 3] = xorNonZero ? 255 : 0;
            }
        }
    }

    return encodeBgraToPng(static_cast<UINT>(width), static_cast<UINT>(height), pixels, wicFactory);
}

std::vector<uint8_t> extractShellIconPng(
    const std::wstring& fullPath,
    const std::string& cleanExt,
    bool isDir,
    bool /*large*/,
    bool uniqueByPath,
    IWICImagingFactory* wicFactory) {
    ComInitGuard com;
    // Always extract 32x32 large shell icons so icons look crisp in both rows and preview
    const UINT sizeFlag = SHGFI_LARGEICON;

    SHFILEINFOW sfi{};
    DWORD_PTR ok = 0;

    if (uniqueByPath && !fullPath.empty()) {
        ok = SHGetFileInfoW(fullPath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | sizeFlag);
    }

    if (ok == 0 || sfi.hIcon == nullptr) {
        std::wstring synthetic;
        DWORD attrs = isDir ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL;
        if (isDir) {
            synthetic = L"folder";
        } else if (cleanExt.empty()) {
            synthetic = L"file";
        } else {
            synthetic = L"file." + utf8ToWideLocal(cleanExt);
        }
        ok = SHGetFileInfoW(
            synthetic.c_str(), attrs, &sfi, sizeof(sfi), SHGFI_ICON | sizeFlag | SHGFI_USEFILEATTRIBUTES);
    }

    if ((ok == 0 || sfi.hIcon == nullptr) && !fullPath.empty()) {
        ok = SHGetFileInfoW(fullPath.c_str(), 0, &sfi, sizeof(sfi), SHGFI_ICON | sizeFlag);
    }

    if (ok == 0 || sfi.hIcon == nullptr) {
        return {};
    }

    std::vector<uint8_t> png = hiconToPng(sfi.hIcon, wicFactory);
    DestroyIcon(sfi.hIcon);
    return png;
}

}  // namespace

IconCache::IconCache(size_t maxUniqueEntries)
    : maxUniqueEntries_(std::max<size_t>(16, maxUniqueEntries)) {}

IconPngPtr IconCache::tryGetCachedIconPng(
    const std::wstring& fullPath,
    const std::string& extLower,
    bool isDir,
    bool /*large*/) {
    const std::string cleanExt = normalizeExt(extLower);
    const bool driveRoot = isDriveRootPath(fullPath);
    const bool uniqueByPath = driveRoot || (!isDir && isPerFileIconExt(cleanExt));

    std::lock_guard<std::mutex> lock(mutex_);
    if (uniqueByPath && !fullPath.empty()) {
        const std::wstring lruKey = toLowerWideKey(fullPath);
        auto it = lruMap_.find(lruKey);
        if (it != lruMap_.end()) {
            lruList_.splice(lruList_.begin(), lruList_, it->second);
            return it->second->png;
        }
        return nullptr;
    }

    const std::string extKey =
        std::string(isDir ? "D:" : "F:") + (isDir ? "" : cleanExt);
    auto it = extCache_.find(extKey);
    if (it != extCache_.end()) {
        return it->second;
    }
    return nullptr;
}

IconPngPtr IconCache::getIconPng(
    const std::wstring& fullPath,
    const std::string& extLower,
    bool isDir,
    bool large,
    IWICImagingFactory* wicFactory) {
    const std::string cleanExt = normalizeExt(extLower);
    const bool driveRoot = isDriveRootPath(fullPath);
    const bool uniqueByPath = driveRoot || (!isDir && isPerFileIconExt(cleanExt));

    if (uniqueByPath && !fullPath.empty()) {
        const std::wstring lruKey = toLowerWideKey(fullPath);
        {
            std::lock_guard<std::mutex> lock(mutex_);
            auto it = lruMap_.find(lruKey);
            if (it != lruMap_.end()) {
                lruList_.splice(lruList_.begin(), lruList_, it->second);
                return it->second->png;
            }
        }

        std::vector<uint8_t> png = extractShellIconPng(fullPath, cleanExt, isDir, large, true, wicFactory);
        if (png.empty()) {
            return nullptr;
        }
        auto sharedPng = std::make_shared<const std::vector<uint8_t>>(std::move(png));
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = lruMap_.find(lruKey);
        if (it != lruMap_.end()) {
            lruList_.splice(lruList_.begin(), lruList_, it->second);
            return it->second->png;
        }
        while (lruList_.size() >= maxUniqueEntries_) {
            lruMap_.erase(lruList_.back().key);
            lruList_.pop_back();
        }
        lruList_.push_front(LruEntry{lruKey, sharedPng});
        lruMap_[lruKey] = lruList_.begin();
        return sharedPng;
    }

    const std::string extKey =
        std::string(isDir ? "D:" : "F:") + (isDir ? "" : cleanExt);
    {
        std::lock_guard<std::mutex> lock(mutex_);
        auto it = extCache_.find(extKey);
        if (it != extCache_.end()) {
            return it->second;
        }
    }

    std::vector<uint8_t> png = extractShellIconPng(fullPath, cleanExt, isDir, large, false, wicFactory);
    if (png.empty()) {
        return nullptr;
    }
    auto sharedPng = std::make_shared<const std::vector<uint8_t>>(std::move(png));
    std::lock_guard<std::mutex> lock(mutex_);
    constexpr size_t kMaxExtCacheEntries = 2048;
    if (extCache_.size() >= kMaxExtCacheEntries && extCache_.find(extKey) == extCache_.end()) {
        extCache_.erase(extCache_.begin());
    }
    auto [it, inserted] = extCache_.emplace(extKey, sharedPng);
    return it->second;
}

void IconCache::clear() {
    std::lock_guard<std::mutex> lock(mutex_);
    extCache_.clear();
    lruList_.clear();
    lruMap_.clear();
}

}  // namespace searcher
