# Contributing to Searcher

Thank you for your interest in contributing to **Searcher**!

## Code of Conduct

This project follows the [Code of Conduct](CODE_OF_CONDUCT.md). By participating, you agree to uphold a respectful and welcoming community.

## Getting Started

1. Fork the repository and clone your fork.
2. Ensure you have:
   - Windows 10 or Windows 11 (x64)
   - Visual Studio 2022+ or Build Tools (Desktop development with C++, CMake, Ninja)
   - Python 3.9+ (standard library only)
3. Build and run the full test suite:
   ```powershell
   .\scripts\build.ps1 -Release -Test
   ```
   CMake will automatically locate the Microsoft WebView2 SDK in your local NuGet cache or download it into `build\_deps\webview2\`.

## Project Conventions

- **C++20 (`/W4`, `/utf-8`, `/MT`)**:
  - Keep `searcher_core` clean, portable across unit tests, and free of UI/WebView2 dependencies.
  - Avoid adding external third-party C++ libraries unless strictly necessary; if any dependency is introduced, update `THIRD_PARTY_NOTICES.md`.
  - Never hardcode personal paths, usernames, or real personal filenames in source code or unit test fixtures.
- **Frontend (`ui/`)**:
  - Vanilla HTML5, CSS3, and native ES modules with zero npm/bundler dependencies.
  - Respect the strict Content Security Policy (no inline event handlers such as `onclick=`/`onerror=`, no `eval`, no external CDNs or remote fonts).
  - Escape all untrusted file names, paths, and metadata before rendering into HTML.
- **Security & Privacy**:
  - Maintain strict `https://searcher.localhost` origin checks for WebView2 navigation and IPC messages.
  - Never send user filenames, paths, or telemetry over the network.
  - Keep elevated operations tightly scoped and de-elevate user-launched items.

## Pull Request Checklist

Before opening a pull request:

- [ ] `.\scripts\build.ps1 -Release -Test` compiles cleanly with zero new warnings and passes all CTest suites.
- [ ] New behavior or bug fixes include unit tests in `tests/`.
- [ ] User-facing changes are documented in `README.md` and `CHANGELOG.md`.
- [ ] No generated build artifacts (`build/`, `dist/`, `*.pdb`, `settings.json`, `index.bin`) are committed.

## Reporting Issues

- For bugs and feature requests, please use the GitHub issue templates under `.github/ISSUE_TEMPLATE/`.
- For **security vulnerabilities**, please follow [SECURITY.md](SECURITY.md) instead of opening a public issue.

## Licensing

By submitting a pull request, you agree that your contributions will be licensed under the project's [MIT License](LICENSE).
