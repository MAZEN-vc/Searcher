# Searcher Architecture

This document describes the high-level architecture, module boundaries, threading model, security boundaries, and build pipeline of **Searcher**.

## System Overview

```mermaid
flowchart TB
    subgraph Build["Build Time (CMake + Ninja + Python stdlib)"]
        UI["ui/* (HTML/CSS/ES Modules)"] -->|scripts/pack_ui.py| Assets["build/generated/ui_assets.{hpp,cpp}"]
        IconGen["scripts/generate_icon.py"] --> Icon["build/generated/searcher.ico"]
        Templates["app_version.hpp.in / app.manifest.in / app.rc.in"] -->|configure_file| GenRes["build/generated/{app_version.hpp,app.manifest,app.rc}"]
    end

    subgraph Core["searcher_core (Static Library)"]
        IndexMgr["IndexManager"]
        NTFS["NtfsEngine (MFT / USN)"]
        Crawler["CrawlerEngine"]
        Watcher["DirWatcher (Overlapped)"]
        FileIdx["FileIndex (Arena + FRN Hash)"]
        Cache["BinaryCache v2 (index.bin)"]
        Search["SearchEngine + QueryParser + FuzzyMatcher"]
        Config["AppSettings + FrecencyStore"]
        ShellCore["ShellActions + StartupManager"]
        Updater["Updater (WinHTTP + BCrypt SHA-256)"]
        Guides["AlignmentGuides"]
    end

    subgraph Host["Searcher.exe (Win32 GUI + WebView2 Host)"]
        Main["main.cpp (Single-Instance Mutex + Message Loop)"]
        WinMgr["WindowManager (Floating Bar + Virtual Host)"]
        Widget["WidgetWindow + AlignmentGuideOverlay"]
        Backdrop["WindowBackdrop (Acrylic / Solid)"]
        Tray["TrayIcon"]
        IPC["IpcBridge (JSON-RPC over WebView2)"]
        ShellUI["IconCache + PreviewProvider"]
    end

    Assets --> WinMgr
    Core --> Host
    IPC <-->|"https://searcher.localhost"| WinMgr
    IPC <-->|"https://searcher.localhost"| Widget
    IndexMgr --> NTFS
    IndexMgr --> Crawler
    IndexMgr --> Watcher
    IndexMgr --> FileIdx
    IndexMgr --> Cache
    Search --> FileIdx
    Search --> Config
    IPC --> Search
    IPC --> IndexMgr
    IPC --> ShellCore
    IPC --> Updater
```

## Module Layout

### 1. Core Library (`searcher_core`)

`searcher_core` is compiled as a static library shared by both `Searcher.exe` and all 8 CTest unit test executables. It intentionally excludes WebView2 and Win32 window-hosting code so core indexing, search, security helpers, and updater logic can be tested headlessly.

- **Indexing (`src/index/`)**:
  - `file_index.{hpp,cpp}`: Compact arena-backed entry store (`FileEntry`), `NameIsLower` deduplication (avoiding duplicate lowercase buffers when names are already lowercase), open-addressed `FrnHashTable` for NTFS file reference numbers, O(1) directory path caches, incremental subtree renames, path-tier classification (`0` user, `1` Program Files, `2` Windows/AppData/Cache), and tombstone compaction with epoch bumping. Protected by `std::shared_mutex`.
  - `ntfs_engine.{hpp,cpp}`: Enumerates NTFS Master File Tables (`FSCTL_ENUM_USN_DATA`) and tails live USN Journals (`FSCTL_READ_USN_JOURNAL`) when running with Administrator privileges.
  - `crawler_engine.{hpp,cpp}`: Recursive `FindFirstFileExW` directory crawler used for non-NTFS volumes, extra folders, and standard-user mode.
  - `dir_watcher.{hpp,cpp}`: Overlapped `ReadDirectoryChangesW` watcher with near-zero idle CPU and overflow recovery.
  - `exclusion_filter.{hpp,cpp}`: Directory-name and path-prefix exclusion matching (`node_modules`, `.git`, system caches, user exclusions).
  - `binary_cache.{hpp,cpp}`: Streaming v2 serialization (plus legacy v1 read compatibility) with settings fingerprinting, strict bounds validation, and FNV-1a payload integrity checks.
  - `index_manager.{hpp,cpp}`: Coordinates initial cache load, staged background rebuilds (`adoptFrom`), live watchers, directory-batched metadata hydration, and cache flushing.

- **Search (`src/search/`)**:
  - `query_parser.{hpp,cpp}`: Tokenizes search strings into terms, quoted literals, wildcards, exclusions (`!`/`-`), extension lists (`ext:`, `!ext:`), type filters (`folder:`, `file:`), drive filters (`drive:`, `C:`), path filters (`path:`), size bounds (`size:`), and relative/calendar/partial modified-date filters (`dm:`).
  - `fuzzy_matcher.{hpp,cpp}`: Multi-tier scoring hierarchy (exact full name, exact stem, prefix, word/camelCase boundary, compound separator-agnostic match, linear-time wildcard match, plain substring, and constrained typo/fuzzy fallback) producing UTF-16 highlight spans for JS rendering.
  - `search_engine.{hpp,cpp}`: Parallel worker-pool query executor with generation-based cancellation, cached frecency snapshots invalidated on index epoch or frecency version bumps, direct-first filtering, and top-K sorting.

- **Configuration & Utilities (`src/config/`, `src/util/`)**:
  - `settings.{hpp,cpp}`: Typed `AppSettings` schema with JSON round-trip, input clamping/validation (including strict `#RRGGBB` accent color checks), and legacy migration.
  - `frecency.{hpp,cpp}`: Exponentially decaying access frequency/recency tracker (`frecency.json`).
  - `json.{hpp,cpp}`: Zero-dependency RFC 8259 JSON parser and serializer with recursion depth limiting and safe numeric bounds checks.
  - `paths.{hpp,cpp}`, `utf8.{hpp,cpp}`, `com_guard.hpp`: Portable vs. `%LOCALAPPDATA%\Searcher` path resolution, long-path normalization (`\\?\`), atomic file writes (`writeFileAtomic`), and UTF-8/UTF-16 conversion.
  - `app_version.hpp.in`: CMake-configured version, origin, and GitHub repository constants (`build/generated/app_version.hpp`).

- **Shell Integration & Updater (`src/shell/`, `src/app/`)**:
  - `shell_actions.{hpp,cpp}`: File/folder launch, Explorer reveal, clipboard text/file copy, terminal launch (`wt.exe` / `powershell.exe` without command-line path interpolation), HTTPS URL validation, PowerShell single-quote escaping, and Explorer Shell COM de-elevation when running elevated.
  - `startup_manager.{hpp,cpp}`: Standard HKCU `Run` autostart and optional elevated Task Scheduler logon task (restricted to `Program Files`, `AllowDemandStart=false`, SID-bound trigger/principal).
  - `updater.{hpp,cpp}`: SemVer parsing/comparison, GitHub Releases JSON parsing (rejecting drafts, prereleases, and non-official hosts), WinHTTP downloads, Windows BCrypt SHA-256 verification against `SHA256SUMS.txt`, and rollback-safe `apply_update.cmd` staging that preserves user data.
  - `alignment_guides.{hpp,cpp}`: Pure-math magnetic snapping and guide span merging for the desktop widget.

### 2. GUI Host & Embedded UI (`Searcher.exe`, `ui/`)

- **Single Instance (`src/main.cpp`)**: Uses `Local\Searcher_App_Mutex` with an Authenticated Users DACL and registered window messages (`Searcher_Activate_Msg`, `Searcher_Quit_Msg`) so `--quit` and relaunches work across elevation boundaries.
- **Windowing (`window_manager.*`, `widget_window.*`, `window_backdrop.*`, `alignment_guide_overlay.*`, `tray_icon.*`)**:
  - Hosts two WebView2 surfaces (compact floating bar and optional desktop widget) sharing one `ICoreWebView2Environment`.
  - Uses explicit `alive_` lifetime guards and revokes all WebView2 event registration tokens during shutdown to prevent async callback use-after-free.
  - Supports automatic WebView2 suspension (`TrySuspend`) when hidden to keep background memory usage low.
- **Embedded Web Assets & Security Boundary**:
  - `scripts/pack_ui.py` compiles all `ui/*` files into read-only byte arrays inside `build/generated/ui_assets.cpp`.
  - `WindowManager::serveWebResource` serves assets exclusively under `https://searcher.localhost` along with `/icon` (extension/shell icons with UNC probe suppression) and `/preview-image` (epoch-validated).
  - Strict CSP headers + `<meta>` CSP tags, `X-Content-Type-Options: nosniff`, `NavigationStarting` host enforcement, and `WebMessageReceived` origin validation prevent untrusted navigation or IPC injection.
- **Frontend (`ui/`)**:
  - Vanilla HTML5/CSS3/ES modules (`app.js`, `widget.js`, `settings_modal.js`, `state.js`, `bridge.js`, `results_view.js`, `virtual_list.js`, `calculator.js`, `context_menu.js`, `preview_pane.js`).

## Build, Packaging & Testing Pipeline

- **Static Runtime**: `CMakeLists.txt` enables `CMP0091` and sets `CMAKE_MSVC_RUNTIME_LIBRARY` to `MultiThreaded` (`/MT` in Release) alongside statically linked `WebView2LoaderStatic.lib`. CI verifies zero dynamic MSVC CRT DLL imports (`MSVCP140`/`VCRUNTIME140`).
- **Clean Source Tree**: Generated headers (`app_version.hpp`), manifests (`app.manifest`), resource scripts (`app.rc` with `VS_VERSION_INFO`), icon (`searcher.ico`), and UI asset tables (`ui_assets.{hpp,cpp}`) are written exclusively into `build/generated/`.
- **Packaging**: `scripts/package.ps1` produces `dist/Searcher-v<ver>-win64-portable.zip` (containing `Searcher.exe`, `portable.flag`, `README.txt`, `LICENSE`, `THIRD_PARTY_NOTICES.md`, `CHANGELOG.md`) and `dist/SHA256SUMS.txt`.
- **Testing**: 8 standalone CTest executables (`test_json`, `test_query_parser`, `test_fuzzy_matcher`, `test_file_index`, `test_binary_cache`, `test_settings`, `test_alignment_guides`, `test_security_and_updater`) using the custom zero-dependency `tests/test_runner.hpp`. All filesystem tests isolate writes under `%TEMP%`.
