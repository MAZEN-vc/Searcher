#!/usr/bin/env python3
"""Pack ui/ static assets into C++ byte arrays (ui_assets.hpp / ui_assets.cpp)."""

from __future__ import annotations

import os
import sys
from pathlib import Path

MIME_TYPES = {
    ".html": "text/html; charset=utf-8",
    ".css": "text/css; charset=utf-8",
    ".js": "application/javascript; charset=utf-8",
    ".mjs": "application/javascript; charset=utf-8",
    ".svg": "image/svg+xml",
    ".png": "image/png",
    ".json": "application/json; charset=utf-8",
}


def mime_for_path(path: Path) -> str:
    return MIME_TYPES.get(path.suffix.lower(), "application/octet-stream")


def c_escape_string(value: str) -> str:
    return (
        value.replace("\\", "\\\\")
        .replace('"', '\\"')
        .replace("\n", "\\n")
        .replace("\r", "\\r")
    )


def format_byte_array(var_name: str, data: bytes) -> str:
    if not data:
        # MSVC rejects zero-sized arrays (C2466); emit 1 dummy byte while reporting size = 0.
        return f"static const unsigned char {var_name}[] = {{ 0x00 }};\n"
    lines = [f"static const unsigned char {var_name}[] = {{"]
    for i in range(0, len(data), 16):
        chunk = data[i : i + 16]
        hex_vals = ", ".join(f"0x{b:02X}" for b in chunk)
        comma = "," if (i + 16) < len(data) else ""
        lines.append(f"    {hex_vals}{comma}")
    lines.append("};\n")
    return "\n".join(lines)


def pack_ui(ui_dir: Path, out_dir: Path) -> None:
    out_dir.mkdir(parents=True, exist_ok=True)

    assets: list[tuple[str, str, bytes]] = []
    if ui_dir.is_dir():
        files = sorted(
            (p for p in ui_dir.rglob("*") if p.is_file()),
            key=lambda p: p.relative_to(ui_dir).as_posix().lower(),
        )
        for file_path in files:
            rel_posix = "/" + file_path.relative_to(ui_dir).as_posix()
            mime = mime_for_path(file_path)
            raw = file_path.read_bytes()
            assets.append((rel_posix, mime, raw))

    hpp_content = """#pragma once

#include <cstddef>
#include <string_view>

namespace searcher {

struct EmbeddedAsset {
    const char* path;
    const char* mimeType;
    const unsigned char* data;
    size_t size;
};

const EmbeddedAsset* findEmbeddedAsset(std::string_view path);

} // namespace searcher
"""

    cpp_parts: list[str] = [
        '#include "ui_assets.hpp"\n',
        "#include <algorithm>",
        "#include <string>\n",
        "namespace searcher {\n",
    ]

    for idx, (_, _, raw) in enumerate(assets):
        cpp_parts.append(format_byte_array(f"kAsset_{idx}", raw))

    if assets:
        cpp_parts.append("static const EmbeddedAsset kAssets[] = {")
        for idx, (rel_path, mime, raw) in enumerate(assets):
            cpp_parts.append(
                f'    {{ "{c_escape_string(rel_path)}", "{c_escape_string(mime)}", kAsset_{idx}, {len(raw)}ULL }},'
            )
        cpp_parts.append("};\n")
        cpp_parts.append(
            f"static constexpr size_t kAssetCount = {len(assets)}ULL;\n"
        )
    else:
        cpp_parts.append(
            "static const EmbeddedAsset kAssets[] = { { nullptr, nullptr, nullptr, 0ULL } };\n"
        )
        cpp_parts.append("static constexpr size_t kAssetCount = 0ULL;\n")

    cpp_parts.append(
        """const EmbeddedAsset* findEmbeddedAsset(std::string_view path) {
    if (kAssetCount == 0) {
        return nullptr;
    }
    const size_t qPos = path.find('?');
    if (qPos != std::string_view::npos) {
        path = path.substr(0, qPos);
    }
    const size_t hPos = path.find('#');
    if (hPos != std::string_view::npos) {
        path = path.substr(0, hPos);
    }

    std::string normalized;
    normalized.reserve(path.size() + 1);
    if (path.empty() || path == "/") {
        normalized = "/index.html";
    } else {
        if (path.front() != '/' && path.front() != '\\\\') {
            normalized.push_back('/');
        }
        for (char c : path) {
            normalized.push_back(c == '\\\\' ? '/' : c);
        }
        if (normalized == "/") {
            normalized = "/index.html";
        }
    }

    for (size_t i = 0; i < kAssetCount; ++i) {
        if (normalized == kAssets[i].path) {
            return &kAssets[i];
        }
    }
    return nullptr;
}

} // namespace searcher
"""
    )

    hpp_path = out_dir / "ui_assets.hpp"
    cpp_path = out_dir / "ui_assets.cpp"

    new_hpp = hpp_content
    new_cpp = "\n".join(cpp_parts)

    if not hpp_path.exists() or hpp_path.read_text(encoding="utf-8") != new_hpp:
        hpp_path.write_text(new_hpp, encoding="utf-8")
    if not cpp_path.exists() or cpp_path.read_text(encoding="utf-8") != new_cpp:
        cpp_path.write_text(new_cpp, encoding="utf-8")


def main() -> int:
    repo_root = Path(__file__).resolve().parent.parent
    ui_dir = Path(sys.argv[1]) if len(sys.argv) > 1 else (repo_root / "ui")
    out_dir = Path(sys.argv[2]) if len(sys.argv) > 2 else (repo_root / "build" / "generated")
    pack_ui(ui_dir, out_dir)
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
