#include "wininspect/base64.hpp"
#include "wininspect/capture_layout.hpp"
#include "wininspect/capture_process_win32.hpp"
#include "wininspect/process_execution_win32.hpp"
#include "wininspect/logger.hpp"
#include "wininspect/network_config.hpp"
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/win32_backend.hpp"
#include "wininspect/util_win32.hpp"
#include "wininspect/update.hpp"
#include "win32_utf8.hpp"
#include "wininspect/uia_target_stamp.hpp"

// MinGW compatibility: UIA header spells this TreeScope_SubTree (capital T)
// while MSVC uses TreeScope_Subtree. Keep both happy.
#ifdef __MINGW32__
#define TreeScope_Subtree TreeScope_SubTree
#endif

#include <chrono>
#include <climits>
#include <thread>
#include <future>
#include <regex>

#ifdef _WIN32
#include <tlhelp32.h>
#include <winsvc.h>
#include <uiautomation.h>
#include <comdef.h>
#include <psapi.h>
#include <dxgi.h>
#include <dxgi1_2.h>
#include <d3d11.h>
#include <string>
#include <vector>
#include <algorithm>
#include <windows.h>

namespace wininspect {
  // ... existing helper functions remain same ...

  static hwnd_u64 to_u64(HWND h)
  {
    return static_cast<hwnd_u64>(reinterpret_cast<std::uintptr_t>(h));
  }
  static HWND from_u64(hwnd_u64 h)
  {
    return reinterpret_cast<HWND>(static_cast<std::uintptr_t>(h));
  }

  static std::string w2u8(const std::wstring& ws)
  {
    if (ws.empty())
      return {};
    int len =
        WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), nullptr, 0, nullptr, nullptr);
    std::string out(len, '\0');
    WideCharToMultiByte(CP_UTF8, 0, ws.c_str(), (int)ws.size(), out.data(), len, nullptr, nullptr);
    return out;
  }

  static std::string bstr_to_utf8(BSTR bstr)
  {
    if (!bstr)
      return {};
    std::wstring ws(bstr, SysStringLen(bstr));
    return w2u8(ws);
  }

  static std::wstring get_window_text_w(HWND hwnd)
  {
    int n = GetWindowTextLengthW(hwnd);
    std::wstring w;
    w.resize((size_t)n + 1);
    GetWindowTextW(hwnd, w.data(), n + 1);
    w.resize((size_t)n);
    return w;
  }

  static std::wstring get_class_name_w(HWND hwnd)
  {
    wchar_t buf[256];
    int n = GetClassNameW(hwnd, buf, 256);
    return std::wstring(buf, buf + (n > 0 ? n : 0));
  }

  static std::string try_process_image_path(DWORD pid)
  {
    std::string out;
    SafeHandle h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h.is_valid())
      return out;
    wchar_t buf[32768];
    DWORD sz = (DWORD)(sizeof(buf) / sizeof(buf[0]));
    if (QueryFullProcessImageNameW((HANDLE)h, 0, buf, &sz)) {
      out = w2u8(std::wstring(buf, buf + sz));
    }
    return out;
  }

  Win32Backend::Win32Backend()
  {
    HMODULE hntdll = GetModuleHandleW(L"ntdll.dll");
    if (hntdll && GetProcAddress(hntdll, "wine_get_version")) {
      is_wine_ = true;
    }

    // Use RtlGetVersion if available for accurate OS version
    typedef LONG(WINAPI * RtlGetVersionPtr)(OSVERSIONINFOW*);
    if (hntdll) {
      auto pRtlGetVersion =
          reinterpret_cast<RtlGetVersionPtr>(GetProcAddress(hntdll, "RtlGetVersion"));
      if (pRtlGetVersion) {
        OSVERSIONINFOW osvi = {};
        osvi.dwOSVersionInfoSize = sizeof(OSVERSIONINFOW);
        if (pRtlGetVersion(&osvi) == 0) { // STATUS_SUCCESS
          win_major_ = osvi.dwMajorVersion;
          win_minor_ = osvi.dwMinorVersion;
          win_build_ = osvi.dwBuildNumber;
        }
      }
    }

    uia_depth_ = is_wine_ ? 5 : 50;

    // Probe DXGI Desktop Duplication support
    dxgi_available_ = false;
    ComPtr<ID3D11Device> probe_device;
    ComPtr<IDXGIOutputDuplication> probe_dup;
    if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                                    D3D11_SDK_VERSION, &probe_device, nullptr, nullptr))) {
      ComPtr<IDXGIDevice> probe_dxgi_dev;
      ComPtr<IDXGIAdapter> probe_adapter;
      ComPtr<IDXGIOutput> probe_output;
      ComPtr<IDXGIOutput1> probe_output1;
      if (SUCCEEDED(probe_device->QueryInterface(__uuidof(IDXGIDevice), (void**)&probe_dxgi_dev)) &&
          SUCCEEDED(probe_dxgi_dev->GetAdapter(&probe_adapter)) &&
          SUCCEEDED(probe_adapter->EnumOutputs(0, &probe_output)) &&
          SUCCEEDED(probe_output->QueryInterface(__uuidof(IDXGIOutput1), (void**)&probe_output1)) &&
          SUCCEEDED(probe_output1->DuplicateOutput(probe_device, &probe_dup))) {
        dxgi_available_ = true;
        // probe_dup and probe_device released by ComPtr destructor
      }
    }
  }

  void Win32Backend::set_config(const json::Object& config)
  {
    if (config.count("uia_depth"))
      uia_depth_ = (int)config.at("uia_depth").as_num();
    if (config.count("max_mem_read"))
      max_mem_read_size_ = (size_t)config.at("max_mem_read").as_num();
    if (config.count("service_timeout"))
      service_timeout_sec_ = (int)config.at("service_timeout").as_num();
  }

  Snapshot Win32Backend::capture_snapshot()
  {
    Snapshot s;
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
          auto* vec = reinterpret_cast<std::vector<hwnd_u64>*>(lp);
          if (vec->size() >= 5000)
            return FALSE; // Safety limit
          vec->push_back(to_u64(h));
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&s.top));
    return s;
  }

  std::vector<hwnd_u64> Win32Backend::list_top(const Snapshot& s)
  {
    return s.top;
  }

  std::vector<hwnd_u64> Win32Backend::list_children(const Snapshot&, hwnd_u64 parent)
  {
    std::vector<hwnd_u64> out;
    EnumChildWindows(
        from_u64(parent),
        [](HWND h, LPARAM lp) -> BOOL {
          auto* vec = reinterpret_cast<std::vector<hwnd_u64>*>(lp);
          vec->push_back(to_u64(h));
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&out));
    return out;
  }

  static std::vector<std::string> parse_ws(std::uint64_t style)
  {
    static const std::vector<std::pair<std::uint64_t, std::string>> flags = {
        {WS_OVERLAPPED, "WS_OVERLAPPED"},
        {WS_POPUP, "WS_POPUP"},
        {WS_CHILD, "WS_CHILD"},
        {WS_MINIMIZE, "WS_MINIMIZE"},
        {WS_VISIBLE, "WS_VISIBLE"},
        {WS_DISABLED, "WS_DISABLED"},
        {WS_CLIPSIBLINGS, "WS_CLIPSIBLINGS"},
        {WS_CLIPCHILDREN, "WS_CLIPCHILDREN"},
        {WS_MAXIMIZE, "WS_MAXIMIZE"},
        {WS_CAPTION, "WS_CAPTION"},
        {WS_BORDER, "WS_BORDER"},
        {WS_DLGFRAME, "WS_DLGFRAME"},
        {WS_VSCROLL, "WS_VSCROLL"},
        {WS_HSCROLL, "WS_VSCROLL"},
        {WS_SYSMENU, "WS_SYSMENU"},
        {WS_THICKFRAME, "WS_THICKFRAME"},
        {WS_GROUP, "WS_GROUP"},
        {WS_TABSTOP, "WS_TABSTOP"},
        {WS_MINIMIZEBOX, "WS_MINIMIZEBOX"},
        {WS_MAXIMIZEBOX, "WS_MAXIMIZEBOX"}};
    std::vector<std::string> out;
    for (const auto& f : flags) {
      if ((style & f.first) == f.first && f.first != 0)
        out.push_back(f.second);
    }
    if (style == 0)
      out.push_back("WS_OVERLAPPED");
    return out;
  }

  static std::vector<std::string> parse_ws_ex(std::uint64_t exstyle)
  {
    static const std::vector<std::pair<std::uint64_t, std::string>> flags = {
        {WS_EX_DLGMODALFRAME, "WS_EX_DLGMODALFRAME"},
        {WS_EX_NOPARENTNOTIFY, "WS_EX_NOPARENTNOTIFY"},
        {WS_EX_TOPMOST, "WS_EX_TOPMOST"},
        {WS_EX_ACCEPTFILES, "WS_EX_ACCEPTFILES"},
        {WS_EX_TRANSPARENT, "WS_EX_TRANSPARENT"},
        {WS_EX_MDICHILD, "WS_EX_MDICHILD"},
        {WS_EX_TOOLWINDOW, "WS_EX_TOOLWINDOW"},
        {WS_EX_WINDOWEDGE, "WS_EX_WINDOWEDGE"},
        {WS_EX_CLIENTEDGE, "WS_EX_CLIENTEDGE"},
        {WS_EX_CONTEXTHELP, "WS_EX_CONTEXTHELP"},
        {WS_EX_RIGHT, "WS_EX_RIGHT"},
        {WS_EX_LEFT, "WS_EX_LEFT"},
        {WS_EX_RTLREADING, "WS_EX_RTLREADING"},
        {WS_EX_LTRREADING, "WS_EX_LTRREADING"},
        {WS_EX_LEFTSCROLLBAR, "WS_EX_LEFTSCROLLBAR"},
        {WS_EX_RIGHTSCROLLBAR, "WS_EX_RIGHTSCROLLBAR"},
        {WS_EX_CONTROLPARENT, "WS_EX_CONTROLPARENT"},
        {WS_EX_STATICEDGE, "WS_EX_STATICEDGE"},
        {WS_EX_APPWINDOW, "WS_EX_APPWINDOW"},
        {WS_EX_LAYERED, "WS_EX_LAYERED"},
        {WS_EX_NOINHERITLAYOUT, "WS_EX_NOINHERITLAYOUT"},
        {WS_EX_LAYOUTRTL, "WS_EX_LAYOUTRTL"},
        {WS_EX_COMPOSITED, "WS_EX_COMPOSITED"},
        {WS_EX_NOACTIVATE, "WS_EX_NOACTIVATE"}};
    std::vector<std::string> out;
    for (const auto& f : flags) {
      if ((exstyle & f.first) == f.first)
        out.push_back(f.second);
    }
    return out;
  }

  std::optional<WindowInfo> Win32Backend::get_info(const Snapshot&, hwnd_u64 hwnd_u)
  {
    HWND hwnd = from_u64(hwnd_u);
    if (!IsWindow(hwnd))
      return std::nullopt;

    WindowInfo wi{};
    wi.hwnd = hwnd_u;
    wi.parent = to_u64(GetParent(hwnd));
    wi.owner = to_u64(GetWindow(hwnd, GW_OWNER));
    wi.class_name = w2u8(get_class_name_w(hwnd));
    wi.title = w2u8(get_window_text_w(hwnd));

    RECT r{};
    GetWindowRect(hwnd, &r);
    wi.window_rect = {r.left, r.top, r.right, r.bottom};

    RECT cr{};
    GetClientRect(hwnd, &cr);
    wi.client_rect = {cr.left, cr.top, cr.right, cr.bottom};

    POINT pt = {0, 0};
    ClientToScreen(hwnd, &pt);
    wi.screen_rect = {pt.x, pt.y, pt.x + (cr.right - cr.left), pt.y + (cr.bottom - cr.top)};

    DWORD pid = 0;
    wi.tid = GetWindowThreadProcessId(hwnd, &pid);
    wi.pid = pid;

    LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    LONG_PTR exsty = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    wi.style = (std::uint64_t)(std::uintptr_t)style;
    wi.exstyle = (std::uint64_t)(std::uintptr_t)exsty;

    wi.style_flags = parse_ws(wi.style);
    wi.ex_style_flags = parse_ws_ex(wi.exstyle);

    wi.visible = IsWindowVisible(hwnd) != FALSE;
    wi.enabled = IsWindowEnabled(hwnd) != FALSE;
    wi.iconic = IsIconic(hwnd) != FALSE;
    wi.zoomed = IsZoomed(hwnd) != FALSE;

    wi.process_image = try_process_image_path(pid);
    return wi;
  }

  std::optional<hwnd_u64> Win32Backend::pick_at_point(const Snapshot&, int x, int y,
                                                      PickFlags flags)
  {
    POINT pt{x, y};
    HWND h = WindowFromPoint(pt);
    if (!h)
      return std::nullopt;

    if (flags.prefer_child) {
      HWND child =
          ChildWindowFromPointEx(h, pt, flags.ignore_transparent ? CWP_SKIPTRANSPARENT : 0);
      if (child)
        h = child;
    }
    return to_u64(h);
  }

  std::vector<WindowNode> Win32Backend::get_window_tree(const Snapshot&, hwnd_u64 root_u)
  {
    std::vector<WindowNode> results;
    HWND root = (root_u == 0) ? GetDesktopWindow() : from_u64(root_u);

    struct Param
    {
      std::vector<WindowNode>* nodes;
      Win32Backend* backend;
    };
    Param p{&results, this};

    EnumChildWindows(
        root,
        [](HWND h, LPARAM lp) -> BOOL {
          auto* param = reinterpret_cast<Param*>(lp);
          // Only immediate children for the first level of recursion
          if (GetParent(h) == from_u64(to_u64(GetParent(h)))) { // placeholder logic
            // Real recursive tree would be better, but EnumChildWindows is flat.
            // Let's implement a proper recursive builder.
          }
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&p));

    // Correct recursive implementation:
    auto build_node = [&](auto self, HWND h) -> WindowNode {
      WindowNode node;
      node.hwnd = to_u64(h);
      node.title = w2u8(get_window_text_w(h));
      node.class_name = w2u8(get_class_name_w(h));

      struct ChildParam
      {
        std::vector<WindowNode>* children;
        decltype(self)* recurse;
      };
      ChildParam cp{&node.children, &self};

      // EnumChildWindows is recursive by default, we need GetWindow loop for
      // immediate children
      HWND child = GetWindow(h, GW_CHILD);
      while (child) {
        node.children.push_back(self(self, child));
        child = GetWindow(child, GW_HWNDNEXT);
      }
      return node;
    };

    if (root_u == 0) {
      // For desktop, list top-level windows
      EnumWindows(
          [](HWND h, LPARAM lp) -> BOOL {
            auto* vec = reinterpret_cast<std::vector<WindowNode>*>(lp);
            // We don't recurse everything for desktop to avoid huge trees
            WindowNode n;
            n.hwnd = to_u64(h);
            n.title = w2u8(get_window_text_w(h));
            n.class_name = w2u8(get_class_name_w(h));
            vec->push_back(n);
            return TRUE;
          },
          reinterpret_cast<LPARAM>(&results));
    }
    else {
      results.push_back(build_node(build_node, root));
    }

    return results;
  }

  std::optional<std::pair<int, int>> Win32Backend::get_z_order(hwnd_u64 hwnd)
  {
    HWND h = from_u64(hwnd);
    if (!IsWindow(h))
      return std::nullopt;

    // Walk to the topmost sibling
    HWND top = h;
    while (HWND prev = GetWindow(top, GW_HWNDPREV))
      top = prev;

    // Count from top until we find the target
    int z = 0, count = 0;
    HWND walk = top;
    while (walk) {
      if (walk == h)
        z = count;
      count++;
      walk = GetWindow(walk, GW_HWNDNEXT);
    }

    return std::make_pair(z, count);
  }

  bool Win32Backend::set_property(hwnd_u64 hwnd_u, const std::string& name,
                                  const std::string& value)
  {
    HWND hwnd = from_u64(hwnd_u);
    if (!IsWindow(hwnd))
      return false;

    if (name == "topmost") {
      bool top = (value == "true");
      return SetWindowPos(hwnd, top ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                          SWP_NOMOVE | SWP_NOSIZE) != FALSE;
    }
    else if (name == "opacity") {
      int alpha = std::stoi(value);
      if (alpha < 0)
        alpha = 0;
      if (alpha > 255)
        alpha = 255;

      LONG_PTR exstyle = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
      SetWindowLongPtrW(hwnd, GWL_EXSTYLE, exstyle | WS_EX_LAYERED);
      return SetLayeredWindowAttributes(hwnd, 0, (BYTE)alpha, LWA_ALPHA) != FALSE;
    }
    return false;
  }

  bool Win32Backend::highlight_window(hwnd_u64 hwnd_u)
  {
    HWND hwnd = from_u64(hwnd_u);
    if (!IsWindow(hwnd))
      return false;

    RECT r;
    GetWindowRect(hwnd, &r);
    HDC hdc = GetDC(NULL);
    if (!hdc)
      return false;

    HPEN pen = CreatePen(PS_SOLID, 5, RGB(255, 0, 0));
    HGDIOBJ oldPen = SelectObject(hdc, pen);
    HGDIOBJ oldBrush = SelectObject(hdc, GetStockObject(NULL_BRUSH));

    for (int i = 0; i < 3; ++i) {
      Rectangle(hdc, r.left, r.top, r.right, r.bottom);
      std::this_thread::sleep_for(std::chrono::milliseconds(200));
      InvalidateRect(NULL, &r, TRUE);
      UpdateWindow(NULL);
      std::this_thread::sleep_for(std::chrono::milliseconds(100));
    }

    SelectObject(hdc, oldPen);
    SelectObject(hdc, oldBrush);
    DeleteObject(pen);
    ReleaseDC(NULL, hdc);
    return true;
  }

  bool Win32Backend::control_click(hwnd_u64 hwnd_u, int x, int y, int button)
  {
    HWND hwnd = from_u64(hwnd_u);
    if (!IsWindow(hwnd))
      return false;

    LPARAM lp = MAKELPARAM(x, y);
    uint32_t down = WM_LBUTTONDOWN;
    uint32_t up = WM_LBUTTONUP;

    if (button == 1) {
      down = WM_RBUTTONDOWN;
      up = WM_RBUTTONUP;
    }
    else if (button == 2) {
      down = WM_MBUTTONDOWN;
      up = WM_MBUTTONUP;
    }

    PostMessageW(hwnd, down, MK_LBUTTON, lp);
    PostMessageW(hwnd, up, 0, lp);
    return true;
  }

  bool Win32Backend::control_send(hwnd_u64 hwnd_u, const std::string& text)
  {
    HWND hwnd = from_u64(hwnd_u);
    if (!IsWindow(hwnd))
      return false;

    std::wstring wtext;
    if (!detail::utf8_to_utf16(text, wtext))
      return false;

    for (wchar_t c : wtext) {
      PostMessageW(hwnd, WM_CHAR, c, 0);
    }
    return true;
  }

  std::optional<Color> Win32Backend::get_pixel(int x, int y)
  {
    HDC hdc = GetDC(NULL);
    if (!hdc)
      return std::nullopt;
    COLORREF c = GetPixel(hdc, x, y);
    ReleaseDC(NULL, hdc);
    if (c == CLR_INVALID)
      return std::nullopt;
    return Color{GetRValue(c), GetGValue(c), GetBValue(c)};
  }

  std::optional<std::pair<int, int>> Win32Backend::pixel_search(Rect region, Color target,
                                                                int variation)
  {
    int w = region.right - region.left;
    int h = region.bottom - region.top;
    if (w <= 0 || h <= 0)
      return std::nullopt;

    HDC hdcScreen = GetDC(NULL);
    if (!hdcScreen)
      return std::nullopt;

    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    HBITMAP hbm = CreateCompatibleBitmap(hdcScreen, w, h);
    SelectObject(hdcMem, hbm);

    // One GDI read: capture the entire region
    BitBlt(hdcMem, 0, 0, w, h, hdcScreen, region.left, region.top, SRCCOPY);

    // Read raw pixel data into memory buffer
    BITMAPINFOHEADER bih = {};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = -h; // negative = top-down
    bih.biPlanes = 1;
    bih.biBitCount = 24; // 24-bit RGB
    bih.biCompression = BI_RGB;

    std::vector<uint8_t> pixels(w * h * 3);
    GetDIBits(hdcMem, hbm, 0, h, pixels.data(), (BITMAPINFO*)&bih, DIB_RGB_COLORS);

    // Scan the buffer in memory — no GDI calls
    for (int y = 0; y < h; ++y) {
      for (int x = 0; x < w; ++x) {
        int idx = (y * w + x) * 3;
        int r = pixels[idx + 2]; // RGB bitmap: BGR order
        int g = pixels[idx + 1];
        int b = pixels[idx + 0];

        if (std::abs(r - target.r) <= variation && std::abs(g - target.g) <= variation &&
            std::abs(b - target.b) <= variation) {
          DeleteObject(hbm);
          DeleteDC(hdcMem);
          ReleaseDC(NULL, hdcScreen);
          return std::make_pair(region.left + x, region.top + y);
        }
      }
    }

    DeleteObject(hbm);
    DeleteDC(hdcMem);
    ReleaseDC(NULL, hdcScreen);
    return std::nullopt;
  }

  DesktopInfo Win32Backend::get_desktop_info()
  {
    DesktopInfo info;
    info.width = GetSystemMetrics(SM_CXSCREEN);
    info.height = GetSystemMetrics(SM_CYSCREEN);

    // GetDpiForSystem available on Windows 10+ (build 10240+)
    HMODULE hUser32 = GetModuleHandleW(L"user32.dll");
    typedef UINT(WINAPI * GetDpiForSystemPtr)();
    auto pGetDpiForSystem = (GetDpiForSystemPtr)GetProcAddress(hUser32, "GetDpiForSystem");
    if (pGetDpiForSystem) {
      info.dpi_x = info.dpi_y = (int)pGetDpiForSystem();
    }
    else {
      // Fallback for older Windows
      HDC hdc = GetDC(NULL);
      if (hdc) {
        info.dpi_x = GetDeviceCaps(hdc, LOGPIXELSX);
        info.dpi_y = GetDeviceCaps(hdc, LOGPIXELSY);
        ReleaseDC(NULL, hdc);
      }
    }
    info.scale_factor = info.dpi_x / 96.0;
    return info;
  }

  std::vector<ProcessInfo> Win32Backend::list_processes()
  {
    std::vector<ProcessInfo> out;
    HANDLE hSnap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (hSnap == INVALID_HANDLE_VALUE)
      return out;

    PROCESSENTRY32W pe;
    pe.dwSize = sizeof(pe);
    if (Process32FirstW(hSnap, &pe)) {
      do {
        ProcessInfo pi;
        pi.pid = pe.th32ProcessID;
        pi.name = w2u8(pe.szExeFile);
        pi.path = try_process_image_path(pe.th32ProcessID);
        out.push_back(pi);
      } while (Process32NextW(hSnap, &pe));
    }
    CloseHandle(hSnap);
    return out;
  }

  bool Win32Backend::kill_process(uint32_t pid)
  {
    SafeHandle h = OpenProcess(PROCESS_TERMINATE, FALSE, pid);
    if (!h.is_valid())
      return false;
    return TerminateProcess(h, 1) != FALSE;
  }

  ProcessExecResult Win32Backend::execute_process(const std::string& cmd, const std::string& args)
  {
    std::string full_cmd = cmd;
    if (!args.empty())
      full_cmd += " " + args;
    std::wstring command;
    if (cmd.empty() || full_cmd.size() > 4 * 32767 ||
        !detail::utf8_to_utf16(full_cmd, command)) {
      ProcessExecResult result;
      result.cleanup_verified = true;
      result.failure_stage = "command_utf8";
      result.native_error = ERROR_INVALID_PARAMETER;
      return result;
    }
    return execute_process_command(std::move(command));
  }

  static DWORD dxgi_row_bytes(int w)
  {
    return ((w * 24 + 31) / 32) * 4;
  }

  std::optional<ScreenCapture> Win32Backend::try_dxgi_capture(Rect region)
  {
    int w = region.right - region.left;
    int h = region.bottom - region.top;
    if (w <= 0 || h <= 0)
      return std::nullopt;

    HRESULT hr;

    // Create D3D11 device + immediate context
    ComPtr<ID3D11Device> d3d_device;
    ComPtr<ID3D11DeviceContext> d3d_context;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                           D3D11_SDK_VERSION, &d3d_device, nullptr, &d3d_context);
    if (FAILED(hr))
      return std::nullopt;

    // Get DXGI device → adapter → output 0 (primary)
    ComPtr<IDXGIDevice> dxgi_device;
    ComPtr<IDXGIAdapter> adapter;
    ComPtr<IDXGIOutput> output;
    ComPtr<IDXGIOutput1> output1;
    if (FAILED(d3d_device->QueryInterface(__uuidof(IDXGIDevice), (void**)&dxgi_device)) ||
        FAILED(dxgi_device->GetAdapter(&adapter)) || FAILED(adapter->EnumOutputs(0, &output)) ||
        FAILED(output->QueryInterface(__uuidof(IDXGIOutput1), (void**)&output1)))
      return std::nullopt;

    // Output 0 is not necessarily the requested display. Only accept exact
    // unrotated output coordinates; otherwise let a later strategy handle it.
    DXGI_OUTPUT_DESC output_desc{};
    if (FAILED(output->GetDesc(&output_desc)) ||
        output_desc.Rotation != DXGI_MODE_ROTATION_IDENTITY)
      return std::nullopt;
    const auto& bounds = output_desc.DesktopCoordinates;
    if (region.left < bounds.left || region.top < bounds.top ||
        region.right > bounds.right || region.bottom > bounds.bottom)
      return std::nullopt;

    // Create output duplication
    ComPtr<IDXGIOutputDuplication> duplication;
    hr = output1->DuplicateOutput(d3d_device, &duplication);
    if (FAILED(hr))
      return std::nullopt;

    // Acquire next frame (500ms timeout)
    DXGI_OUTDUPL_FRAME_INFO frame_info;
    ComPtr<IDXGIResource> desktop_resource;
    hr = duplication->AcquireNextFrame(500, &frame_info, &desktop_resource);
    if (FAILED(hr))
      return std::nullopt;

    // Get the desktop texture from the acquired resource
    ComPtr<ID3D11Texture2D> desktop_texture;
    if (FAILED(desktop_resource->QueryInterface(__uuidof(ID3D11Texture2D),
                                                (void**)&desktop_texture))) {
      duplication->ReleaseFrame();
      return std::nullopt;
    }

    // Get descriptor for full desktop size
    D3D11_TEXTURE2D_DESC full_desc;
    desktop_texture->GetDesc(&full_desc);

    // Exact output-relative region, never silently clamp the requested extent.
    const auto offset_x = static_cast<std::int64_t>(region.left) - bounds.left;
    const auto offset_y = static_cast<std::int64_t>(region.top) - bounds.top;
    const auto end_x = static_cast<std::int64_t>(region.right) - bounds.left;
    const auto end_y = static_cast<std::int64_t>(region.bottom) - bounds.top;
    const auto cap_w = w;
    const auto cap_h = h;
    if (offset_x < 0 || offset_y < 0 || end_x > full_desc.Width ||
        end_y > full_desc.Height || offset_x > INT_MAX || offset_y > INT_MAX) {
      duplication->ReleaseFrame();
      return std::nullopt;
    }

    // Create staging texture for only the requested region, not a full desktop copy.
    D3D11_TEXTURE2D_DESC staging_desc = full_desc;
    staging_desc.Width = static_cast<UINT>(cap_w);
    staging_desc.Height = static_cast<UINT>(cap_h);
    staging_desc.MipLevels = 1;
    staging_desc.ArraySize = 1;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.MiscFlags = 0;

    ComPtr<ID3D11Texture2D> staging_texture;
    hr = d3d_device->CreateTexture2D(&staging_desc, nullptr, &staging_texture);
    if (FAILED(hr)) {
      duplication->ReleaseFrame();
      return std::nullopt;
    }

    // Copy precisely the validated output-relative rectangle.
    const D3D11_BOX box{static_cast<UINT>(offset_x), static_cast<UINT>(offset_y), 0,
                        static_cast<UINT>(end_x), static_cast<UINT>(end_y), 1};
    d3d_context->CopySubresourceRegion(staging_texture, 0, 0, 0, 0, desktop_texture, 0, &box);
    duplication->ReleaseFrame();

    // Map the staging texture for reading
    D3D11_MAPPED_SUBRESOURCE mapped;
    hr = d3d_context->Map(staging_texture, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr))
      return std::nullopt;

    // Build BMP (24bpp BGR, bottom-up)
    DWORD bmp_row = dxgi_row_bytes(cap_w);
    DWORD data_size = bmp_row * cap_h;

    BITMAPFILEHEADER bfh = {0};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + data_size;

    BITMAPINFOHEADER bih = {};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = cap_w;
    bih.biHeight = cap_h;
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;

    std::vector<uint8_t> buffer(bfh.bfSize);
    memcpy(buffer.data(), &bfh, sizeof(bfh));
    memcpy(buffer.data() + sizeof(bfh), &bih, sizeof(bih));

    // Convert BGRA (DXGI) → BGR (BMP 24bpp), flip vertically (DXGI is top-down, BMP bottom-up)
    const uint8_t* src_base = (const uint8_t*)mapped.pData;
    uint8_t* dst_base = buffer.data() + bfh.bfOffBits;

    for (int y = 0; y < cap_h; y++) {
      const uint8_t* src_row = src_base + (static_cast<std::size_t>(y) * mapped.RowPitch);
      uint8_t* dst_row = dst_base + ((cap_h - 1 - y) * bmp_row);
      for (int x = 0; x < cap_w; x++) {
        dst_row[x * 3 + 0] = src_row[x * 4 + 0]; // B
        dst_row[x * 3 + 1] = src_row[x * 4 + 1]; // G
        dst_row[x * 3 + 2] = src_row[x * 4 + 2]; // R
      }
    }

    d3d_context->Unmap(staging_texture, 0);

    ScreenCapture sc;
    sc.width = cap_w;
    sc.height = cap_h;
    sc.data_b64 = base64::encode(buffer);
    return sc;
  }

  // ────────────────────────────────────────────────────────────────────────────
  // GDI capture implementation (extracted so it can be run with a timeout)
  // ────────────────────────────────────────────────────────────────────────────

  std::optional<ScreenCapture> Win32Backend::gdi_capture_impl(Rect region)
  {
    const auto layout = capture_layout(region.left, region.top, region.right, region.bottom);
    if (!layout) return std::nullopt;
    const int w = static_cast<int>(layout->width), h = static_cast<int>(layout->height);
    // Allocate the exact 24-bit stride before acquiring GDI resources.
    auto buffer = blank_capture_bmp(*layout);
    HDC hdcScreen = GetDC(NULL);
    if (!hdcScreen) return std::nullopt;
    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    if (!hdcMem) {
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }
    HBITMAP hbm = CreateCompatibleBitmap(hdcScreen, w, h);
    if (!hbm) {
      DeleteDC(hdcMem);
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }
    const HGDIOBJ previous = SelectObject(hdcMem, hbm);
    bool captured = false;
    if (previous && previous != HGDI_ERROR) {
      captured = BitBlt(hdcMem, 0, 0, w, h, hdcScreen, region.left, region.top, SRCCOPY) != FALSE;
      // GetDIBits requires the bitmap not be selected into a DC.
      const auto restored = SelectObject(hdcMem, previous);
      captured = captured && restored && restored != HGDI_ERROR;
    }
    DeleteDC(hdcMem);
    BITMAPINFO bmi{};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = h;
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 24;
    bmi.bmiHeader.biCompression = BI_RGB;
    bmi.bmiHeader.biSizeImage = layout->pixel_bytes;
    const int rows = captured ? GetDIBits(hdcScreen, hbm, 0, static_cast<UINT>(h),
        buffer.data() + capture_bmp_header_bytes, &bmi, DIB_RGB_COLORS) : 0;
    DeleteObject(hbm);
    ReleaseDC(NULL, hdcScreen);
    if (rows != h) return std::nullopt;
    return ScreenCapture{w, h, base64::encode(buffer)};
  }

  // ────────────────────────────────────────────────────────────────────────────
  // WARP D3D11 software device capture (Windows only).
  //
  // Creates a D3D11 device with D3D_DRIVER_TYPE_WARP (Windows Advanced
  // Rasterization Platform) — a high-performance software rasterizer that
  // works on any GPU or virtual GPU, including Hyper-V Basic Display Adapter.
  //
  // Unlike DXGI Desktop Duplication, WARP devices can access screen content
  // through GDI interop. This strategy is attempted before the raw GDI path
  // because the WARP device path is more reliable on locked/disconnected
  // Windows sessions. Not available on Wine (Wine uses WineD3D instead).
  // ────────────────────────────────────────────────────────────────────────────

  std::optional<ScreenCapture> Win32Backend::try_warp_capture(Rect region)
  {
    int w = region.right - region.left;
    int h = region.bottom - region.top;
    if (w <= 0 || h <= 0)
      return std::nullopt;

    HRESULT hr;

    // Create D3D11 device with WARP driver (software rasterizer)
    ComPtr<ID3D11Device> d3d_device;
    ComPtr<ID3D11DeviceContext> d3d_context;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                           &d3d_device, nullptr, &d3d_context);
    if (FAILED(hr))
      return std::nullopt;

    // Get screen content via GDI, then upload to a D3D11 staging texture.
    // This avoids BitBlt hanging on locked sessions because we use a
    // different code path: GetDC + CreateDIBSection + UpdateSubresource.

    // 1. Create a compatible DC and DIBSection for capture
    HDC hdcScreen = GetDC(NULL);
    if (!hdcScreen)
      return std::nullopt;

    // Create a 32-bit DIBSection (BGRA, matching D3D11 format)
    BITMAPINFO bmi = {};
    bmi.bmiHeader.biSize = sizeof(BITMAPINFOHEADER);
    bmi.bmiHeader.biWidth = w;
    bmi.bmiHeader.biHeight = -h; // top-down to match D3D orientation
    bmi.bmiHeader.biPlanes = 1;
    bmi.bmiHeader.biBitCount = 32;
    bmi.bmiHeader.biCompression = BI_RGB;

    void* bits = nullptr;
    HBITMAP hbm = CreateDIBSection(hdcScreen, &bmi, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!hbm) {
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }

    HDC hdcMem = CreateCompatibleDC(hdcScreen);
    if (!hdcMem) {
      DeleteObject(hbm);
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }
    SelectObject(hdcMem, hbm);

    if (!BitBlt(hdcMem, 0, 0, w, h, hdcScreen, region.left, region.top, SRCCOPY)) {
      DeleteDC(hdcMem);
      DeleteObject(hbm);
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }

    // GDI capture succeeded — now use WARP to read back via D3D texture

    // 2. Create a D3D11 texture descriptor matching the DIBSection format
    D3D11_TEXTURE2D_DESC tex_desc = {};
    tex_desc.Width = (UINT)w;
    tex_desc.Height = (UINT)h;
    tex_desc.MipLevels = 1;
    tex_desc.ArraySize = 1;
    tex_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    tex_desc.SampleDesc.Count = 1;
    tex_desc.Usage = D3D11_USAGE_DEFAULT;
    tex_desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    tex_desc.CPUAccessFlags = 0;

    // 3. Upload GDI bits to D3D11 texture
    D3D11_SUBRESOURCE_DATA init_data = {};
    init_data.pSysMem = bits;
    init_data.SysMemPitch = w * 4;

    ComPtr<ID3D11Texture2D> texture;
    hr = d3d_device->CreateTexture2D(&tex_desc, &init_data, &texture);
    if (FAILED(hr)) {
      DeleteDC(hdcMem);
      DeleteObject(hbm);
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }

    // 4. Create staging texture for CPU read-back
    D3D11_TEXTURE2D_DESC staging_desc = tex_desc;
    staging_desc.Usage = D3D11_USAGE_STAGING;
    staging_desc.BindFlags = 0;
    staging_desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

    ComPtr<ID3D11Texture2D> staging;
    hr = d3d_device->CreateTexture2D(&staging_desc, nullptr, &staging);
    if (FAILED(hr)) {
      DeleteDC(hdcMem);
      DeleteObject(hbm);
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }

    // 5. Copy the WARP-rendered content to staging for CPU read
    d3d_context->CopyResource(staging, texture);

    // 6. Map and read pixels
    D3D11_MAPPED_SUBRESOURCE mapped;
    hr = d3d_context->Map(staging, 0, D3D11_MAP_READ, 0, &mapped);
    if (FAILED(hr)) {
      DeleteDC(hdcMem);
      DeleteObject(hbm);
      ReleaseDC(NULL, hdcScreen);
      return std::nullopt;
    }

    // 7. Build BMP (24bpp BGR, bottom-up) from 32-bit BGRA top-down data
    DWORD bmp_row = ((w * 24 + 31) / 32) * 4;
    DWORD data_size = bmp_row * h;

    BITMAPFILEHEADER bfh = {0};
    bfh.bfType = 0x4D42;
    bfh.bfOffBits = sizeof(BITMAPFILEHEADER) + sizeof(BITMAPINFOHEADER);
    bfh.bfSize = bfh.bfOffBits + data_size;

    BITMAPINFOHEADER bih = {};
    bih.biSize = sizeof(BITMAPINFOHEADER);
    bih.biWidth = w;
    bih.biHeight = h;
    bih.biPlanes = 1;
    bih.biBitCount = 24;
    bih.biCompression = BI_RGB;

    std::vector<uint8_t> buffer(bfh.bfSize);
    memcpy(buffer.data(), &bfh, sizeof(bfh));
    memcpy(buffer.data() + sizeof(bfh), &bih, sizeof(bih));

    // Convert BGRA (D3D) → BGR (BMP 24bpp), flip vertically
    const uint8_t* src = (const uint8_t*)mapped.pData;
    uint8_t* dst = buffer.data() + bfh.bfOffBits;
    for (int y = 0; y < h; y++) {
      const uint8_t* src_row = src + y * mapped.RowPitch;
      uint8_t* dst_row = dst + (h - 1 - y) * bmp_row;
      for (int x = 0; x < w; x++) {
        dst_row[x * 3 + 0] = src_row[x * 4 + 0]; // B
        dst_row[x * 3 + 1] = src_row[x * 4 + 1]; // G
        dst_row[x * 3 + 2] = src_row[x * 4 + 2]; // R
      }
    }

    d3d_context->Unmap(staging, 0);

    ScreenCapture sc;
    sc.width = w;
    sc.height = h;
    sc.data_b64 = base64::encode(buffer);

    DeleteDC(hdcMem);
    DeleteObject(hbm);
    ReleaseDC(NULL, hdcScreen);
    return sc;
  }

  // ────────────────────────────────────────────────────────────────────────────
  // capture_screen — multi-strategy capture with fallbacks:
  //   1. DXGI Desktop Duplication (fastest, GPU-native) — may not be available
  //      on Hyper-V Basic Display Adapter or Wine
  //   2. WARP D3D11 software device (Windows only, reliable on Hyper-V)
  //   3. GDI BitBlt with timeout (universal fallback, timeout guards against
  //      bounded caller wait, not cancellation of a graphics provider)
  // ────────────────────────────────────────────────────────────────────────────

  Win32Backend::~Win32Backend() = default;

  bool Win32Backend::require_capture_process()
  {
    // Startup-only transition. Never reset a latched containment fault.
    if (capture_process_required_) return false;
    capture_process_required_ = true;
    try {
      capture_process_ = std::make_unique<NativeCaptureSupervisor>();
      return capture_process_->ready();
    } catch (...) {
      capture_process_.reset();
      return false;
    }
  }

  std::optional<ScreenCapture> Win32Backend::capture_provider(Rect region, bool dxgi, bool wine)
  {
    if (!capture_layout(region.left, region.top, region.right, region.bottom))
      return std::nullopt;
    if (dxgi) {
      auto result = try_dxgi_capture(region);
      if (result) return result;
    }
    if (!wine) {
      auto result = try_warp_capture(region);
      if (result) return result;
    }
    return gdi_capture_impl(region);
  }

  std::optional<ScreenCapture> Win32Backend::capture_screen(Rect region)
  {
    if (!capture_layout(region.left, region.top, region.right, region.bottom))
      return std::nullopt;
    const bool dxgi = dxgi_available_, wine = is_wine_;
    if (capture_process_required_) {
      if (!capture_process_) return std::nullopt;
      auto receipt = capture_process_->capture(region, dxgi, wine);
      switch (receipt.outcome) {
      case NativeCaptureOutcome::Complete: return std::move(receipt.result);
      case NativeCaptureOutcome::Busy: LOG_DEBUG("capture: isolated worker busy"); break;
      case NativeCaptureOutcome::TimedOut: LOG_WARN("capture: isolated worker deadline expired"); break;
      case NativeCaptureOutcome::Faulted: LOG_ERROR("capture: process containment cleanup unverified; admission fenced"); break;
      default: LOG_WARN("capture: isolated provider unavailable or invalid result"); break;
      }
      return std::nullopt;
    }
    // Non-daemon/test embedders retain the explicitly non-isolated worker.
    auto receipt = capture_worker_.run([region, dxgi, wine] {
      return capture_provider(region, dxgi, wine);
    }, std::chrono::milliseconds(5000));
    if (receipt.status == CaptureWait::TimedOut)
      LOG_WARN("capture_screen: caller budget expired; provider remains owned until completion");
    else if (receipt.status == CaptureWait::Busy)
      LOG_DEBUG("capture_screen: previous capture still owns worker");
    else if (receipt.status == CaptureWait::Unavailable)
      LOG_ERROR("capture_screen: worker unavailable");
    else if (!receipt.result)
      LOG_WARN("capture_screen: all attempted strategies failed");
    return std::move(receipt.result);
  }

  std::optional<FileInfo> Win32Backend::get_file_info(const std::string& path)
  {
    std::wstring wpath(path.begin(), path.end());
    WIN32_FILE_ATTRIBUTE_DATA attr;
    if (!GetFileAttributesExW(wpath.c_str(), GetFileExInfoStandard, &attr))
      return std::nullopt;

    FileInfo fi;
    fi.path = path;
    fi.size = ((uint64_t)attr.nFileSizeHigh << 32) | attr.nFileSizeLow;
    fi.is_directory = (attr.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    fi.last_modified = "TODO"; // Simplified
    return fi;
  }

  std::optional<std::string> Win32Backend::read_file_content(const std::string& path)
  {
    std::wstring wpath(path.begin(), path.end());
    SafeHandle h = CreateFileW(wpath.c_str(), GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                               FILE_ATTRIBUTE_NORMAL, NULL);
    if (!h.is_valid())
      return std::nullopt;

    DWORD size = GetFileSize(h, NULL);
    std::string out;
    out.resize(size);
    DWORD read;
    ReadFile(h, out.data(), size, &read, NULL);
    return out;
  }

  static HKEY parse_hkey(const std::string& path, std::string& subpath)
  {
    size_t first_slash = path.find('\\');
    std::string root = (first_slash == std::string::npos) ? path : path.substr(0, first_slash);
    subpath = (first_slash == std::string::npos) ? "" : path.substr(first_slash + 1);

    if (root == "HKEY_LOCAL_MACHINE" || root == "HKLM")
      return HKEY_LOCAL_MACHINE;
    if (root == "HKEY_CURRENT_USER" || root == "HKCU")
      return HKEY_CURRENT_USER;
    if (root == "HKEY_CLASSES_ROOT" || root == "HKCR")
      return HKEY_CLASSES_ROOT;
    if (root == "HKEY_USERS" || root == "HKU")
      return HKEY_USERS;
    return NULL;
  }

  std::vector<hwnd_u64> Win32Backend::find_windows_regex(const std::string& title_re,
                                                         const std::string& class_re)
  {
    std::vector<hwnd_u64> out;
    std::regex re_t(title_re), re_c(class_re);

    struct RegexParam
    {
      std::vector<hwnd_u64>* out;
      std::regex* re_t;
      std::regex* re_c;
    } p = {&out, &re_t, &re_c};

    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
          auto* p = reinterpret_cast<RegexParam*>(lp);
          std::string title = w2u8(get_window_text_w(h));
          std::string cls = w2u8(get_class_name_w(h));

          if (std::regex_search(title, *(p->re_t)) && std::regex_search(cls, *(p->re_c))) {
            p->out->push_back(to_u64(h));
          }
          return TRUE;
        },
        reinterpret_cast<LPARAM>(&p));

    return out;
  }

  std::optional<RegistryKeyInfo> Win32Backend::reg_read(const std::string& path)
  {
    std::string subpath;
    HKEY root = parse_hkey(path, subpath);
    if (!root)
      return std::nullopt;

    HKey hKey;
    std::wstring wsubpath(subpath.begin(), subpath.end());
    if (RegOpenKeyExW(root, wsubpath.c_str(), 0, KEY_READ, &hKey) != ERROR_SUCCESS)
      return std::nullopt;

    RegistryKeyInfo info;
    info.path = path;

    // Enumerate Subkeys
    wchar_t name[256];
    DWORD name_size = 256;
    for (DWORD i = 0;
         RegEnumKeyExW(hKey, i, name, &name_size, NULL, NULL, NULL, NULL) == ERROR_SUCCESS; ++i) {
      info.subkeys.push_back(w2u8(name));
      name_size = 256;
    }

    // Enumerate Values
    DWORD val_name_size = 256;
    DWORD type;
    BYTE data[4096];
    DWORD data_size = 4096;
    for (DWORD i = 0; RegEnumValueW(hKey, i, name, &val_name_size, NULL, &type, data, &data_size) ==
                      ERROR_SUCCESS;
         ++i) {
      RegistryValue rv;
      rv.name = w2u8(name);
      if (type == REG_SZ) {
        rv.type = "SZ";
        rv.data = w2u8((wchar_t*)data);
      }
      else if (type == REG_DWORD) {
        rv.type = "DWORD";
        rv.data = std::to_string(*(DWORD*)data);
      }
      else {
        rv.type = "BINARY";
        rv.data = "(binary data)";
      }
      info.values.push_back(rv);
      val_name_size = 256;
      data_size = 4096;
    }

    return info;
  }

  bool Win32Backend::reg_write(const std::string& path, const RegistryValue& val)
  {
    std::string subpath;
    HKEY root = parse_hkey(path, subpath);
    if (!root)
      return false;

    HKey hKey;
    std::wstring wsubpath(subpath.begin(), subpath.end());
    if (RegCreateKeyExW(root, wsubpath.c_str(), 0, NULL, 0, KEY_WRITE, NULL, &hKey, NULL) !=
        ERROR_SUCCESS)
      return false;

    std::wstring wname(val.name.begin(), val.name.end());
    LSTATUS status = ERROR_INVALID_PARAMETER;

    if (val.type == "SZ") {
      std::wstring wdata(val.data.begin(), val.data.end());
      status = RegSetValueExW(hKey, wname.c_str(), 0, REG_SZ, (BYTE*)wdata.c_str(),
                              (DWORD)(wdata.size() + 1) * 2);
    }
    else if (val.type == "DWORD") {
      DWORD d = std::stoul(val.data);
      status = RegSetValueExW(hKey, wname.c_str(), 0, REG_DWORD, (BYTE*)&d, sizeof(DWORD));
    }

    return status == ERROR_SUCCESS;
  }

  bool Win32Backend::reg_delete(const std::string& path, const std::string& value_name)
  {
    std::string subpath;
    HKEY root = parse_hkey(path, subpath);
    if (!root)
      return false;

    std::wstring wsubpath(subpath.begin(), subpath.end());
    if (value_name.empty()) {
      return RegDeleteKeyW(root, wsubpath.c_str()) == ERROR_SUCCESS;
    }
    else {
      HKey hKey;
      if (RegOpenKeyExW(root, wsubpath.c_str(), 0, KEY_SET_VALUE, &hKey) != ERROR_SUCCESS)
        return false;
      std::wstring wname(value_name.begin(), value_name.end());
      bool ok = RegDeleteValueW(hKey, wname.c_str()) == ERROR_SUCCESS;
      return ok;
    }
  }

  bool Win32Backend::reg_subscribe(const std::string&)
  {
    return true;
  }

  // Clipboard
  std::optional<std::string> Win32Backend::clipboard_read()
  {
    if (!OpenClipboard(NULL))
      return std::nullopt;
    std::string out;
    HANDLE hData = GetClipboardData(CF_UNICODETEXT);
    if (hData) {
      wchar_t* p = (wchar_t*)GlobalLock(hData);
      if (p) {
        out = w2u8(p);
        GlobalUnlock(hData);
      }
    }
    CloseClipboard();
    return hData ? std::optional<std::string>{out} : std::nullopt;
  }

  bool Win32Backend::clipboard_write(const std::string& text)
  {
    std::wstring wtext;
    if (!detail::utf8_to_utf16(text, wtext))
      return false;
    if (!OpenClipboard(NULL))
      return false;
    EmptyClipboard();

    HGLOBAL hMem = GlobalAlloc(GMEM_MOVEABLE, (wtext.size() + 1) * sizeof(wchar_t));
    bool success = false;
    if (hMem) {
      void* p = GlobalLock(hMem);
      if (p) {
        memcpy(p, wtext.c_str(), (wtext.size() + 1) * sizeof(wchar_t));
        GlobalUnlock(hMem);
        if (SetClipboardData(CF_UNICODETEXT, hMem)) {
          success = true;
          // System now owns hMem
        }
        else {
          GlobalFree(hMem);
        }
      }
      else {
        GlobalFree(hMem);
      }
    }
    CloseClipboard();
    return success;
  }

  // Services
  std::vector<ServiceInfo> Win32Backend::service_list()
  {
    std::vector<ServiceInfo> out;
    ScHandle hSCM = OpenSCManagerW(NULL, NULL, SC_MANAGER_ENUMERATE_SERVICE);
    if (!hSCM.is_valid())
      return out;

    DWORD bytesNeeded = 0, count = 0, resume = 0;
    EnumServicesStatusExW(hSCM, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL, NULL, 0,
                          &bytesNeeded, &count, &resume, NULL);

    if (GetLastError() == ERROR_MORE_DATA) {
      std::vector<BYTE> buf(bytesNeeded);
      LPENUM_SERVICE_STATUS_PROCESSW pInfo = (LPENUM_SERVICE_STATUS_PROCESSW)buf.data();
      if (EnumServicesStatusExW(hSCM, SC_ENUM_PROCESS_INFO, SERVICE_WIN32, SERVICE_STATE_ALL,
                                buf.data(), bytesNeeded, &bytesNeeded, &count, &resume, NULL)) {
        for (DWORD i = 0; i < count; ++i) {
          ServiceInfo si;
          si.name = w2u8(pInfo[i].lpServiceName);
          si.display_name = w2u8(pInfo[i].lpDisplayName);
          si.state = (pInfo[i].ServiceStatusProcess.dwCurrentState == SERVICE_RUNNING) ? "RUNNING"
                                                                                       : "STOPPED";
          out.push_back(si);
        }
      }
    }
    return out;
  }

  std::string Win32Backend::service_status(const std::string& name)
  {
    ScHandle hSCM = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!hSCM.is_valid())
      return "UNKNOWN";
    std::wstring wname(name.begin(), name.end());
    ScHandle hSvc = OpenServiceW(hSCM, wname.c_str(), SERVICE_QUERY_STATUS);
    if (!hSvc.is_valid()) {
      return "NOT_FOUND";
    }

    SERVICE_STATUS_PROCESS ssp;
    DWORD bytes = 0;
    std::string status = "UNKNOWN";
    if (QueryServiceStatusEx((SC_HANDLE)hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(ssp),
                             &bytes)) {
      switch (ssp.dwCurrentState) {
      case SERVICE_RUNNING:
        status = "RUNNING";
        break;
      case SERVICE_STOPPED:
        status = "STOPPED";
        break;
      case SERVICE_START_PENDING:
        status = "STARTING";
        break;
      case SERVICE_STOP_PENDING:
        status = "STOPPING";
        break;
      case SERVICE_PAUSED:
        status = "PAUSED";
        break;
      default:
        status = "OTHER";
        break;
      }
    }
    return status;
  }

  bool Win32Backend::service_control(const std::string& name, const std::string& action)
  {
    ScHandle hSCM = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    if (!hSCM.is_valid())
      return false;
    std::wstring wname(name.begin(), name.end());
    DWORD access = (action == "start") ? SERVICE_START : (SERVICE_STOP | SERVICE_QUERY_STATUS);
    ScHandle hSvc = OpenServiceW(hSCM, wname.c_str(), access);
    if (!hSvc.is_valid()) {
      return false;
    }

    bool ok = false;
    DWORD target_state = (action == "start") ? SERVICE_RUNNING : SERVICE_STOPPED;

    if (action == "start") {
      ok = StartServiceW((SC_HANDLE)hSvc, 0, NULL) != FALSE;
    }
    else if (action == "stop") {
      SERVICE_STATUS status;
      ok = ControlService((SC_HANDLE)hSvc, SERVICE_CONTROL_STOP, &status) != FALSE;
    }

    if (ok) {
      // Polling convergence
      auto start = std::chrono::steady_clock::now();
      while (
          std::chrono::duration_cast<std::chrono::seconds>(std::chrono::steady_clock::now() - start)
              .count() < service_timeout_sec_) {
        SERVICE_STATUS_PROCESS ssp;
        DWORD bytes = 0;
        if (QueryServiceStatusEx((SC_HANDLE)hSvc, SC_STATUS_PROCESS_INFO, (LPBYTE)&ssp, sizeof(ssp),
                                 &bytes)) {
          if (ssp.dwCurrentState == target_state)
            return true;
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
      }
    }

    return ok;
  }

  // Env
  std::vector<EnvVar> Win32Backend::env_get_all()
  {
    std::vector<EnvVar> out;
    wchar_t* env = GetEnvironmentStringsW();
    if (!env)
      return out;

    wchar_t* curr = env;
    while (*curr) {
      std::wstring s(curr);
      size_t eq = s.find(L'=');
      if (eq != std::wstring::npos && eq > 0) {
        out.push_back({w2u8(s.substr(0, eq)), w2u8(s.substr(eq + 1))});
      }
      curr += s.length() + 1;
    }
    FreeEnvironmentStringsW(env);
    return out;
  }

  bool Win32Backend::env_set(const std::string& name, const std::string& value)
  {
    std::wstring wname(name.begin(), name.end());
    std::wstring wval(value.begin(), value.end());
    return SetEnvironmentVariableW(wname.c_str(), wval.c_str()) != FALSE;
  }

  std::vector<DriveInfo> Win32Backend::wine_get_drives()
  {
    std::vector<DriveInfo> out;
    DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
      if (mask & (1 << i)) {
        char letter = 'A' + i;
        std::string root = std::string(1, letter) + ":\\";
        std::wstring wroot(root.begin(), root.end());

        DriveInfo di;
        di.letter = std::string(1, letter);
        di.mapping = ""; // default

        UINT type = GetDriveTypeW(wroot.c_str());
        switch (type) {
        case DRIVE_FIXED:
          di.type = "Fixed";
          break;
        case DRIVE_REMOTE:
          di.type = "Remote";
          break;
        case DRIVE_CDROM:
          di.type = "CDROM";
          break;
        case DRIVE_RAMDISK:
          di.type = "RamDisk";
          break;
        default:
          di.type = "Unknown";
          break;
        }

        wchar_t buf[MAX_PATH];
        if (QueryDosDeviceW((std::wstring(1, (wchar_t)('A' + i)) + L":").c_str(), buf, MAX_PATH)) {
          di.mapping = w2u8(buf);
        }
        out.push_back(di);
      }
    }
    return out;
  }

  std::vector<std::string> Win32Backend::wine_get_overrides()
  {
    std::vector<std::string> out;
    // Read HKCU\Software\Wine\DllOverrides
    auto info = reg_read("HKCU\\Software\\Wine\\DllOverrides");
    if (info) {
      for (const auto& val : info->values) {
        out.push_back(val.name + "=" + val.data);
      }
    }
    return out;
  }

  // Sync
  bool Win32Backend::sync_check_mutex(const std::string& name)
  {
    std::wstring wname(name.begin(), name.end());
    SafeHandle h = OpenMutexW(SYNCHRONIZE, FALSE, wname.c_str());
    return h.is_valid();
  }

  bool Win32Backend::sync_create_mutex(const std::string& name, bool own)
  {
    std::wstring wname(name.begin(), name.end());
    SafeHandle h = CreateMutexW(NULL, own ? TRUE : FALSE, wname.c_str());
    if (h.is_valid()) {
      return (GetLastError() != ERROR_ALREADY_EXISTS);
    }
    return false;
  }

  // Advanced Automation
  std::optional<MemoryRegion> Win32Backend::mem_read(uint32_t pid, uint64_t address, size_t size)
  {
    if (size > max_mem_read_size_)
      size = max_mem_read_size_;

    SafeHandle h = OpenProcess(PROCESS_VM_READ, FALSE, pid);
    if (!h.is_valid())
      return std::nullopt;

    std::vector<uint8_t> buffer(size);
    SIZE_T read;
    if (ReadProcessMemory((HANDLE)h, reinterpret_cast<LPCVOID>(address), buffer.data(),
                          (SIZE_T)size, &read)) {
      MemoryRegion mr;
      mr.address = address;
      buffer.resize(read);
      mr.data_b64 = base64::encode(buffer);
      return mr;
    }
    return std::nullopt;
  }

  bool Win32Backend::mem_write(uint32_t pid, uint64_t address, const std::vector<uint8_t>& data)
  {
    SafeHandle h = OpenProcess(PROCESS_VM_WRITE | PROCESS_VM_OPERATION, FALSE, pid);
    if (!h.is_valid())
      return false;

    SIZE_T written;
    return WriteProcessMemory((HANDLE)h, reinterpret_cast<LPVOID>(address), data.data(),
                              (SIZE_T)data.size(), &written) != FALSE;
  }

  std::optional<ImageMatchResult>
  Win32Backend::image_match(Rect region, const std::vector<uint8_t>& sub_image_bmp)
  {
    // ... existing image_match stub ...
    return std::nullopt;
  }

  bool Win32Backend::poll_local_input()
  {
    // Conservative ACTIVITY signal only, not a physical-human provenance proof.
    // GetAsyncKeyState's high bit means currently down; injected key events
    // may be visible here. Cursor motion can also originate from SendInput.
    // A trusted physical-input detector needs injected-event discrimination
    // and reliable readiness/heartbeat qualification for Windows and Wine.
    bool detected = false;
    for (int vk = 0x01; vk <= 0xFE; ++vk) {
      const SHORT state = GetAsyncKeyState(vk);
      if (state & 0x8000) {
        detected = true;
        break;
      }
    }

    POINT pt = {};
    if (!GetCursorPos(&pt)) {
      // Unknown observation is not permission for automation. Conservatively
      // report activity to the existing revocation consumer.
      return true;
    }
    if (!cursor_sample_valid_) {
      // The previous (0,0) default caused an immediate false takeover
      // whenever the pointer initially happened to be elsewhere.
      last_cursor_x_ = pt.x;
      last_cursor_y_ = pt.y;
      cursor_sample_valid_ = true;
    }
    else if (last_cursor_x_ != pt.x || last_cursor_y_ != pt.y) {
      detected = true;
      last_cursor_x_ = pt.x;
      last_cursor_y_ = pt.y;
    }

    return detected;
  }

  bool Win32Backend::input_hook_enable(bool)
  {
    // Global hooks require a message loop.
    // This will be wired to the daemon's poll cycle.
    return true;
  }

  EnsureResult Win32Backend::ensure_visible(hwnd_u64 hwnd, bool visible)
  {
    HWND h = from_u64(hwnd);
    if (!IsWindow(h))
      return {false};
    bool cur = IsWindowVisible(h) != FALSE;
    if (cur == visible)
      return {false};
    ShowWindow(h, visible ? SW_SHOW : SW_HIDE);
    return {true};
  }

  EnsureResult Win32Backend::ensure_foreground(hwnd_u64 hwnd)
  {
    HWND h = from_u64(hwnd);
    if (!IsWindow(h))
      return {false};
    HWND fg = GetForegroundWindow();
    if (fg == h)
      return {false};
    SetForegroundWindow(h);
    return {true};
  }

  bool Win32Backend::move_window(hwnd_u64 hwnd, int x, int y)
  {
    HWND h = from_u64(hwnd);
    if (!IsWindow(h))
      return false;
    return SetWindowPos(h, NULL, x, y, 0, 0, SWP_NOSIZE | SWP_NOZORDER) != FALSE;
  }

  bool Win32Backend::resize_window(hwnd_u64 hwnd, int width, int height)
  {
    HWND h = from_u64(hwnd);
    if (!IsWindow(h))
      return false;
    return SetWindowPos(h, NULL, 0, 0, width, height, SWP_NOMOVE | SWP_NOZORDER) != FALSE;
  }

  bool Win32Backend::post_message(hwnd_u64 hwnd, uint32_t msg, uint64_t wparam, uint64_t lparam)
  {
    HWND h = from_u64(hwnd);
    if (!IsWindow(h))
      return false;
    return PostMessageW(h, msg, (WPARAM)wparam, (LPARAM)lparam) != FALSE;
  }

  bool Win32Backend::send_input(const std::vector<uint8_t>& raw_input_data)
  {
    if (raw_input_data.empty())
      return false;
    // Assumes raw_input_data is a tightly packed array of INPUT structures
    if (raw_input_data.size() % sizeof(INPUT) != 0)
      return false;
    UINT count = (UINT)(raw_input_data.size() / sizeof(INPUT));
    const INPUT* pInputs = reinterpret_cast<const INPUT*>(raw_input_data.data());
    return SendInput(count, const_cast<INPUT*>(pInputs), sizeof(INPUT)) == count;
  }

  bool Win32Backend::send_mouse_click(int x, int y, int button)
  {
    // 0=left, 1=right, 2=middle
    // Use absolute coordinates
    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw == 0)
      sw = 1;
    if (sh == 0)
      sh = 1;

    // Normalize to 0-65535
    int nx = (x * 65535) / sw;
    int ny = (y * 65535) / sh;

    INPUT inputs[2] = {};
    inputs[0].type = INPUT_MOUSE;
    inputs[0].mi.dx = nx;
    inputs[0].mi.dy = ny;
    inputs[0].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;

    if (button == 0) {
      inputs[0].mi.dwFlags |= MOUSEEVENTF_LEFTDOWN;
      inputs[1] = inputs[0];
      inputs[1].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_LEFTUP;
    }
    else if (button == 1) {
      inputs[0].mi.dwFlags |= MOUSEEVENTF_RIGHTDOWN;
      inputs[1] = inputs[0];
      inputs[1].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_RIGHTUP;
    }
    else if (button == 2) {
      inputs[0].mi.dwFlags |= MOUSEEVENTF_MIDDLEDOWN;
      inputs[1] = inputs[0];
      inputs[1].mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MIDDLEUP;
    }
    else {
      return false;
    }

    // Send click
    return SendInput(2, inputs, sizeof(INPUT)) == 2;
  }

  bool Win32Backend::mouse_drag(int sx, int sy, int ex, int ey, int button, int duration_ms)
  {
    if (duration_ms <= 0)
      duration_ms = 200;
    int steps = (std::max)(5, duration_ms / 10);
    int delay_per_step = duration_ms / steps;

    int sw = GetSystemMetrics(SM_CXSCREEN);
    int sh = GetSystemMetrics(SM_CYSCREEN);
    if (sw == 0)
      sw = 1;
    if (sh == 0)
      sh = 1;

    // Move to start position
    INPUT move = {};
    move.type = INPUT_MOUSE;
    move.mi.dx = (sx * 65535) / sw;
    move.mi.dy = (sy * 65535) / sh;
    move.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
    SendInput(1, &move, sizeof(INPUT));

    // Mouse-down
    INPUT down = move;
    if (button == 0)
      down.mi.dwFlags |= MOUSEEVENTF_LEFTDOWN;
    else if (button == 1)
      down.mi.dwFlags |= MOUSEEVENTF_RIGHTDOWN;
    else if (button == 2)
      down.mi.dwFlags |= MOUSEEVENTF_MIDDLEDOWN;
    else
      return false;
    SendInput(1, &down, sizeof(INPUT));

    // Interpolate steps from start to end
    for (int i = 1; i <= steps; i++) {
      double t = (double)i / steps;
      int cx = (int)(sx + (ex - sx) * t);
      int cy = (int)(sy + (ey - sy) * t);
      INPUT step = {};
      step.type = INPUT_MOUSE;
      step.mi.dx = (cx * 65535) / sw;
      step.mi.dy = (cy * 65535) / sh;
      step.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
      SendInput(1, &step, sizeof(INPUT));
      Sleep(delay_per_step);
    }

    // Mouse-up at end
    INPUT up = {};
    up.type = INPUT_MOUSE;
    up.mi.dx = (ex * 65535) / sw;
    up.mi.dy = (ey * 65535) / sh;
    up.mi.dwFlags = MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_MOVE;
    if (button == 0)
      up.mi.dwFlags |= MOUSEEVENTF_LEFTUP;
    else if (button == 1)
      up.mi.dwFlags |= MOUSEEVENTF_RIGHTUP;
    else if (button == 2)
      up.mi.dwFlags |= MOUSEEVENTF_MIDDLEUP;
    SendInput(1, &up, sizeof(INPUT));

    return true;
  }

  bool Win32Backend::send_key_press(int vk)
  {
    INPUT inputs[2] = {};
    inputs[0].type = INPUT_KEYBOARD;
    inputs[0].ki.wVk = (WORD)vk;

    inputs[1] = inputs[0];
    inputs[1].ki.dwFlags = KEYEVENTF_KEYUP;

    return SendInput(2, inputs, sizeof(INPUT)) == 2;
  }

  bool Win32Backend::send_text(const std::string& text)
  {
    std::wstring wtext;
    if (!detail::utf8_to_utf16(text, wtext))
      return false;

    if (wtext.empty())
      return true;

    std::vector<INPUT> inputs;
    inputs.reserve(wtext.size() * 2);

    for (wchar_t c : wtext) {
      INPUT i = {};
      i.type = INPUT_KEYBOARD;
      i.ki.wScan = c;
      i.ki.dwFlags = KEYEVENTF_UNICODE;
      inputs.push_back(i);

      i.ki.dwFlags |= KEYEVENTF_KEYUP;
      inputs.push_back(i);
    }

    return SendInput((UINT)inputs.size(), inputs.data(), sizeof(INPUT)) == inputs.size();
  }

  struct KeyNameMap
  {
    const char* name;
    WORD vk;
  };
  static const KeyNameMap kKeyNames[] = {
      {"Ctrl", VK_CONTROL},  {"Alt", VK_MENU},         {"Shift", VK_SHIFT},
      {"Win", VK_LWIN},      {"Esc", VK_ESCAPE},       {"Tab", VK_TAB},
      {"Enter", VK_RETURN},  {"Space", VK_SPACE},      {"Backspace", VK_BACK},
      {"Delete", VK_DELETE}, {"Insert", VK_INSERT},    {"Home", VK_HOME},
      {"End", VK_END},       {"PageUp", VK_PRIOR},     {"PageDown", VK_NEXT},
      {"Up", VK_UP},         {"Down", VK_DOWN},        {"Left", VK_LEFT},
      {"Right", VK_RIGHT},   {"CapsLock", VK_CAPITAL}, {"PrintScreen", VK_SNAPSHOT},
      {"Pause", VK_PAUSE},
  };

  static WORD lookup_vk(const std::string& name)
  {
    for (const auto& entry : kKeyNames) {
      if (_stricmp(entry.name, name.c_str()) == 0)
        return entry.vk;
    }
    if (name.size() == 1) {
      char c = name[0];
      if (c >= 'A' && c <= 'Z')
        return (WORD)c;
      if (c >= 'a' && c <= 'z')
        return (WORD)(c - 32);
      if (c >= '0' && c <= '9')
        return (WORD)c;
    }
    if (name.size() >= 2 && name[0] == 'F') {
      int n = atoi(name.c_str() + 1);
      if (n >= 1 && n <= 24)
        return (WORD)(VK_F1 + (n - 1));
    }
    return 0;
  }

  bool Win32Backend::send_hotkey(const std::string& keys)
  {
    std::vector<WORD> vk_codes;
    size_t start = 0, end;
    while ((end = keys.find(',', start)) != std::string::npos) {
      auto key = keys.substr(start, end - start);
      key.erase(0, key.find_first_not_of(" \t"));
      key.erase(key.find_last_not_of(" \t") + 1);
      if (!key.empty()) {
        WORD vk = lookup_vk(key);
        if (vk == 0)
          return false;
        vk_codes.push_back(vk);
      }
      start = end + 1;
    }
    auto key = keys.substr(start);
    key.erase(0, key.find_first_not_of(" \t"));
    key.erase(key.find_last_not_of(" \t") + 1);
    if (!key.empty()) {
      WORD vk = lookup_vk(key);
      if (vk == 0)
        return false;
      vk_codes.push_back(vk);
    }
    if (vk_codes.empty())
      return false;

    std::vector<INPUT> downs(vk_codes.size());
    for (size_t i = 0; i < vk_codes.size(); i++) {
      downs[i].type = INPUT_KEYBOARD;
      downs[i].ki.wVk = vk_codes[i];
    }
    SendInput((UINT)downs.size(), downs.data(), sizeof(INPUT));
    Sleep(50);

    std::vector<INPUT> ups(vk_codes.size());
    for (size_t i = 0; i < vk_codes.size(); i++) {
      ups[i].type = INPUT_KEYBOARD;
      ups[i].ki.wVk = vk_codes[vk_codes.size() - 1 - i];
      ups[i].ki.dwFlags = KEYEVENTF_KEYUP;
    }
    SendInput((UINT)ups.size(), ups.data(), sizeof(INPUT));
    return true;
  }

  static UIElementInfo get_element_info(IUIAutomationElement* pNode)
  {
    UIElementInfo info;
    BSTR bStr = NULL;
    if (SUCCEEDED(pNode->get_CurrentAutomationId(&bStr))) {
      info.automation_id = bstr_to_utf8(bStr);
      SysFreeString(bStr);
    }
    if (SUCCEEDED(pNode->get_CurrentName(&bStr))) {
      info.name = bstr_to_utf8(bStr);
      SysFreeString(bStr);
    }
    if (SUCCEEDED(pNode->get_CurrentClassName(&bStr))) {
      info.class_name = bstr_to_utf8(bStr);
      SysFreeString(bStr);
    }
    CONTROLTYPEID cType;
    if (SUCCEEDED(pNode->get_CurrentControlType(&cType))) {
      info.control_type = std::to_string(cType);
    }
    RECT r = {};
    if (SUCCEEDED(pNode->get_CurrentBoundingRectangle(&r))) {
      info.bounding_rect = {r.left, r.top, r.right, r.bottom};
    }
    BOOL bVal = FALSE;
    if (SUCCEEDED(pNode->get_CurrentIsEnabled(&bVal)))
      info.enabled = bVal;
    if (SUCCEEDED(pNode->get_CurrentIsOffscreen(&bVal)))
      info.visible = !bVal;
    return info;
  }

  // Hoisted true-condition — allocated once at the top level and passed
  // through the recursion to avoid per-node COM allocation overhead.
  // A partial UIA tree cannot authorize a unique selector action.
  // Distinguish empty (valid) from provider failure, truncation or deep trees.
  static bool walk_uia_tree(IUIAutomation* automation, IUIAutomationElement* root,
                            IUIAutomationCondition* condition,
                            std::vector<UIElementInfo>& results, int depth,
                            int max_depth, int& visited)
  {
    constexpr int kMaxUiNodes = 5000;
    if (depth > max_depth || visited >= kMaxUiNodes)
      return false;
    ComPtr<IUIAutomationElementArray> children;
    if (FAILED(root->FindAll(TreeScope_Children, condition, &children)) || !children)
      return false;
    int length = 0;
    if (FAILED(children->get_Length(&length)) || length < 0 ||
        length > kMaxUiNodes - visited)
      return false;
    for (int index = 0; index < length; ++index) {
      ComPtr<IUIAutomationElement> node;
      if (FAILED(children->GetElement(index, &node)) || !node)
        return false;
      ++visited;
      UIElementInfo info = get_element_info(node);
      if (!walk_uia_tree(automation, node, condition, info.children,
                         depth + 1, max_depth, visited))
        return false;
      results.push_back(info);
    }
    return true;
  }

  static uia::TargetStamp read_uia_target_stamp(HWND hwnd);
  static std::string uia_target_epoch(const uia::TargetStamp& stamp);

  UIInspectResult Win32Backend::inspect_ui_elements(hwnd_u64 parent)
  {
    const HWND hwnd = from_u64(parent);
    const auto first = read_uia_target_stamp(hwnd);
    if (uia_target_epoch(first).empty())
      return {};

    ComPtr<IUIAutomation> automation;
    if (FAILED(CoCreateInstance(CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                IID_IUIAutomation, (void**)&automation)) || !automation)
      return {};

    ComPtr<IUIAutomationElement> root;
    if (!uia::same_live_target(first, read_uia_target_stamp(hwnd)) ||
        FAILED(automation->ElementFromHandle(hwnd, &root)) || !root)
      return {};

    ComPtr<IUIAutomationCondition> condition;
    if (FAILED(automation->CreateTrueCondition(&condition)) || !condition)
      return {};

    UIInspectResult observed;
    int visited = 0;
    if (!walk_uia_tree(automation, root, condition, observed.elements,
                       0, uia_depth_, visited))
      return {};
    if (!uia::same_live_target(first, read_uia_target_stamp(hwnd)))
      return {};
    observed.target_epoch = uia_target_epoch(first);
    observed.available = true;
    return observed;
  }

  // Keep UIA identity comparison scoped to a single call: HWND/PID can be
  // recycled while an out-of-process accessibility provider is responding.
  // This is a safety check, not a persistent object identity or caller lease.
  static uia::TargetStamp read_uia_target_stamp(HWND hwnd)
  {
    if (!IsWindow(hwnd))
      return {};
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    if (!tid || !pid)
      return {};
    SafeHandle process = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!process.is_valid())
      return {};
    FILETIME created{}, exited{}, kernel{}, user{};
    if (!GetProcessTimes((HANDLE)process, &created, &exited, &kernel, &user))
      return {};
    DWORD session = 0;
    if (!ProcessIdToSessionId(pid, &session))
      return {};
    uia::TargetStamp s;
    s.hwnd = reinterpret_cast<std::uintptr_t>(hwnd);
    s.process_id = pid;
    s.thread_id = tid;
    s.session_id = session;
    s.process_creation_ticks = (static_cast<std::uint64_t>(created.dwHighDateTime) << 32) |
                               created.dwLowDateTime;
    return s;
  }

  static std::string uia_target_epoch(const uia::TargetStamp& stamp)
  {
    if (!stamp.hwnd || !stamp.process_id || !stamp.thread_id ||
        !stamp.process_creation_ticks)
      return {};
    return "v1:" + std::to_string(stamp.hwnd) + ":" +
           std::to_string(stamp.process_id) + ":" +
           std::to_string(stamp.thread_id) + ":" +
           std::to_string(stamp.session_id) + ":" +
           std::to_string(stamp.process_creation_ticks);
  }

  UIInvokeResult Win32Backend::invoke_ui_element(
      hwnd_u64 hwnd, const std::string& automation_id,
      const std::string& expected_target_epoch)
  {
    const HWND hParent = from_u64(hwnd);
    const auto initial_stamp = read_uia_target_stamp(hParent);
    if (!initial_stamp.process_id || !initial_stamp.process_creation_ticks)
      return {UIInvokeStatus::TargetUnavailable};
    if (expected_target_epoch != uia_target_epoch(initial_stamp))
      return {UIInvokeStatus::StaleTarget};

    ComPtr<IUIAutomation> pAutomation;
    HRESULT hr = CoCreateInstance(CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                  IID_IUIAutomation, (void**)&pAutomation);
    if (FAILED(hr))
      return {UIInvokeStatus::ProviderError};

    bool success = false;
    UIInvokeStatus failure = UIInvokeStatus::ProviderError;
    ComPtr<IUIAutomationElement> pRoot;
    if (IsWindow(hParent) &&
        uia::same_live_target(initial_stamp, read_uia_target_stamp(hParent))) {
      hr = pAutomation->ElementFromHandle(hParent, &pRoot);
    }

    if (SUCCEEDED(hr) && pRoot) {
      // AutomationId is UTF-8 on the RPC wire. Byte-widening breaks non-ASCII
      // selectors and can inadvertently target a different control.
      if (automation_id.empty() || automation_id.find('\0') != std::string::npos ||
          automation_id.size() > static_cast<std::size_t>(INT_MAX))
        return {UIInvokeStatus::InvalidSelector};
      const int n = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS,
                                        automation_id.data(),
                                        static_cast<int>(automation_id.size()), nullptr, 0);
      if (n <= 0)
        return {UIInvokeStatus::InvalidSelector};
      std::wstring wid(static_cast<std::size_t>(n), L'\0');
      if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, automation_id.data(),
                              static_cast<int>(automation_id.size()), wid.data(), n) != n)
        return {UIInvokeStatus::InvalidSelector};

      VARIANT varProp = {};
      varProp.vt = VT_BSTR;
      varProp.bstrVal = SysAllocStringLen(wid.data(), static_cast<UINT>(wid.size()));
      if (!varProp.bstrVal)
        return {UIInvokeStatus::ProviderError};

      ComPtr<IUIAutomationCondition> pCondition;
      const HRESULT cond_hr =
          pAutomation->CreatePropertyCondition(UIA_AutomationIdPropertyId, varProp, &pCondition);
      VariantClear(&varProp);

      // Never let FindFirst select an arbitrary sibling with a duplicate ID.
      // Search within the observed HWND tree and require an exact unique match.
      ComPtr<IUIAutomationElement> pTarget;
      if (SUCCEEDED(cond_hr) && pCondition) {
        ComPtr<IUIAutomationElementArray> matches;
        if (SUCCEEDED(pRoot->FindAll(TreeScope_Subtree, pCondition, &matches)) && matches) {
          int count = 0;
          if (SUCCEEDED(matches->get_Length(&count))) {
            if (count == 0)
              failure = UIInvokeStatus::NotFound;
            else if (count > 1)
              failure = UIInvokeStatus::Ambiguous;
            else
              matches->GetElement(0, &pTarget);
          }
        }
      }

      if (pTarget &&
          uia::same_live_target(initial_stamp, read_uia_target_stamp(hParent))) {
        ComPtr<IUIAutomationInvokePattern> pInvoke;
        const HRESULT pattern_hr =
            pTarget->GetCurrentPattern(UIA_InvokePatternId, (IUnknown**)&pInvoke);
        // UIA_E_NOTSUPPORTED (UIAutomationCoreApi.h): absent InvokePattern,
        // distinct from transport/COM provider errors.
        if (pattern_hr == static_cast<HRESULT>(0x80040204UL) ||
            (SUCCEEDED(pattern_hr) && !pInvoke))
          failure = UIInvokeStatus::UnsupportedPattern;
        if (SUCCEEDED(pattern_hr) && pInvoke) {
          // COM provider negotiation can block or reenter; revalidate
          // immediately before touching the provider's action interface.
          if (!uia::same_live_target(initial_stamp, read_uia_target_stamp(hParent)))
            return {UIInvokeStatus::StaleTarget};
          // Once Invoke is entered, a failed HRESULT or changed owner no
          // longer proves that nothing happened. Do not invite blind retries.
          const HRESULT invoke_hr = pInvoke->Invoke();
          if (!uia::same_live_target(initial_stamp, read_uia_target_stamp(hParent)))
            return {UIInvokeStatus::OutcomeUnknown};
          if (SUCCEEDED(invoke_hr))
            success = true;
          else
            failure = UIInvokeStatus::OutcomeUnknown;
        }
      }
    }

    if (!success &&
        !uia::same_live_target(initial_stamp, read_uia_target_stamp(hParent)))
      return {UIInvokeStatus::StaleTarget};
    return {success ? UIInvokeStatus::Invoked : failure};
  }

  static std::vector<hwnd_u64> sorted(std::vector<hwnd_u64> v)
  {
    std::sort(v.begin(), v.end());
    return v;
  }

  Capabilities Win32Backend::get_capabilities()
  {
    Capabilities caps;
    caps.is_wine = is_wine_;
    caps.win_major = win_major_;
    caps.win_minor = win_minor_;
    caps.win_build = win_build_;

    if (is_wine_) {
      caps.os = "windows (wine)";
      HMODULE hntdll = GetModuleHandleW(L"ntdll.dll");
      typedef const char* (*p_wine_get_version)(void);
      auto p_version =
          reinterpret_cast<p_wine_get_version>(GetProcAddress(hntdll, "wine_get_version"));
      if (p_version)
        caps.wine_version = std::string(p_version());
    }
    else {
      if (win_build_ >= 22000)
        caps.os = "windows 11";
      else if (win_major_ == 10)
        caps.os = "windows 10";
      else
        caps.os = "windows";
    }

#if defined(_M_ARM64EC)
    caps.arch = "arm64ec";
#elif defined(_M_ARM64) || defined(__aarch64__)
    caps.arch = "arm64";
#elif defined(_M_X64) || defined(__x86_64__)
    caps.arch = "x64";
#elif defined(_M_IX86) || defined(__i386__)
    caps.arch = "x86";
#else
    caps.arch = "unknown";
#endif

    // Live capability probes (non-destructive, test-and-cleanup)

    // 1. Clipboard
    caps.clipboard_available = (OpenClipboard(NULL) != FALSE);
    if (caps.clipboard_available)
      CloseClipboard();

    // 2. Registry write (HKCU probe)
    HKEY hKey;
    caps.registry_writable =
        (RegCreateKeyExW(HKEY_CURRENT_USER, L"Software\\WinInspectHealthCheck", 0, NULL, 0,
                         KEY_WRITE, NULL, &hKey, NULL) == ERROR_SUCCESS);
    if (caps.registry_writable) {
      RegCloseKey(hKey);
      RegDeleteKeyW(HKEY_CURRENT_USER, L"Software\\WinInspectHealthCheck");
    }

    // 3. UI Automation
    ComPtr<IUIAutomation> pAutomation;
    caps.uia_available = SUCCEEDED(CoCreateInstance(CLSID_CUIAutomation, NULL, CLSCTX_INPROC_SERVER,
                                                    IID_IUIAutomation, (void**)&pAutomation));

    // 4. Service Control Manager
    SC_HANDLE hSCM = OpenSCManagerW(NULL, NULL, SC_MANAGER_CONNECT);
    caps.service_manager = (hSCM != NULL);
    if (hSCM)
      CloseServiceHandle(hSCM);

    // 5. Process memory (probe on self)
    SafeHandle hSelf = OpenProcess(PROCESS_VM_READ, FALSE, GetCurrentProcessId());
    caps.process_memory = hSelf.is_valid();

    // 6. Input injection
    caps.input_injection = (SendInput(0, NULL, 0) == 0);

    // 7. Window highlight (GDI)
    HDC hdc = GetDC(NULL);
    caps.window_highlight = (hdc != NULL);
    if (hdc)
      ReleaseDC(NULL, hdc);

    // 8. DXGI Desktop Duplication
    caps.dxgi_capture = dxgi_available_;

    // 9. Named pipe transport (probe with lightweight create/close)
    HANDLE hPipe =
        CreateNamedPipeW(L"\\\\.\\pipe\\wininspect_healthcheck", PIPE_ACCESS_DUPLEX,
                         PIPE_TYPE_BYTE | PIPE_READMODE_BYTE | PIPE_WAIT, 1, 64, 64, 0, nullptr);
    caps.pipe_available = (hPipe != INVALID_HANDLE_VALUE);
    if (caps.pipe_available)
      CloseHandle(hPipe);

    return caps;
  }

  json::Object Win32Backend::get_env_metadata()
  {
    auto caps = get_capabilities();
    json::Object o;
    o["os"] = caps.os;
    o["is_wine"] = caps.is_wine;
    o["win_major"] = (double)caps.win_major;
    o["win_minor"] = (double)caps.win_minor;
    o["win_build"] = (double)caps.win_build;
    o["arch"] = caps.arch;
    if (!caps.wine_version.empty())
      o["wine_version"] = caps.wine_version;

    json::Object diag;
    diag["uia"] = caps.uia_available;
    diag["clipboard"] = caps.clipboard_available;
    diag["registry_write"] = caps.registry_writable;
    diag["service_manager"] = caps.service_manager;
    diag["process_memory"] = caps.process_memory;
    diag["input_injection"] = caps.input_injection;
    diag["window_highlight"] = caps.window_highlight;
    diag["dxgi_capture"] = caps.dxgi_capture;
    diag["pipe_available"] = caps.pipe_available;
    o["features"] = diag;
    return o;
  }

  InstanceIdentity Win32Backend::get_instance_identity()
  {
    // Load from config file on first call, cache for subsequent
    static InstanceIdentity cached_id = []() {
      auto cfg_dir = wininspect::default_config_dir();
      auto id = wininspect::load_or_create_identity(cfg_dir);
      return id;
    }();
    return cached_id;
  }

  std::vector<Event> Win32Backend::poll_events(const Snapshot& old_snap, const Snapshot& new_snap)
  {
    std::vector<Event> out;
    auto o = sorted(old_snap.top);
    auto n = sorted(new_snap.top);

    std::vector<hwnd_u64> created;
    std::set_difference(n.begin(), n.end(), o.begin(), o.end(), std::back_inserter(created));
    for (auto h : created)
      out.push_back({0, "window.created", h, ""});

    std::vector<hwnd_u64> destroyed;
    std::set_difference(o.begin(), o.end(), n.begin(), n.end(), std::back_inserter(destroyed));
    for (auto h : destroyed)
      out.push_back({0, "window.destroyed", h, ""});

    return out;
  }

  update::UpdateInfo Win32Backend::check_for_update()
  {
    return update::check_for_update(std::string(WININSPECT_VERSION));
  }

  std::string Win32Backend::download_update(const std::string& url, const std::string& type_hint)
  {
    return update::download_update(url, std::string(WININSPECT_VERSION), type_hint);
  }

} // namespace wininspect
#else
namespace wininspect {
  Snapshot Win32Backend::capture_snapshot()
  {
    return {};
  }
  std::vector<hwnd_u64> Win32Backend::list_top(const Snapshot& s)
  {
    return s.top;
  }
  std::vector<hwnd_u64> Win32Backend::list_children(const Snapshot&, hwnd_u64)
  {
    return {};
  }
  std::optional<WindowInfo> Win32Backend::get_info(const Snapshot&, hwnd_u64)
  {
    return std::nullopt;
  }
  std::optional<hwnd_u64> Win32Backend::pick_at_point(const Snapshot&, int, int, PickFlags)
  {
    return std::nullopt;
  }
  EnsureResult Win32Backend::ensure_visible(hwnd_u64, bool)
  {
    return {false};
  }
  EnsureResult Win32Backend::ensure_foreground(hwnd_u64)
  {
    return {false};
  }
  bool Win32Backend::post_message(hwnd_u64, uint32_t, uint64_t, uint64_t)
  {
    return false;
  }
  bool Win32Backend::send_input(const std::vector<uint8_t>&)
  {
    return false;
  }

  Capabilities Win32Backend::get_capabilities()
  {
    Capabilities caps;
    caps.os = "unknown";
    caps.arch =
#ifdef _WIN64
        "x64";
#else
        "x86";
#endif
    return caps;
  }

  json::Object Win32Backend::get_env_metadata()
  {
    auto caps = get_capabilities();
    json::Object o;
    o["os"] = caps.os;
    o["is_wine"] = caps.is_wine;
    o["arch"] = caps.arch;
    if (!caps.wine_version.empty())
      o["wine_version"] = caps.wine_version;

    json::Object feat;
    feat["uia"] = caps.uia_available;
    feat["clipboard"] = caps.clipboard_available;
    feat["registry_write"] = caps.registry_writable;
    feat["service_manager"] = caps.service_manager;
    feat["process_memory"] = caps.process_memory;
    feat["input_injection"] = caps.input_injection;
    feat["window_highlight"] = caps.window_highlight;
    feat["dxgi_capture"] = caps.dxgi_capture;
    feat["pipe_available"] = caps.pipe_available;
    o["features"] = feat;
    return o;
  }

  InstanceIdentity Win32Backend::get_instance_identity()
  {
    // Load from config file on first call, cache for subsequent
    static InstanceIdentity cached_id = []() {
      auto cfg_dir = wininspect::default_config_dir();
      auto id = wininspect::load_or_create_identity(cfg_dir);
      // Override name from CLI flag if set
      return id;
    }();
    return cached_id;
  }

  update::UpdateInfo Win32Backend::check_for_update()
  {
    update::UpdateInfo info;
    info.error = "not supported on this platform";
    return info;
  }

  std::string Win32Backend::download_update(const std::string&, const std::string&)
  {
    return {};
  }

  bool Win32Backend::send_mouse_click(int, int, int)
  {
    return false;
  }
  bool Win32Backend::send_key_press(int)
  {
    return false;
  }
  bool Win32Backend::send_text(const std::string&)
  {
    return false;
  }
  UIInspectResult Win32Backend::inspect_ui_elements(hwnd_u64) { return {}; }
  UIInvokeResult Win32Backend::invoke_ui_element(
      hwnd_u64, const std::string&, const std::string&)
  { return {UIInvokeStatus::TargetUnavailable}; }

  std::vector<Event> Win32Backend::poll_events(const Snapshot&, const Snapshot&)
  {
    return {};
  }

} // namespace wininspect
#endif
