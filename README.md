<p align="center">
  <img src="docs/assets/logo.svg" alt="Searcher logo" width="96" height="96" />
</p>

<h1 align="center">Searcher</h1>

<p align="center">
  <strong>Instant, local-first Windows file search with a floating search bar and frosted-glass desktop widget.</strong>
</p>

<p align="center">
  <img src="https://img.shields.io/badge/Platform-Windows%2010%20%2F%2011%20x64-0078D4?style=flat-square&logo=windows" alt="Windows 10/11 x64" />
  <img src="https://img.shields.io/badge/Language-C%2B%2B20-00599C?style=flat-square&logo=cplusplus" alt="C++20" />
  <img src="https://img.shields.io/badge/Runtime-Zero%20External%20DLLs-2EA44F?style=flat-square" alt="Zero External DLLs" />
  <img src="https://img.shields.io/badge/Privacy-100%25%20Offline-6E7681?style=flat-square" alt="100% Offline" />
  <img src="https://img.shields.io/badge/License-MIT-blue?style=flat-square" alt="MIT License" />
</p>

<p align="center">
  <a href="#quick-start-portable-zip">Download &amp; Quick Start</a> •
  <a href="#features">Features</a> •
  <a href="#search-syntax--shortcuts">Shortcuts &amp; Filters</a> •
  <a href="#automatic-updates">Auto-Updates</a> •
  <a href="#building-from-source">Build from Source</a> •
  <a href="docs/ARCHITECTURE.md">Architecture</a>
</p>

<p align="center">
  <img src="docs/assets/banner.svg" alt="Searcher floating search bar and desktop widget overview" width="100%" />
</p>

---

**Searcher** indexes your local drives into a compact in-memory index so you can find files and folders in milliseconds—using direct NTFS Master File Table (MFT) + USN Journal indexing when elevated, or automatic fast directory crawling + live `ReadDirectoryChangesW` watching as a standard user. It ships as a single self-contained x64 Windows executable (`Searcher.exe`) with no Visual C++ Redistributable installer required.

---

## Features

| Capability | What You Get |
| --- | --- |
| **Floating Search Bar (`Alt+Space`)** | Spotlight-style launcher with keyboard navigation, customizable filter chips, pinned folders, recent searches, hover quick actions (*Open*, *Reveal in Explorer*, *Copy Path*, *Open Terminal*), and right-click context menu. |
| **Pinned Desktop Widget** | Optional borderless acrylic-glass desktop overlay with magnetic alignment guides, lock/resize controls, live search, and reorderable collapsible sections (*Pinned Folders*, *Recent Files*, *Recent Searches*, *Drives* capacity bars). |
| **Fast Search & Ranking** | Multi-tier direct & typo-tolerant fuzzy matching with UTF-16 highlights, frecency ranking (learns from files you open), path-tier weighting, and rich query filters. |
| **Built-in Quick Utilities** | Safe inline math calculator (`(128 * 4) + 32`, `sqrt(144)`, `2^10`), unit converter (`512 mb to gb`, `10 km to mi`, `72 f to c`), and direct local/UNC path jump. |
| **Fluent-Inspired Themes** | System, Light, and Dark themes, Acrylic frosted glass or solid backdrop, custom `#RRGGBB` accent color, adjustable opacity, font size, and row density. |
| **Zero Runtime Dependencies** | Statically linked MSVC C++ runtime (`/MT`) and statically linked `WebView2LoaderStatic.lib`—runs from a single `Searcher.exe` binary. |
| **Privacy-First & Offline** | No telemetry, no analytics, no cloud sync. The only optional network request is checking GitHub Releases for updates (configurable in Settings). |
| **Portable & Auto-Updated** | Runs cleanly from any folder or USB drive via `portable.flag`, with SHA-256 verified portable updates from official GitHub Releases. |

---

## Requirements

- **OS**: Windows 10 (64-bit) or Windows 11 (64-bit).
- **Microsoft Edge WebView2 Runtime**: Pre-installed on Windows 11 and most updated Windows 10 systems. If missing, install the official Evergreen Runtime from [Microsoft's WebView2 download page](https://developer.microsoft.com/microsoft-edge/webview2/).
- **Visual C++ Redistributable**: **Not required**—Searcher links the MSVC runtime statically (`/MT`).

---

## Quick Start (Portable ZIP)

1. Download `Searcher-v<version>-win64-portable.zip` and `SHA256SUMS.txt` from the **Releases** page.
2. Extract the ZIP to a writable folder (for example, `C:\Tools\Searcher\`).
3. Double-click `Searcher.exe`.
4. Press **`Alt+Space`** anywhere to toggle the floating search bar (or click the **Searcher** tray icon).

<details>
<summary><strong>Verify SHA-256 Checksum &amp; Windows SmartScreen Guide</strong></summary>

1. *(Recommended)* Verify the download checksum in PowerShell before extracting:
   ```powershell
   Get-FileHash .\Searcher-v1.0.0-win64-portable.zip -Algorithm SHA256
   Get-Content .\SHA256SUMS.txt
   ```
2. Community builds of Searcher are not signed with a commercial EV code-signing certificate. On first launch, Windows Defender SmartScreen may display *"Windows protected your PC"*.
   - Confirm the SHA-256 hash matches `SHA256SUMS.txt` from the official release.
   - Click **More info** -> **Run anyway**.

</details>

### Portable Mode vs. Standard Mode

- **Portable Mode (default in the release ZIP)**: When `portable.flag` sits next to `Searcher.exe`, all data is stored inside `.\data\` (`settings.json`, `frecency.json`, `index.bin`, and `webview2\`). Move or back up the whole folder freely; delete the folder to uninstall.
- **Standard Per-User Mode**: Delete `portable.flag` (or run `scripts\install-shortcuts.ps1` from a local build) to store data in `%LOCALAPPDATA%\Searcher\`.

---

## Search Syntax & Shortcuts

<details open>
<summary><strong>Keyboard Shortcuts</strong></summary>

| Shortcut | Action |
| --- | --- |
| `Alt+Space` | Toggle floating search bar *(customizable in Settings -> General)* |
| `Up` / `Down` | Move result selection |
| `Enter` | Run default action (Reveal in Explorer or Open) |
| `Ctrl+Enter` | Open / Reveal alternate action |
| `Ctrl+C` | Copy selected file path (or calculator answer) |
| `Ctrl+Shift+C` | Copy selected file to clipboard |
| `Ctrl+T` | Open terminal in selected folder / parent folder |
| `Shift+F10` / Right-click | Open context menu |
| `Esc` | Clear query / close modal / hide search bar |

</details>

<details>
<summary><strong>Query Filters Reference</strong></summary>

| Syntax | Example | Description |
| --- | --- | --- |
| Extensions | `ext:pdf` or `ext:png;jpg;webp` | Match one or more file extensions |
| Exclude extensions | `!ext:dll;tmp` or `-ext:log` | Exclude extensions |
| Folders / Files | `folder:` / `dir:` / `is:folder` / `file:` | Restrict to folders or files |
| Exclude type | `!folder:` / `!file:` | Exclude folders or files |
| Drive | `drive:d` or `D:` | Limit results to one drive |
| Exclude drive | `!drive:c` or `!c:` | Exclude a drive |
| Path filter | `path:projects` or `path:"Program Files"` | Match substring in full path |
| Exclude path | `!path:windows` | Exclude path substring |
| File size | `size:>10mb`, `size:1mb..50mb`, `size:empty` | Filter by size (`b`, `kb`, `mb`, `gb`) |
| Date modified | `dm:today`, `dm:24h`, `dm:7d`, `dm:2026`, `dm:>2026-01-01` | Filter by modification time |
| Exact phrase | `"annual report"` | Disable fuzzy matching for the quoted term |
| Wildcards | `*.cpp`, `doc?.txt` | Match `*` (any chars) and `?` (one codepoint) |
| Exclusion | `!backup`, `-temp` | Exclude files containing a term |

</details>

---

## Indexing Modes & Security

- **Standard User (default)**: Searcher crawls configured drives and extra folders and watches them live via overlapped `ReadDirectoryChangesW`. No administrator privileges are required.
- **NTFS MFT / USN Journal Indexing (optional)**: Opening raw NTFS volume handles requires Administrator privileges.
  - When running elevated, Searcher uses ultra-fast MFT enumeration and live USN Journal change tracking, and **de-elevates** launched files, URLs, and terminals back to your normal desktop user token via Explorer Shell COM.
  - Installing the optional elevated auto-start Scheduled Task is strictly restricted to copies of `Searcher.exe` inside `C:\Program Files\Searcher\` or `C:\Program Files (x86)\Searcher\`.

---

## Automatic Updates

Searcher includes a built-in portable updater (**Settings -> Updates & About**):

- Optionally checks GitHub Releases on startup (5 seconds after launch, non-blocking) or manually via **Check for Updates**.
- Strictly accepts only stable releases (never drafts or prereleases) hosted on official GitHub domains (`https://github.com/`, `https://objects.githubusercontent.com/`, `https://release-assets.githubusercontent.com/`).
- Downloads the portable ZIP and `SHA256SUMS.txt` into `%TEMP%`, verifies the SHA-256 digest with Windows BCrypt before extracting, and swaps binaries with rollback protection while preserving your `data\`, `portable.flag`, `settings.json`, `frecency.json`, and `index.bin`.

When building your own fork or release, configure your repository at CMake configure time:

```powershell
.\scripts\build.ps1 -Release -Package -GithubRepo "your-org/Searcher"
```

---

## Building from Source

<details>
<summary><strong>Prerequisites, Build, Test &amp; Package Commands</strong></summary>

### Prerequisites

- Windows 10/11 x64
- **Visual Studio 2022 or newer** (or Visual Studio Build Tools) with **Desktop development with C++** (MSVC v143+ C++20, Windows 10/11 SDK, CMake, and Ninja)
- **Python 3.9+** (standard library only—no `pip` packages needed)

The Microsoft WebView2 SDK (`Microsoft.Web.WebView2` `1.0.2903.40`) is resolved automatically in this order:
1. `-DWEBVIEW2_SDK_DIR=<path>` (if specified)
2. Local NuGet cache (`%USERPROFILE%\.nuget\packages\microsoft.web.webview2\`)
3. Automatic download from NuGet into `build\_deps\webview2\`

### Build, Test & Package

```powershell
# Release build + build & run all unit tests (8 test executables via CTest)
.\scripts\build.ps1 -Release -Test

# Release build + tests + create portable ZIP and SHA256SUMS.txt in dist\
.\scripts\build.ps1 -Release -Test -Package

# Optional: install per-user Start Menu (and Desktop) shortcuts
.\scripts\install-shortcuts.ps1 -Desktop
```

Or run CMake directly from an **x64 Native Tools Command Prompt**:

```powershell
cmake -S . -B build -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build --target Searcher searcher_tests
ctest --test-dir build --output-on-failure
```

</details>

<details>
<summary><strong>Repository Layout</strong></summary>

```text
Searcher/
├── .github/            # Issue & PR templates, CI & Draft Release workflows
├── docs/               # Architecture docs & README visual assets
├── resources/          # Windows icon, manifest & VERSIONINFO resource templates
├── scripts/            # Build, UI packing, icon generation & portable packaging
├── src/
│   ├── app/            # Windows host, desktop widget, IPC bridge, tray & updater
│   ├── config/         # Settings schema & frecency store
│   ├── index/          # NTFS MFT/USN engine, crawler, watcher & binary cache
│   ├── search/         # Query parser, fuzzy matcher & parallel search engine
│   ├── shell/          # Explorer actions, de-elevation, icons & startup manager
│   └── util/           # JSON DOM, UTF-8, paths & version metadata
├── tests/              # 8 zero-dependency C++20 unit test suites
└── ui/                 # Offline HTML/CSS/ES-module WebView2 interface
```

</details>

---

## Contributing & Security

- **Architecture**: [docs/ARCHITECTURE.md](docs/ARCHITECTURE.md)
- **Contributing**: [CONTRIBUTING.md](CONTRIBUTING.md)
- **Code of Conduct**: [CODE_OF_CONDUCT.md](CODE_OF_CONDUCT.md)
- **Security Policy**: [SECURITY.md](SECURITY.md)
- **Changelog**: [CHANGELOG.md](CHANGELOG.md)

---

## License

Searcher is licensed under the **MIT License** — see [LICENSE](LICENSE).  
Third-party license notices (including the Microsoft WebView2 SDK BSD-3-Clause notice) are provided in [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).
