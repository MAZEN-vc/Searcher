# Security Policy

## Supported Versions

| Version | Supported |
| --- | --- |
| `1.0.x` | Yes |

## Reporting a Vulnerability

**Please do not report security vulnerabilities through public GitHub issues.**

If you discover a security issue in Searcher (for example, command injection,
privilege escalation, WebView2 origin/CSP bypass, updater integrity bypass, or
memory safety bugs):

1. Open a private **GitHub Security Advisory** under the repository's
   **Security -> Advisories -> Report a vulnerability** tab (preferred).
2. Include as much detail as possible:
   - Searcher version and Windows version
   - Whether Searcher was running elevated or as a standard user
   - Step-by-step reproduction instructions or a minimal proof of concept
   - Expected impact and any suggested remediation

We aim to acknowledge reports within **3 business days** and provide a status
update or remediation plan within **7 business days**. Please allow reasonable
time for a coordinated fix and release before public disclosure.

## Security Model Overview

Searcher is designed around local-first privacy and defense-in-depth on Windows:

- **WebView2 Isolation**: All UI assets are embedded inside `Searcher.exe` and
  served exclusively from the local virtual origin `https://searcher.localhost`
  with a strict Content Security Policy (`default-src 'self'`, `script-src 'self'`,
  `object-src 'none'`, `frame-ancestors 'none'`) and `X-Content-Type-Options: nosniff`.
  Both navigation (`NavigationStarting`) and native IPC (`WebMessageReceived`)
  enforce strict `https://searcher.localhost/` origin checks.
- **Privilege Separation**:
  - Searcher runs `asInvoker` by default and never requires elevation.
  - When running elevated for NTFS USN indexing, user-triggered launches (files,
    terminals, and `https://` links) are de-elevated via Explorer Shell COM.
  - The optional elevated logon Scheduled Task refuses installation unless
    `Searcher.exe` resides in a protected `Program Files` directory, disables
    demand-start, and scopes triggers and principal identity to the installing
    user's SID.
- **Network & SMB Protection**:
  - Zero telemetry or analytics.
  - UNC network paths (`\\server\share`) are blocked from icon shell probing
    and `statPath` IPC calls to prevent inadvertent SMB/Net-NTLMv2 credential
    disclosure.
- **Verified Updates**:
  - Update checks query only the configured GitHub Releases API over HTTPS,
    ignore drafts/prereleases, restrict asset download URLs to official GitHub
    hosts, and require an exact Windows BCrypt SHA-256 match against
    `SHA256SUMS.txt` before extraction or replacement.
