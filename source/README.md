# WinInspect

<p align="center">
  <img src="assets/brand/svg/strix-logo.svg" alt="WinInspect" width="480">
</p>
<p align="center">
  <b>Window inspection for Windows and Wine</b><br>
  <i>Strix the Window Owl inspects Windows and Wine desktops on your behalf.</i>
</p>

<p align="center">
  <a href="https://github.com/sponsors/mark-e-deyoung"><img src="https://img.shields.io/badge/sponsor-30363D?style=for-the-badge&logo=GitHub-Sponsors&logoColor=#EA4AAA" alt="Sponsor"></a>
  <a href="https://ko-fi.com/peaceactivist"><img src="https://img.shields.io/badge/Ko--fi-F16061?style=for-the-badge&logo=ko-fi&logoColor=white" alt="Ko-fi"></a>
</p>

## About

WinInspect is a remote Windows desktop inspection and automation daemon.
It provides interfaces for window hierarchies, screen capture, input,
process management and other desktop observations/actions. Current qualification
targets are **Windows 10/11** and **Wine 11+**, with exact supported behavior
established by the selected release's evidence. Wine 9/10 qualification is deferred.

The system is designed as a **core + broker + clients** architecture:

- **Core** (`libwininspect_core`) contains shared observation/action logic and backend abstractions.
- **Broker/Daemon** (`wininspectd.exe`) exposes a local IPC API (Windows Named Pipes).
- **Clients**: CLI, Win32 native GUI, SDK and MCP interfaces consume the shared protocol; concurrency and authority behavior require exact-candidate qualification.

## Native qualification

This v0.5.0 source snapshot is for isolated Windows and Wine 11+ testing. The [v0.4.4 release](https://github.com/SemperSupra/WinInspect/releases/tag/v0.4.4) remains the rollback reference. Use synthetic windows and a disposable profile.

The daemon expects wire version `0.4.0` on the first request. Check the response ID and the success flag before using a result. See the [CLI](clients/cli/README.md), [Python SDK](clients/sdk-python/README.md), [TypeScript SDK](clients/sdk-typescript/README.md) and [MCP relay](clients/mcp/README.md) for their individual transport limits.

From the projected source directory, configure a build with static OpenSSL available to CMake.

```powershell
cmake -S . -B build -DWININSPECT_BUILD_TESTS=OFF -DWININSPECT_USE_OPENSSL=ON
cmake --build build --config Release
```

A build with OpenSSL disabled can check local IPC only. It cannot qualify mutual TLS.

## Privacy

WinInspect processes desktop information such as window titles, screenshots and
clipboard content. Connected clients can receive requested observations; network
configuration and retained artifacts affect where that information goes. See
[PRIVACY.md](PRIVACY.md) for the documented data, network and storage behavior.
The v0.5.0 privacy documentation must be reconciled with the qualified
implementation before release.

## License

**Source-Available: PolyForm Noncommercial License + Commercial License**

WinInspect is source-available under the
[PolyForm Noncommercial License 1.0.0](LICENSE).

- **Personal / hobby / educational use:** Free. Audit the source, learn
  from it, use it for personal projects.
- **Internal company use: NOT free.** Companies must purchase a
  [commercial license](COMMERCIAL_LICENSE.md).
- **Commercial resale / embedding:** Requires a commercial license.

See `LICENSE` for the full license text and
[COMMERCIAL_LICENSE.md](COMMERCIAL_LICENSE.md) to purchase a license.
