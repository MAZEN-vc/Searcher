#include "index/ntfs_engine.hpp"
#include "index/crawler_engine.hpp"
#include "util/paths.hpp"
#include "util/utf8.hpp"

#include <winioctl.h>

#include <algorithm>
#include <cstring>
#include <queue>
#include <unordered_map>
#include <unordered_set>
#include <vector>

namespace searcher {

namespace {

std::wstring makeVolumeDevicePath(std::string_view driveLetter) {
    char ch = driveLetter.empty() ? 'C' : driveLetter[0];
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
    std::wstring p = L"\\\\.\\";
    p.push_back(static_cast<wchar_t>(ch));
    p.push_back(L':');
    return p;
}

std::wstring makeRootDirPath(std::string_view driveLetter) {
    char ch = driveLetter.empty() ? 'C' : driveLetter[0];
    if (ch >= 'a' && ch <= 'z') ch = static_cast<char>(ch - ('a' - 'A'));
    std::wstring p = L"\\\\?\\";
    p.push_back(static_cast<wchar_t>(ch));
    p += L":\\";
    return p;
}

std::optional<uint64_t> queryRootFrn(std::string_view driveLetter) {
    const std::wstring rootPath = makeRootDirPath(driveLetter);
    HANDLE hRoot = CreateFileW(
        rootPath.c_str(),
        FILE_READ_ATTRIBUTES,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_BACKUP_SEMANTICS,
        nullptr
    );
    if (hRoot == INVALID_HANDLE_VALUE) {
        return std::nullopt;
    }
    BY_HANDLE_FILE_INFORMATION info{};
    const BOOL ok = GetFileInformationByHandle(hRoot, &info);
    CloseHandle(hRoot);
    if (!ok) {
        return std::nullopt;
    }
    return (static_cast<uint64_t>(info.nFileIndexHigh) << 32) | info.nFileIndexLow;
}

bool queryUsnJournal(HANDLE hVol, USN_JOURNAL_DATA_V1& outData, DWORD& outErr) {
    DWORD bytes = 0;
    if (DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &outData, sizeof(outData), &bytes, nullptr)) {
        return true;
    }
    outErr = GetLastError();
    if (outErr == ERROR_INVALID_PARAMETER) {
        USN_JOURNAL_DATA_V0 v0{};
        if (DeviceIoControl(hVol, FSCTL_QUERY_USN_JOURNAL, nullptr, 0, &v0, sizeof(v0), &bytes, nullptr)) {
            outData.UsnJournalID = v0.UsnJournalID;
            outData.FirstUsn = v0.FirstUsn;
            outData.NextUsn = v0.NextUsn;
            outData.LowestValidUsn = v0.LowestValidUsn;
            outData.MaxUsn = v0.MaxUsn;
            outData.MaximumSize = v0.MaximumSize;
            outData.AllocationDelta = v0.AllocationDelta;
            outData.MinSupportedMajorVersion = 2;
            outData.MaxSupportedMajorVersion = 2;
            return true;
        }
        outErr = GetLastError();
    }
    return false;
}

struct ParsedUsnRecord {
    uint64_t frn = 0;
    uint64_t parentFrn = 0;
    int64_t usn = 0;
    DWORD reason = 0;
    DWORD attrs = 0;
    std::wstring_view fileName;
};

bool parseUsnRecord(const uint8_t* ptr, DWORD remainingBytes, DWORD& outRecordLen, ParsedUsnRecord& out) {
    if (remainingBytes < sizeof(USN_RECORD_COMMON_HEADER)) {
        return false;
    }
    const auto* hdr = reinterpret_cast<const USN_RECORD_COMMON_HEADER*>(ptr);
    if (hdr->RecordLength < sizeof(USN_RECORD_COMMON_HEADER) || hdr->RecordLength > remainingBytes) {
        return false;
    }
    outRecordLen = hdr->RecordLength;

    if (hdr->MajorVersion == 2 && hdr->RecordLength >= sizeof(USN_RECORD_V2)) {
        const auto* r2 = reinterpret_cast<const USN_RECORD_V2*>(ptr);
        if (static_cast<DWORD>(r2->FileNameOffset) + static_cast<DWORD>(r2->FileNameLength) > r2->RecordLength) {
            return false;
        }
        out.frn = r2->FileReferenceNumber;
        out.parentFrn = r2->ParentFileReferenceNumber;
        out.usn = r2->Usn;
        out.reason = r2->Reason;
        out.attrs = r2->FileAttributes;
        out.fileName = std::wstring_view(
            reinterpret_cast<const wchar_t*>(ptr + r2->FileNameOffset),
            r2->FileNameLength / sizeof(wchar_t)
        );
        return true;
    }

    if (hdr->MajorVersion == 3 && hdr->RecordLength >= sizeof(USN_RECORD_V3)) {
        const auto* r3 = reinterpret_cast<const USN_RECORD_V3*>(ptr);
        if (static_cast<DWORD>(r3->FileNameOffset) + static_cast<DWORD>(r3->FileNameLength) > r3->RecordLength) {
            return false;
        }
        std::memcpy(&out.frn, r3->FileReferenceNumber.Identifier, sizeof(uint64_t));
        std::memcpy(&out.parentFrn, r3->ParentFileReferenceNumber.Identifier, sizeof(uint64_t));
        out.usn = r3->Usn;
        out.reason = r3->Reason;
        out.attrs = r3->FileAttributes;
        out.fileName = std::wstring_view(
            reinterpret_cast<const wchar_t*>(ptr + r3->FileNameOffset),
            r3->FileNameLength / sizeof(wchar_t)
        );
        return true;
    }

    return false;
}

uint8_t attrsToEntryFlags(DWORD attrs, bool hasMeta) {
    uint8_t flags = 0;
    if (attrs & FILE_ATTRIBUTE_DIRECTORY) flags |= EntryFlags::IsDir;
    if (attrs & FILE_ATTRIBUTE_HIDDEN) flags |= EntryFlags::IsHidden;
    if (attrs & FILE_ATTRIBUTE_SYSTEM) flags |= EntryFlags::IsSystem;
    if (hasMeta) flags |= EntryFlags::HasMeta;
    return flags;
}

struct RawMftRecord {
    uint64_t frn = 0;
    uint64_t parentFrn = 0;
    std::string nameUtf8;
    std::string lowerNameUtf8;
    DWORD attrs = 0;
};

} // namespace

bool NtfsEngine::canAccessUsnJournal(std::string_view driveLetter) {
    const std::wstring devPath = makeVolumeDevicePath(driveLetter);
    HANDLE hVol = CreateFileW(
        devPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hVol == INVALID_HANDLE_VALUE) {
        return false;
    }
    USN_JOURNAL_DATA_V1 journal{};
    DWORD err = 0;
    const bool ok = queryUsnJournal(hVol, journal, err);
    CloseHandle(hVol);
    return ok;
}

bool NtfsEngine::verifyJournalContinuity(
    std::string_view driveLetter,
    uint64_t expectedJournalId,
    int64_t expectedNextUsn
) {
    const std::wstring devPath = makeVolumeDevicePath(driveLetter);
    HANDLE hVol = CreateFileW(
        devPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hVol == INVALID_HANDLE_VALUE) {
        return false;
    }
    USN_JOURNAL_DATA_V1 journal{};
    DWORD err = 0;
    const bool ok = queryUsnJournal(hVol, journal, err);
    CloseHandle(hVol);
    if (!ok) {
        return false;
    }
    return journal.UsnJournalID == expectedJournalId &&
           expectedNextUsn >= journal.FirstUsn &&
           expectedNextUsn <= journal.NextUsn;
}

NtfsEnumStatus NtfsEngine::enumerateVolume(
    FileIndex& index,
    uint16_t volumeIdx,
    std::string_view driveLetter,
    const ExclusionFilter& filter,
    std::atomic<bool>& cancelFlag,
    std::function<void(size_t discoveredCount)> progressCb
) {
    const auto rootFrnOpt = queryRootFrn(driveLetter);
    if (!rootFrnOpt.has_value()) {
        return NtfsEnumStatus::Error;
    }
    const uint64_t rootFrn = *rootFrnOpt;

    const std::wstring devPath = makeVolumeDevicePath(driveLetter);
    HANDLE hVol = CreateFileW(
        devPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_ATTRIBUTE_NORMAL,
        nullptr
    );
    if (hVol == INVALID_HANDLE_VALUE) {
        const DWORD err = GetLastError();
        if (err == ERROR_ACCESS_DENIED || err == ERROR_PRIVILEGE_NOT_HELD) {
            return NtfsEnumStatus::AccessDenied;
        }
        return NtfsEnumStatus::Error;
    }

    USN_JOURNAL_DATA_V1 journal{};
    DWORD qErr = 0;
    if (!queryUsnJournal(hVol, journal, qErr)) {
        CloseHandle(hVol);
        if (qErr == ERROR_ACCESS_DENIED) return NtfsEnumStatus::AccessDenied;
        if (qErr == ERROR_JOURNAL_NOT_ACTIVE || qErr == ERROR_INVALID_FUNCTION || qErr == ERROR_NOT_SUPPORTED) {
            return NtfsEnumStatus::NotSupported;
        }
        return NtfsEnumStatus::Error;
    }

    std::vector<RawMftRecord> records;
    records.reserve(131072);
    size_t lastReportedCount = 0;

    std::vector<uint8_t> buffer(256 * 1024);
    bool useV1 = true;

    MFT_ENUM_DATA_V1 medV1{};
    medV1.StartFileReferenceNumber = 0;
    medV1.LowUsn = 0;
    medV1.HighUsn = journal.NextUsn;
    medV1.MinMajorVersion = 2;
    medV1.MaxMajorVersion = 3;

    MFT_ENUM_DATA_V0 medV0{};
    medV0.StartFileReferenceNumber = 0;
    medV0.LowUsn = 0;
    medV0.HighUsn = journal.NextUsn;

    for (;;) {
        if (cancelFlag.load(std::memory_order_relaxed)) {
            CloseHandle(hVol);
            return NtfsEnumStatus::Cancelled;
        }

        DWORD bytesReturned = 0;
        BOOL ok = FALSE;
        if (useV1) {
            ok = DeviceIoControl(
                hVol,
                FSCTL_ENUM_USN_DATA,
                &medV1,
                sizeof(medV1),
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                &bytesReturned,
                nullptr
            );
            if (!ok && GetLastError() == ERROR_INVALID_PARAMETER && records.empty()) {
                useV1 = false;
                medV0.StartFileReferenceNumber = medV1.StartFileReferenceNumber;
                continue;
            }
        } else {
            ok = DeviceIoControl(
                hVol,
                FSCTL_ENUM_USN_DATA,
                &medV0,
                sizeof(medV0),
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                &bytesReturned,
                nullptr
            );
        }

        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_HANDLE_EOF) {
                break;
            }
            CloseHandle(hVol);
            if (err == ERROR_ACCESS_DENIED) return NtfsEnumStatus::AccessDenied;
            return NtfsEnumStatus::Error;
        }

        if (bytesReturned <= sizeof(USN)) {
            break;
        }

        const USN nextStart = *reinterpret_cast<const USN*>(buffer.data());
        if (useV1) {
            medV1.StartFileReferenceNumber = static_cast<DWORDLONG>(nextStart);
        } else {
            medV0.StartFileReferenceNumber = static_cast<DWORDLONG>(nextStart);
        }

        DWORD offset = sizeof(USN);
        while (offset < bytesReturned) {
            DWORD recLen = 0;
            ParsedUsnRecord rec{};
            if (!parseUsnRecord(buffer.data() + offset, bytesReturned - offset, recLen, rec)) {
                break;
            }
            offset += recLen;

            if (rec.frn == rootFrn || rec.fileName.empty()) {
                continue;
            }

            RawMftRecord raw;
            raw.frn = rec.frn;
            raw.parentFrn = rec.parentFrn;
            raw.nameUtf8 = wideToUtf8(rec.fileName);
            raw.lowerNameUtf8 = toLowerUtf8(raw.nameUtf8);
            raw.attrs = rec.attrs;
            records.push_back(std::move(raw));
        }

        if (progressCb && records.size() - lastReportedCount >= 50000) {
            lastReportedCount = records.size();
            progressCb(records.size());
        }
    }

    CloseHandle(hVol);

    if (cancelFlag.load(std::memory_order_relaxed)) {
        return NtfsEnumStatus::Cancelled;
    }

    // Build CSR parent->children adjacency to walk top-down from rootFrn and prune excluded subtrees early
    std::vector<int32_t> nextSibling(records.size(), -1);
    std::unordered_map<uint64_t, int32_t> firstChildByFrn;
    firstChildByFrn.reserve(records.size() / 6 + 64);

    for (size_t i = 0; i < records.size(); ++i) {
        auto [it, inserted] = firstChildByFrn.emplace(records[i].parentFrn, static_cast<int32_t>(i));
        if (!inserted) {
            nextSibling[i] = it->second;
            it->second = static_cast<int32_t>(i);
        }
    }

    struct QueueNode {
        uint64_t frn;
        uint32_t entryId;
        std::string lowerPath;
        uint32_t depth;
    };

    std::string rootLowerPath;
    {
        std::shared_lock lock(index.mutex);
        if (volumeIdx < index.volumes().size()) {
            rootLowerPath = index.volumes()[volumeIdx].rootPathLower;
        }
    }
    if (rootLowerPath.empty()) {
        char ch = driveLetter.empty() ? 'c' : driveLetter[0];
        if (ch >= 'A' && ch <= 'Z') ch = static_cast<char>(ch + ('a' - 'A'));
        rootLowerPath = { ch, ':', '\\' };
    }

    std::unordered_set<uint64_t> visitedDirs;
    visitedDirs.reserve(firstChildByFrn.size());
    visitedDirs.insert(rootFrn);

    std::queue<QueueNode> q;
    q.push({ rootFrn, UINT32_MAX, rootLowerPath, 0 });

    std::unique_lock writeLock(index.mutex);
    if (VolumeInfo* vol = index.getVolumeMut(volumeIdx)) {
        vol->mode = VolumeMode::NTFS;
        vol->usnJournalId = journal.UsnJournalID;
        vol->nextUsn = journal.NextUsn;
        vol->rootFrn = rootFrn;
    }

    constexpr uint32_t kMaxDepth = 128;
    while (!q.empty()) {
        if (cancelFlag.load(std::memory_order_relaxed)) {
            return NtfsEnumStatus::Cancelled;
        }
        QueueNode cur = std::move(q.front());
        q.pop();

        const auto childIt = firstChildByFrn.find(cur.frn);
        if (childIt == firstChildByFrn.end()) {
            continue;
        }

        for (int32_t idx = childIt->second; idx >= 0; idx = nextSibling[idx]) {
            const RawMftRecord& rec = records[idx];
            const bool isDir = (rec.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;

            if (isDir && filter.isExcludedDirName(rec.lowerNameUtf8)) {
                continue;
            }

            std::string childLower;
            if (cur.lowerPath.back() == '\\') {
                childLower = cur.lowerPath + rec.lowerNameUtf8;
            } else {
                childLower = cur.lowerPath + "\\" + rec.lowerNameUtf8;
            }

            if (filter.isExcludedPath(childLower)) {
                continue;
            }

            const uint32_t newId = index.addEntry(
                cur.entryId,
                volumeIdx,
                rec.nameUtf8,
                attrsToEntryFlags(rec.attrs, false),
                rec.frn,
                -1,
                0
            );

            if (isDir && cur.depth + 1 < kMaxDepth) {
                if (visitedDirs.insert(rec.frn).second) {
                    q.push({ rec.frn, newId, std::move(childLower), cur.depth + 1 });
                }
            }
        }
    }

    index.rebuildDirPathCaches();
    return NtfsEnumStatus::Ok;
}

void NtfsEngine::watchVolume(
    FileIndex& index,
    uint16_t volumeIdx,
    std::string_view driveLetter,
    const ExclusionFilter& filter,
    HANDLE stopEvent,
    std::function<void()> onJournalGap
) {
    uint64_t journalId = 0;
    int64_t startUsn = 0;
    uint64_t rootFrn = 0;
    {
        std::shared_lock lock(index.mutex);
        if (volumeIdx >= index.volumes().size()) {
            return;
        }
        const auto& vol = index.volumes()[volumeIdx];
        journalId = vol.usnJournalId;
        startUsn = vol.nextUsn;
        rootFrn = vol.rootFrn;
    }

    if (rootFrn == 0) {
        if (auto r = queryRootFrn(driveLetter); r.has_value()) {
            rootFrn = *r;
        }
    }

    const std::wstring devPath = makeVolumeDevicePath(driveLetter);
    HANDLE hVol = CreateFileW(
        devPath.c_str(),
        GENERIC_READ,
        FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
        nullptr,
        OPEN_EXISTING,
        FILE_FLAG_OVERLAPPED,
        nullptr
    );
    if (hVol == INVALID_HANDLE_VALUE) {
        return;
    }

    HANDLE ioEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!ioEvent) {
        CloseHandle(hVol);
        return;
    }

    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);

    std::vector<uint8_t> buffer(64 * 1024);
    bool useV1 = true;

    const DWORD reasonMask =
        USN_REASON_FILE_CREATE |
        USN_REASON_FILE_DELETE |
        USN_REASON_RENAME_OLD_NAME |
        USN_REASON_RENAME_NEW_NAME |
        USN_REASON_DATA_OVERWRITE |
        USN_REASON_DATA_EXTEND |
        USN_REASON_DATA_TRUNCATION |
        USN_REASON_BASIC_INFO_CHANGE;

    for (;;) {
        if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
            break;
        }

        ResetEvent(ioEvent);
        OVERLAPPED ov{};
        ov.hEvent = ioEvent;

        READ_USN_JOURNAL_DATA_V1 rujV1{};
        rujV1.StartUsn = startUsn;
        rujV1.ReasonMask = reasonMask;
        rujV1.ReturnOnlyOnClose = 1;
        rujV1.Timeout = 0;
        rujV1.BytesToWaitFor = 1;
        rujV1.UsnJournalID = journalId;
        rujV1.MinMajorVersion = 2;
        rujV1.MaxMajorVersion = 3;

        READ_USN_JOURNAL_DATA_V0 rujV0{};
        rujV0.StartUsn = startUsn;
        rujV0.ReasonMask = reasonMask;
        rujV0.ReturnOnlyOnClose = 1;
        rujV0.Timeout = 0;
        rujV0.BytesToWaitFor = 1;
        rujV0.UsnJournalID = journalId;

        DWORD bytesReturned = 0;
        BOOL ok = FALSE;
        if (useV1) {
            ok = DeviceIoControl(
                hVol,
                FSCTL_READ_USN_JOURNAL,
                &rujV1,
                sizeof(rujV1),
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                &bytesReturned,
                &ov
            );
        } else {
            ok = DeviceIoControl(
                hVol,
                FSCTL_READ_USN_JOURNAL,
                &rujV0,
                sizeof(rujV0),
                buffer.data(),
                static_cast<DWORD>(buffer.size()),
                &bytesReturned,
                &ov
            );
        }

        if (!ok) {
            const DWORD err = GetLastError();
            if (err == ERROR_IO_PENDING) {
                HANDLE waitHandles[2] = { ioEvent, stopEvent };
                const DWORD waitRes = WaitForMultipleObjects(2, waitHandles, FALSE, INFINITE);
                if (waitRes != WAIT_OBJECT_0) {
                    CancelIoEx(hVol, &ov);
                    DWORD dummy = 0;
                    GetOverlappedResult(hVol, &ov, &dummy, TRUE);
                    break;
                }
                if (!GetOverlappedResult(hVol, &ov, &bytesReturned, FALSE)) {
                    const DWORD ovErr = GetLastError();
                    if (ovErr == ERROR_OPERATION_ABORTED) {
                        break;
                    }
                    if (ovErr == ERROR_INVALID_PARAMETER && useV1) {
                        useV1 = false;
                        continue;
                    }
                    if ((ovErr == ERROR_JOURNAL_ENTRY_DELETED || ovErr == ERROR_JOURNAL_NOT_ACTIVE) &&
                        onJournalGap) {
                        onJournalGap();
                    }
                    break;
                }
            } else {
                if (err == ERROR_INVALID_PARAMETER && useV1) {
                    useV1 = false;
                    continue;
                }
                if ((err == ERROR_JOURNAL_ENTRY_DELETED || err == ERROR_JOURNAL_NOT_ACTIVE) &&
                    onJournalGap) {
                    onJournalGap();
                }
                break;
            }
        }

        if (bytesReturned < sizeof(USN)) {
            if (WaitForSingleObject(stopEvent, 100) == WAIT_OBJECT_0) {
                break;
            }
            continue;
        }

        const USN nextUsn = *reinterpret_cast<const USN*>(buffer.data());
        if (bytesReturned == sizeof(USN)) {
            startUsn = nextUsn;
            {
                std::unique_lock writeLock(index.mutex);
                if (VolumeInfo* vol = index.getVolumeMut(volumeIdx)) {
                    vol->nextUsn = nextUsn;
                }
            }
            if (WaitForSingleObject(stopEvent, 100) == WAIT_OBJECT_0) {
                break;
            }
            continue;
        }

        std::vector<uint32_t> dirsToCrawl;
        std::vector<uint32_t> metaToRefresh;
        {
            std::unique_lock writeLock(index.mutex);
            DWORD offset = sizeof(USN);
            while (offset < bytesReturned) {
                DWORD recLen = 0;
                ParsedUsnRecord rec{};
                if (!parseUsnRecord(buffer.data() + offset, bytesReturned - offset, recLen, rec)) {
                    break;
                }
                offset += recLen;

                if (rec.frn == rootFrn || rec.fileName.empty()) {
                    continue;
                }

                const bool isDelete = (rec.reason & USN_REASON_FILE_DELETE) != 0;
                const bool isCreate = (rec.reason & USN_REASON_FILE_CREATE) != 0;
                const bool isRenameNew = (rec.reason & USN_REASON_RENAME_NEW_NAME) != 0;
                const bool isMetaChange = (rec.reason & (
                    USN_REASON_DATA_OVERWRITE |
                    USN_REASON_DATA_EXTEND |
                    USN_REASON_DATA_TRUNCATION |
                    USN_REASON_BASIC_INFO_CHANGE)) != 0;

                const auto existingId = index.findByFrn(volumeIdx, rec.frn);

                if (isDelete) {
                    if (existingId.has_value()) {
                        index.markDeleted(*existingId);
                    }
                    continue;
                }

                // Resolve new parent
                uint32_t parentId = UINT32_MAX;
                bool parentIndexed = false;
                std::string parentLower;
                if (rec.parentFrn == rootFrn) {
                    parentIndexed = true;
                    if (volumeIdx < index.volumes().size()) {
                        parentLower = index.volumes()[volumeIdx].rootPathLower;
                    }
                } else {
                    if (auto pId = index.findByFrn(volumeIdx, rec.parentFrn); pId.has_value()) {
                        parentId = *pId;
                        parentIndexed = true;
                        parentLower = std::string(index.getDirLowerPath(parentId));
                    }
                }

                const std::string nameUtf8 = wideToUtf8(rec.fileName);
                const std::string lowerName = toLowerUtf8(nameUtf8);
                const bool isDir = (rec.attrs & FILE_ATTRIBUTE_DIRECTORY) != 0;

                bool excluded = !parentIndexed;
                if (!excluded && isDir && filter.isExcludedDirName(lowerName)) {
                    excluded = true;
                }
                if (!excluded) {
                    std::string fullLower = (!parentLower.empty() && parentLower.back() == '\\')
                        ? (parentLower + lowerName)
                        : (parentLower + "\\" + lowerName);
                    if (filter.isExcludedPath(fullLower)) {
                        excluded = true;
                    }
                }

                if (excluded) {
                    if (existingId.has_value()) {
                        index.markDeleted(*existingId);
                    }
                    continue;
                }

                constexpr uint8_t kAttrMask = EntryFlags::IsHidden | EntryFlags::IsSystem;
                const uint8_t attrFlags = attrsToEntryFlags(rec.attrs, false) & kAttrMask;

                if (isRenameNew) {
                    if (existingId.has_value()) {
                        index.renameEntry(*existingId, parentId, nameUtf8);
                        index.updateEntryFlags(*existingId, kAttrMask, attrFlags);
                        if (isMetaChange) {
                            const auto& entries = index.entries();
                            if (*existingId < entries.size() && entries[*existingId].hasMeta()) {
                                metaToRefresh.push_back(*existingId);
                            }
                        }
                    } else {
                        const uint32_t newId = index.addEntry(
                            parentId,
                            volumeIdx,
                            nameUtf8,
                            attrsToEntryFlags(rec.attrs, false),
                            rec.frn,
                            -1,
                            0
                        );
                        if (isDir) dirsToCrawl.push_back(newId);
                    }
                    continue;
                }

                if (isCreate && !existingId.has_value()) {
                    const uint32_t newId = index.addEntry(
                        parentId,
                        volumeIdx,
                        nameUtf8,
                        attrsToEntryFlags(rec.attrs, false),
                        rec.frn,
                        -1,
                        0
                    );
                    if (isDir) dirsToCrawl.push_back(newId);
                    continue;
                }

                if (isMetaChange && existingId.has_value()) {
                    const auto& entries = index.entries();
                    if (*existingId < entries.size()) {
                        index.updateEntryFlags(*existingId, kAttrMask, attrFlags);
                        if (entries[*existingId].hasMeta()) {
                            metaToRefresh.push_back(*existingId);
                        }
                    }
                }
            }

            if (VolumeInfo* vol = index.getVolumeMut(volumeIdx)) {
                vol->nextUsn = nextUsn;
            }
        }

        // Refresh metadata for modified entries outside write lock
        if (!metaToRefresh.empty()) {
            std::sort(metaToRefresh.begin(), metaToRefresh.end());
            metaToRefresh.erase(std::unique(metaToRefresh.begin(), metaToRefresh.end()), metaToRefresh.end());

            struct MetaQuery {
                uint32_t id = 0;
                std::wstring longPath;
                bool isDir = false;
            };
            std::vector<MetaQuery> queries;
            queries.reserve(metaToRefresh.size());
            {
                std::shared_lock lock(index.mutex);
                for (uint32_t id : metaToRefresh) {
                    if (id < index.entries().size() && !index.entries()[id].isDeleted()) {
                        queries.push_back({
                            id,
                            toLongPath(utf8ToWide(index.getFullPath(id))),
                            index.entries()[id].isDir()
                        });
                    }
                }
            }
            struct UpdatedMeta {
                uint32_t id = 0;
                int64_t size = -1;
                uint64_t mtime = 0;
                uint8_t flagsVal = 0;
            };
            std::vector<UpdatedMeta> updates;
            updates.reserve(queries.size());
            for (const auto& mq : queries) {
                if (WaitForSingleObject(stopEvent, 0) == WAIT_OBJECT_0) {
                    break;
                }
                WIN32_FILE_ATTRIBUTE_DATA fad{};
                if (GetFileAttributesExW(mq.longPath.c_str(), GetFileExInfoStandard, &fad)) {
                    const int64_t sz = mq.isDir
                        ? -1
                        : static_cast<int64_t>((static_cast<uint64_t>(fad.nFileSizeHigh) << 32) | fad.nFileSizeLow);
                    const uint64_t mt =
                        (static_cast<uint64_t>(fad.ftLastWriteTime.dwHighDateTime) << 32) |
                        fad.ftLastWriteTime.dwLowDateTime;
                    uint8_t flagsVal = EntryFlags::HasMeta;
                    if (fad.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) flagsVal |= EntryFlags::IsHidden;
                    if (fad.dwFileAttributes & FILE_ATTRIBUTE_SYSTEM) flagsVal |= EntryFlags::IsSystem;
                    updates.push_back({ mq.id, sz, mt, flagsVal });
                }
            }
            if (!updates.empty()) {
                std::unique_lock lock(index.mutex);
                for (const auto& u : updates) {
                    index.updateMetadata(
                        u.id,
                        u.size,
                        u.mtime,
                        EntryFlags::HasMeta | EntryFlags::IsHidden | EntryFlags::IsSystem,
                        u.flagsVal
                    );
                }
            }
        }

        // Crawl any newly created/restored directories outside lock if needed
        for (uint32_t dirId : dirsToCrawl) {
            std::string dirFull;
            {
                std::shared_lock lock(index.mutex);
                if (dirId < index.entries().size() && !index.entries()[dirId].isDeleted()) {
                    dirFull = index.getFullPath(dirId);
                }
            }
            if (!dirFull.empty()) {
                std::atomic<bool> dummyCancel{false};
                CrawlerEngine::crawlSubtree(
                    index,
                    volumeIdx,
                    dirId,
                    utf8ToWide(dirFull),
                    filter,
                    dummyCancel,
                    stopEvent,
                    true
                );
            }
        }

        startUsn = nextUsn;
        if (WaitForSingleObject(stopEvent, 150) == WAIT_OBJECT_0) {
            break;
        }
    }

    CloseHandle(ioEvent);
    CloseHandle(hVol);
}

} // namespace searcher
