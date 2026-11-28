# Changelog

All notable changes to **Searcher** are documented in this file.

The format is based on [Keep a Changelog](https://keepachangelog.com/en/1.1.0/),
and this project adheres to [Semantic Versioning](https://semver.org/spec/v2.0.0.html).

## [1.0.3] - 2026-11-29

### Changed
- **Release Verification**: Version bump to `1.0.3` to verify live zero-terminal automatic updates from `v1.0.2`.

## [1.0.2] - 2026-11-28

### Fixed
- **Zero-Terminal Native Self-Updater**: Replaced the background `.cmd` batch script in [updater.cpp](src/app/updater.cpp) with native Win32 `--apply-update` / `--cleanup-update` handling in `Searcher.exe` ([main.cpp](src/main.cpp)), preventing Windows 11 Terminal windows from popping up or hanging on `findstr` during updates.

## [1.0.1] - 2026-11-28

### Fixed
- **Portable Auto-Updater Cleanup**: Fixed `cmd.exe /c` quoting in the temporary update-cleanup step ([updater.cpp](src/app/updater.cpp)) so `%TEMP%\Searcher-Update-<version>\` is removed cleanly after applying an update.

### Changed
- **Repository & Documentation Polish**: Added vector logo/banner visuals (`docs/assets/logo.svg`, `docs/assets/banner.svg`), `.editorconfig`, `.github/ISSUE_TEMPLATE/config.yml`, and an upgraded [README.md](README.md) layout.

## [1.0.0] - 2026-11-28

### Added
- **Core Search & Indexing Engine (`searcher_core`)**:
  - Fast in-memory file index (`FileIndex`) with arena storage, `NameIsLower` deduplication, FRN hash table, incremental directory renames, and tombstone compaction.
  - Direct NTFS MFT enumeration and live USN Journal tracking (`NtfsEngine`) when elevated, with automatic fallback to multi-drive directory crawling (`CrawlerEngine`) and overlapped `ReadDirectoryChangesW` watching (`DirWatcher`).
  - Streaming binary index cache v2 (`index.bin`) with FNV-1a integrity verification and settings fingerprinting.
  - Rich query parser (`ext:`, `!ext:`, `folder:`, `file:`, `drive:`, `path:`, `size:`, `dm:`, quotes, wildcards, and negations), multi-tier direct/fuzzy matcher, frecency store, and path-tier ranking.
- **Desktop UI & Widget**:
  - Compact floating search bar (`Alt+Space`) with virtualized results, hover quick actions, customizable filter chips, pinned folders, recent searches, and context menu.
  - Borderless frosted-glass Desktop Widget with magnetic alignment guides, lock/resize controls, live search, and customizable collapsible sections.
  - Built-in safe math calculator, unit converter, and direct path jump.
  - 7-tab Settings modal with live theme/widget preview, hotkey recorder, JSON backup/import, and **Updates & About** panel.
- **Security Hardening**:
  - Strict `https://searcher.localhost` WebView2 virtual host isolation with Content Security Policy (`CSP`), `X-Content-Type-Options: nosniff`, `NavigationStarting` restriction, and IPC `WebMessageReceived` source origin verification.
  - De-elevated launches for files, terminals, and external HTTPS URLs via Explorer Shell COM when Searcher runs elevated.
  - Protected-location (`Program Files`) restriction and SID-scoped triggers for the optional elevated startup task.
  - Safe PowerShell escaping, UNC icon-probe suppression (prevents SMB credential leaks), and hardened binary cache bounds validation.
- **Packaging, Portability & Auto-Updater**:
  - Static MSVC runtime (`/MT`) and statically linked `WebView2LoaderStatic.lib` producing a single self-contained `Searcher.exe` with embedded `VS_VERSION_INFO` and icon.
  - Portable ZIP packaging (`scripts/package.ps1`) with `portable.flag`, `README.txt`, `LICENSE`, `THIRD_PARTY_NOTICES.md`, `CHANGELOG.md`, and `SHA256SUMS.txt`.
  - Built-in WinHTTP + BCrypt SHA-256 verified GitHub Releases updater with rollback-safe swap preserving user data.
  - Automated CTest unit test suite (8 test executables) and GitHub Actions CI & draft release workflows.
