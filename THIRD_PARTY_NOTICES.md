# Third-Party Notices

Searcher is built with a minimal dependency footprint (zero third-party
JavaScript/CSS frameworks, zero vendored C++ libraries, and Python standard
library only for build scripts). Binary distributions of Searcher statically
link the Microsoft WebView2 SDK loader and interact with standard Windows OS
components listed below.

---

## Microsoft WebView2 SDK (`Microsoft.Web.WebView2`)

- **Component**: `Microsoft.Web.WebView2` (`WebView2.h`, `WebView2LoaderStatic.lib`)
- **Version**: `1.0.2903.40` (or compatible NuGet SDK version used at build time)
- **Source**: <https://aka.ms/webview>
- **License**: BSD-3-Clause

```text
Copyright (C) Microsoft Corporation. All rights reserved.

Redistribution and use in source and binary forms, with or without
modification, are permitted provided that the following conditions are
met:

   * Redistributions of source code must retain the above copyright
notice, this list of conditions and the following disclaimer.
   * Redistributions in binary form must reproduce the above
copyright notice, this list of conditions and the following disclaimer
in the documentation and/or other materials provided with the
distribution.
   * The name of Microsoft Corporation, or the names of its contributors
may not be used to endorse or promote products derived from this
software without specific prior written permission.

THIS SOFTWARE IS PROVIDED BY THE COPYRIGHT HOLDERS AND CONTRIBUTORS
"AS IS" AND ANY EXPRESS OR IMPLIED WARRANTIES, INCLUDING, BUT NOT
LIMITED TO, THE IMPLIED WARRANTIES OF MERCHANTABILITY AND FITNESS FOR
A PARTICULAR PURPOSE ARE DISCLAIMED. IN NO EVENT SHALL THE COPYRIGHT
OWNER OR CONTRIBUTORS BE LIABLE FOR ANY DIRECT, INDIRECT, INCIDENTAL,
SPECIAL, EXEMPLARY, OR CONSEQUENTIAL DAMAGES (INCLUDING, BUT NOT
LIMITED TO, PROCUREMENT OF SUBSTITUTE GOODS OR SERVICES; LOSS OF USE,
DATA, OR PROFITS; OR BUSINESS INTERRUPTION) HOWEVER CAUSED AND ON ANY
THEORY OF LIABILITY, WHETHER IN CONTRACT, STRICT LIABILITY, OR TORT
(INCLUDING NEGLIGENCE OR OTHERWISE) ARISING IN ANY WAY OUT OF THE USE
OF THIS SOFTWARE, EVEN IF ADVISED OF THE POSSIBILITY OF SUCH DAMAGE.
```

---

## Microsoft Windows SDK & Edge WebView2 Runtime

- **Windows SDK / Win32 / WRL / WinHTTP / BCrypt**: Searcher builds against
  standard Microsoft Windows 10/11 SDK headers and system import libraries.
- **Microsoft Edge WebView2 Evergreen Runtime**: Searcher hosts its local UI
  using the Microsoft Edge WebView2 Runtime installed on the user's Windows
  operating system. WebView2 Runtime is governed by Microsoft's license terms
  (<https://developer.microsoft.com/microsoft-edge/webview2/>).
