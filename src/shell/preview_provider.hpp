#pragma once

#include <cstdint>
#include <optional>
#include <string>
#include <utility>
#include <vector>

namespace searcher {

class FileIndex;

struct PreviewData {
    uint32_t id = 0;
    std::string kind;
    std::string textContent;
    bool truncated = false;
    int64_t size = -1;
    uint64_t created = 0;
    uint64_t modified = 0;
    uint32_t attributes = 0;
    int folderItemCount = -1;
    std::string imageUrl;
};

PreviewData buildPreview(const FileIndex& index, uint32_t entryId, int maxTextBytes);

std::optional<std::pair<std::vector<uint8_t>, std::string>> readImageFileForPreview(
    const FileIndex& index,
    uint32_t entryId);

}  // namespace searcher
