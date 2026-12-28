// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung
//
// WinInspect Native GUI — Win32/Wine compatible.
// Sidebar navigation with theme engine (Light/Dark/System).

#ifdef _WIN32
#ifndef UNICODE
#define UNICODE
#endif
#ifndef _UNICODE
#define _UNICODE
#endif
#include <windows.h>

// Enable Common Controls v6 via manifest dependency
#pragma comment(linker, \
  "/manifestdependency:\"type='win32' name='Microsoft.Windows.Common-Controls' " \
  "version='6.0.0.0' processorArchitecture='*' publicKeyToken='6595b64144ccf1df' language='*'\"")
#include <commctrl.h>
#include <memory>
#include <string>
#include <vector>
#include <future>
#include <chrono>
#include <algorithm>
#include <cstdio>
#include <cwchar>
#include <cmath>
#include <cstdint>
#include <limits>
#include <initializer_list>
#include <utility>

#include "viewmodel.hpp"
#include "../viewmodel/diagnostics.hpp"
#include "../viewmodel/bounded_search.hpp"
#include "../viewmodel/observer_cursor.hpp"
#include "../viewmodel/interaction_policy.hpp"
#include "../viewmodel/inspection_selection.hpp"
#include "../viewmodel/localized_text.hpp"
#include "wininspect/tinyjson.hpp"
#include "wininspect/types.hpp"
#include "theme.hpp"
#include "transport.hpp"

#pragma comment(lib, "comctl32.lib")

using namespace wininspect_gui;

// ── Tab definitions ─────────────────────────────────────────────────────

struct TabInfo {
  int id;
  const wchar_t* icon;
  const wchar_t* label;
};

static constexpr int TAB_FIRST = 1000;
enum TabId : int {
  TAB_DASHBOARD = TAB_FIRST,
  TAB_WINDOWS,
  TAB_CAPTURE,
  TAB_INPUT,
  TAB_SESSIONS,
  TAB_EVENTS,
  TAB_METRICS,
  TAB_PROCESSES,
  TAB_COUNT,
};

static const TabInfo g_tabs[TAB_COUNT - TAB_FIRST] = {
  {TAB_DASHBOARD, L"", L"Dashboard"},
  {TAB_WINDOWS,   L"", L"Inspect"},
  {TAB_CAPTURE,   L"", L"Capture"},
  {TAB_INPUT,     L"", L"Input"},
  {TAB_SESSIONS,  L"", L"Sessions"},
  {TAB_EVENTS,    L"", L"Events"},
  {TAB_METRICS,   L"", L"Metrics"},
  {TAB_PROCESSES, L"", L"Processes"},
};

static constexpr int SIDEBAR_W = 200;
static constexpr int SIDEBAR_BTN_H = 32;

// ── Control IDs ─────────────────────────────────────────────────────────

enum CtrlId : int {
  ID_REFRESH_BTN = 201,
  ID_HIGHLIGHT_BTN = 203,
  ID_KILL_BTN = 204,
  ID_START_DAEMON_BTN = 205,
  ID_STATUS = 202,
  ID_TREE = 101,
  ID_LIST = 102,
  ID_THEME_LIGHT = 901,
  ID_THEME_DARK = 902,
  ID_THEME_SYSTEM = 903,
  ID_CONNECT_BTN = 601,
  ID_SEARCH_EDIT = 602,
  ID_SEARCH_FOCUS = 603,
  ID_ACTIVITY_CLEAR = 604,
  ID_AUTO_REFRESH = 605,
  ID_DIAG_REFRESH = 606,
  ID_ACTIVITY_STREAM = 607,
  ID_ABOUT_CMD = 701,
  ID_KEYBOARD_HELP = 702,
  ID_LANGUAGE_EN = 711,
  ID_LANGUAGE_DE = 712,
  ID_LANGUAGE_TH = 713,
  ID_DLG_HOST = 801,
  ID_DLG_PORT = 802,
  ID_DLG_AUTH = 803,
  ID_DLG_CONNECT = 804,
};

// ── Layout ──────────────────────────────────────────────────────────────

struct Layout {
  int margin = 6;
  int button_w = 80;
  int button_h = 24;
  int toolbar_h = 36;
  int sidebar_w = SIDEBAR_W;
  int sidebar_btn_h = SIDEBAR_BTN_H;
  int split_w = 250;
  int min_w = 800;
  int min_h = 500;
  int col_prop = 150;
  int col_val = 300;

  void scale(int dpi) {
    // Always derive from immutable 96-DPI defaults, not prior pixel sizes.
    *this = Layout{};
    double f = dpi / 96.0;
    margin = int(margin * f);
    button_w = int(button_w * f);
    button_h = int(button_h * f);
    toolbar_h = int(toolbar_h * f);
    sidebar_w = int(sidebar_w * f);
    sidebar_btn_h = int(sidebar_btn_h * f);
    split_w = int(split_w * f);
    min_w = int(min_w * f);
    min_h = int(min_h * f);
    col_prop = int(col_prop * f);
    col_val = int(col_val * f);
  }
};

// ── Main Window ─────────────────────────────────────────────────────────

class WinInspectWindow {
public:
  bool init(HINSTANCE hInst) {
    hInst_ = hInst; layout_ = Layout{};
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{};
    const LCID uiLocale = MAKELCID(GetUserDefaultUILanguage(), SORT_DEFAULT);
    if (LCIDToLocaleName(uiLocale, locale, LOCALE_NAME_MAX_LENGTH, 0)) ui_language_ = language_for_locale(locale);

    WNDCLASSEXW wc = {sizeof(WNDCLASSEXW)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = hInst_;
    wc.hbrBackground = nullptr;
    wc.lpszClassName = L"WinInspectGUI";
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hIcon = LoadIcon(hInst_, MAKEINTRESOURCE(101));
    if (!RegisterClassExW(&wc)) return false;

    dpi_ = GetDpiForSystem(); layout_.scale(dpi_);

    hwnd_ = CreateWindowExW(0, wc.lpszClassName, L"WinInspect",
                            WS_OVERLAPPEDWINDOW, CW_USEDEFAULT, CW_USEDEFAULT,
                            layout_.min_w, layout_.min_h,
                            nullptr, nullptr, hInst_, this);
    if (!hwnd_) return false;

    // Theme and About menus
    hMenu_ = CreateMenu();
    HMENU viewMenu = CreatePopupMenu();
    hViewMenu_ = viewMenu;
    AppendMenuW(viewMenu, MF_STRING, ID_THEME_LIGHT, L"&Light");
    AppendMenuW(viewMenu, MF_STRING, ID_THEME_DARK, L"&Dark");
    AppendMenuW(viewMenu, MF_STRING, ID_THEME_SYSTEM, L"&System");
    AppendMenuW(hMenu_, MF_POPUP, (UINT_PTR)viewMenu, L"&View");
    HMENU helpMenu = CreatePopupMenu();
    hHelpMenu_ = helpMenu;
    AppendMenuW(helpMenu, MF_STRING, ID_KEYBOARD_HELP, L"&Keyboard help\tF1");
    AppendMenuW(helpMenu, MF_STRING, ID_ABOUT_CMD, L"&About WinInspect");
    AppendMenuW(hMenu_, MF_POPUP, (UINT_PTR)helpMenu, L"&Help");
    hLanguageMenu_ = CreatePopupMenu();
    AppendMenuW(hLanguageMenu_, MF_STRING, ID_LANGUAGE_EN, L"&English");
    AppendMenuW(hLanguageMenu_, MF_STRING, ID_LANGUAGE_DE, L"&Deutsch");
    AppendMenuW(hLanguageMenu_, MF_STRING, ID_LANGUAGE_TH, L"ไทย (&T)");
    AppendMenuW(hMenu_, MF_POPUP, reinterpret_cast<UINT_PTR>(hLanguageMenu_), L"Lan&guage");
    SetMenu(hwnd_, hMenu_);
    updateMenuLanguage();

    transport_ = std::make_unique<PipeTransport>();
    vm_ = std::make_unique<ViewModel>(transport_.get());
    active_tab_ = TAB_WINDOWS;
    if (!createControls()) { DestroyWindow(hwnd_); return false; }
    onSize();
    if (!SetTimer(hwnd_, IDT_REFRESH, 5000, nullptr) ||
        !SetTimer(hwnd_, IDT_COMPLETION, 50, nullptr)) { DestroyWindow(hwnd_); return false; }
    refresh();
    return true;
  }

  ~WinInspectWindow() { stopObserver(); if (hAccel_) DestroyAcceleratorTable(hAccel_); if (hFont_) DeleteObject(hFont_); }
  bool translate_accel(MSG* msg) {
    if (msg->message == WM_KEYDOWN && GetActiveWindow() == hwnd_) {
      const bool reverse = (GetKeyState(VK_SHIFT) & 0x8000) != 0;
      const bool control = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
      const bool alt = (GetKeyState(VK_MENU) & 0x8000) != 0;
      if (!alt && msg->wParam == VK_F6 && !control) {
        cyclePane(reverse);
        return true;
      }
      if (!alt && control && msg->wParam == VK_TAB) {
        cycleWorkspace(reverse);
        return true;
      }
    }
    if (hAccel_ && TranslateAcceleratorW(hwnd_, hAccel_, msg)) return true;
    return IsDialogMessageW(hwnd_, msg) != 0;
  }

  void show(int nCmdShow) {
    // Create accelerator table for keyboard shortcuts
    ACCEL accels[] = {
      {FVIRTKEY, VK_F5,     ID_REFRESH_BTN},       // F5 = Refresh
      {FVIRTKEY | FCONTROL, 'F', ID_SEARCH_FOCUS}, // Ctrl+F = Find
      {FVIRTKEY, VK_F1,     ID_KEYBOARD_HELP},      // F1 = task/keyboard help
      {FVIRTKEY | FCONTROL, 'R', ID_REFRESH_BTN},   // Ctrl+R = Refresh
    };
    hAccel_ = CreateAcceleratorTableW(accels, sizeof(accels) / sizeof(ACCEL));
    ShowWindow(hwnd_, nCmdShow); UpdateWindow(hwnd_);
    SetFocus(hConnectBtn_);
  }

private:
  HACCEL hAccel_ = nullptr;
  static constexpr int IDT_REFRESH = 1;
  static constexpr int IDT_COMPLETION = 2;
  static constexpr int IDT_SEARCH = 3;
  static constexpr size_t max_rendered_rows = 2000;

  Layout layout_;
  int dpi_ = 96;
  ThemeManager theme_;
  HMENU hMenu_ = nullptr;
  HMENU hViewMenu_ = nullptr;
  HMENU hHelpMenu_ = nullptr;
  HMENU hLanguageMenu_ = nullptr;
  UiLanguage ui_language_ = UiLanguage::English;
  std::vector<std::pair<HWND, std::wstring>> ui_captions_;
  HFONT hFont_ = nullptr;
  int active_tab_ = TAB_WINDOWS;
  HWND hwnd_ = nullptr;

  // Sidebar + panels
  HWND hSidebar_ = nullptr;
  HWND hPanels_[TAB_COUNT - TAB_FIRST] = {};

  // Windows tab controls
  HWND hTree_ = nullptr;
  HWND hList_ = nullptr;
  HWND hRefreshBtn_ = nullptr;
  HWND hHighlightBtn_ = nullptr;
  HWND hStatus_ = nullptr;
  HWND hStatusLabel_ = nullptr;
  HWND hTreeLabel_ = nullptr;
  HWND hPropertiesLabel_ = nullptr;
  HWND hProcessLabel_ = nullptr;
  HWND hActivityListLabel_ = nullptr;
  HWND hDiagnosticsListLabel_ = nullptr;
  std::wstring status_text_;

  // Dashboard tab controls
  HWND hStatCards_[4] = {};
  HWND hEventsList_ = nullptr;

  // Capture tab controls
  HWND hCapturePreview_ = nullptr;
  HWND hCaptureBtn_ = nullptr;
  HWND hCaptureRegionBtn_ = nullptr;
  HWND hCaptureWindowBtn_ = nullptr;
  HWND hCaptureStrategy_ = nullptr;
  HWND hCaptureFormat_ = nullptr;

  // Input tab controls
  HWND hMouseBtns_[9] = {};
  HWND hLeftClickBtn_ = nullptr;
  HWND hRightClickBtn_ = nullptr;
  HWND hInputText_ = nullptr;
  HWND hTextSendBtn_ = nullptr;
  HWND hInputHotkey_ = nullptr;
  HWND hHotkeySendBtn_ = nullptr;
  HWND hInputStatus_ = nullptr;

  // Toolbar controls
  HWND hConnectBtn_ = nullptr;
  HWND hSearchEdit_ = nullptr;
  HWND hSearchLabel_ = nullptr;
  HWND hProcessStatus_ = nullptr;
  HWND hActivityHeader_ = nullptr;
  HWND hActivityClear_ = nullptr;
  HWND hActivityToggle_ = nullptr;
  HWND hActivityState_ = nullptr;
  bool event_enabled_ = false;
  bool event_requires_refresh_ = false;
  std::uint64_t event_generation_ = 0, next_event_poll_ = 0;
  ObserverCursor event_cursor_;
  HWND hDiagnosticsHeader_ = nullptr;
  HWND hDiagnosticsRefresh_ = nullptr;
  std::wstring daemon_diag_status_ = L"Not requested";
  DiagnosticRows daemon_diag_rows_;
  std::vector<std::wstring> diagnostic_keys_;
  HWND hThemeLabel_ = nullptr;
  HWND hThemeButtons_[3] = {};
  HWND hAutoRefresh_ = nullptr;
  HWND hSettingsNote_ = nullptr;
  bool auto_refresh_ = false;
  std::uint64_t refresh_attempts_ = 0, refresh_successes_ = 0;
  std::uint64_t refresh_started_ = 0, refresh_elapsed_ = 0;
  bool refresh_measured_ = false;
  size_t observed_processes_ = 0;
  bool process_observation_ok_ = false;
  std::vector<Node> displayed_tree_;
  HWND hDaemonIndicator_ = nullptr;
  HWND hStartDaemonBtn_ = nullptr;

  // Sessions/Events/Metrics/Processes controls
  HWND hSessList_ = nullptr;
  HWND hSessStatus_ = nullptr;
  HWND hEventLogList_ = nullptr;
  HWND hMetricCards_[4] = {};
  HWND hMetricsList_ = nullptr;
  HWND hProcList_ = nullptr;
  HWND hProcKillBtn_ = nullptr;
  HINSTANCE hInst_ = nullptr;
  bool rebuilding_ = false;
  bool search_pending_ = false;
  bool search_partial_ = false;
  bool closing_ = false;
  bool observation_current_ = false;
  ObservationFailure last_observation_failure_ = ObservationFailure::None;
  bool refresh_pending_ = false;
  InspectionSelection inspection_;
  struct ProcessRow { std::wstring pid, name; };
  enum class ObservationKind { Refresh, Detail, Diagnostics, Events };
  struct Observation {
    ObservationKind kind = ObservationKind::Refresh;
    ObservationFailure failure = ObservationFailure::Unexpected;
    bool event_open = false;
    std::uint64_t event_generation = 0;
    ObserverCursor event_cursor;
    std::vector<ObservedEvent> events;
    DiagnosticRows diagnostic_rows;
    bool ok = false;
    bool processes_ok = false;
    std::uint64_t generation = 0;
    std::vector<Node> tree;
    std::vector<Property> properties;
    std::vector<ProcessRow> processes;
  };
  std::future<Observation> work_;
  // The UI thread owns identity even if the future throws before returning.
  ObservationKind work_kind_ = ObservationKind::Refresh;
  std::uint64_t work_selection_generation_ = 0, work_event_generation_ = 0;
  std::unique_ptr<ViewModel> vm_;
  std::unique_ptr<PipeTransport> transport_;
  std::vector<std::string> hwnd_storage_;

  // ── Window procedure ──────────────────────────────────────────────────

  static LRESULT CALLBACK wndProc(HWND hwnd, UINT uMsg, WPARAM wParam, LPARAM lParam) {
    WinInspectWindow* self = nullptr;
    if (uMsg == WM_NCCREATE) {
      self = (WinInspectWindow*)((CREATESTRUCT*)lParam)->lpCreateParams;
      SetWindowLongPtr(hwnd, GWLP_USERDATA, (LONG_PTR)self);
    } else
      self = (WinInspectWindow*)GetWindowLongPtr(hwnd, GWLP_USERDATA);
    if (!self) return DefWindowProcW(hwnd, uMsg, wParam, lParam);
    switch (uMsg) {
      case WM_SIZE:        self->onSize(); return 0;
      case WM_GETMINMAXINFO: self->onMinMaxInfo((MINMAXINFO*)lParam); return 0;
      case WM_CTLCOLORBTN: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX:
      case WM_CTLCOLOREDIT: case WM_CTLCOLORSCROLLBAR:
        return self->onCtlColor(uMsg, wParam, lParam);
      case WM_COMMAND:     self->onCommand(LOWORD(wParam), HIWORD(wParam)); return 0;
      case WM_TIMER:       self->onTimer(wParam); return 0;
      case WM_NOTIFY:      return self->onNotify(lParam);
      case WM_DPICHANGED:  self->onDpiChanged(wParam, lParam); return 0;
      case WM_SETTINGCHANGE:
        // Contrast can change independently of the immersive theme string.
        self->onThemeChanged();
        return 0;
      case WM_SYSCOLORCHANGE:
      case WM_THEMECHANGED:
        self->onThemeChanged();
        return 0;
      case WM_ERASEBKGND: {
        RECT bounds{};
        GetClientRect(hwnd, &bounds);
        const auto brush = self->theme_.background_brush();
        if (brush) {
          FillRect(reinterpret_cast<HDC>(wParam), &bounds, brush);
          return 1;
        }
        break;
      }
      case WM_DRAWITEM:    self->onDrawItem((LPDRAWITEMSTRUCT)lParam); return TRUE;
      case WM_DESTROY:
        KillTimer(hwnd, IDT_REFRESH); KillTimer(hwnd, IDT_COMPLETION); KillTimer(hwnd, IDT_SEARCH);
        self->stopObserver();
        PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(hwnd, uMsg, wParam, lParam);
  }

  LRESULT onCtlColor(UINT message, WPARAM wParam, LPARAM lParam) {
    HDC hdc = (HDC)wParam; HWND hc = (HWND)lParam;
    if (message == WM_CTLCOLORBTN) {
      // Common Controls own their button rendering. Use a matching system
      // text/background pair rather than light custom text on a native light
      // button when the surrounding observation surface is dark.
      SetTextColor(hdc, GetSysColor(COLOR_BTNTEXT));
      SetBkColor(hdc, GetSysColor(COLOR_BTNFACE));
      return reinterpret_cast<LRESULT>(GetSysColorBrush(COLOR_BTNFACE));
    }
    SetBkMode(hdc, TRANSPARENT);
    auto& c = theme_.colors();

    // System contrast themes and native selection colors take precedence.
    // Text conveys status, independent of color and transport availability.
    SetTextColor(hdc, c.text);
    if (hc == hDaemonIndicator_ || hc == hSidebar_ || hc == hSearchLabel_) {
      SetBkColor(hdc, c.background);
      return reinterpret_cast<LRESULT>(theme_.background_brush());
    }
    SetBkColor(hdc, c.surface);
    if (hc == hSearchEdit_ || hc == hStatus_) SetBkMode(hdc, OPAQUE);
    return reinterpret_cast<LRESULT>(theme_.surface_brush());
  }

  void checkThemeMenuItem() {
    auto m = theme_.mode();
    CheckMenuItem(hMenu_, ID_THEME_LIGHT, MF_BYCOMMAND | (m == ThemeMode::Light ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu_, ID_THEME_DARK, MF_BYCOMMAND | (m == ThemeMode::Dark ? MF_CHECKED : MF_UNCHECKED));
    CheckMenuItem(hMenu_, ID_THEME_SYSTEM, MF_BYCOMMAND | (m == ThemeMode::System ? MF_CHECKED : MF_UNCHECKED));
  }

  void onThemeChanged() {
    if (!hTree_ || !hMenu_) return; // Notifications can arrive during creation.
    theme_.on_system_theme_changed();
    applyTheme();
  }

  // Use the user's system message font, including its configured family and
  // metrics. Do not silently replace a preferred accessible font with Segoe UI.
  static HFONT create_ui_font(int dpi) {
    NONCLIENTMETRICSW metrics{};
    metrics.cbSize = sizeof(metrics);
    using SpiForDpi = BOOL(WINAPI*)(UINT, UINT, PVOID, UINT, UINT);
    const auto user32 = GetModuleHandleW(L"user32.dll");
    const auto forDpi = user32 ? reinterpret_cast<SpiForDpi>(
        GetProcAddress(user32, "SystemParametersInfoForDpi")) : nullptr;
    bool received = forDpi && forDpi(SPI_GETNONCLIENTMETRICS, sizeof(metrics),
                                   &metrics, 0, static_cast<UINT>(dpi));
    if (!received) {
      received = SystemParametersInfoW(SPI_GETNONCLIENTMETRICS, sizeof(metrics), &metrics, 0) != FALSE;
      if (received) {
        const auto systemDpi = GetDpiForSystem();
        metrics.lfMessageFont.lfHeight = MulDiv(metrics.lfMessageFont.lfHeight, dpi,
                                               systemDpi ? static_cast<int>(systemDpi) : 96);
      }
    }
    if (received) {
      if (const auto font = CreateFontIndirectW(&metrics.lfMessageFont)) return font;
    }
    return CreateFontW(-MulDiv(9, dpi, 72), 0, 0, 0, FW_NORMAL, FALSE, FALSE, FALSE,
                       DEFAULT_CHARSET, OUT_DEFAULT_PRECIS, CLIP_DEFAULT_PRECIS,
                       DEFAULT_QUALITY, DEFAULT_PITCH, L"MS Shell Dlg 2");
  }

  int measureText(std::wstring text) const {
    text.erase(std::remove(text.begin(), text.end(), L'&'), text.end());
    const HDC dc = GetDC(hwnd_);
    if (!dc) return 0;
    const auto previous = hFont_ ? SelectObject(dc, hFont_) : nullptr;
    SIZE size{};
    GetTextExtentPoint32W(dc, text.c_str(), static_cast<int>(text.size()), &size);
    if (previous) SelectObject(dc, previous);
    ReleaseDC(hwnd_, dc);
    return size.cx;
  }

  int measureLabel(const wchar_t* label) const {
    return measureText(std::wstring(tr(label)));
  }

  int measureControlCaption(HWND control) const {
    const int length = control ? GetWindowTextLengthW(control) : 0;
    if (length <= 0) return 0;
    std::wstring text(static_cast<std::size_t>(length) + 1, L'\0');
    const int copied = GetWindowTextW(control, text.data(), length + 1);
    text.resize(copied > 0 ? static_cast<std::size_t>(copied) : 0);
    return measureText(std::move(text));
  }

  static BOOL CALLBACK applyChildFont(HWND child, LPARAM font) {
    SendMessageW(child, WM_SETFONT, static_cast<WPARAM>(font), TRUE);
    return TRUE;
  }

  void applyTheme() {
    theme_.create_brushes();
    // Install the new font before deleting the old one held by child HWNDs.
    const auto next = create_ui_font(dpi_);
    if (next) {
      const auto previous = hFont_;
      hFont_ = next;
      EnumChildWindows(hwnd_, applyChildFont, reinterpret_cast<LPARAM>(hFont_));
      if (previous) DeleteObject(previous);
    }
    layout_.scale(dpi_);
    if (const HDC dc = GetDC(hwnd_)) {
      const auto previous = hFont_ ? SelectObject(dc, hFont_) : nullptr;
      TEXTMETRICW metrics{};
      if (GetTextMetricsW(dc, &metrics)) {
        layout_.button_h = (std::max)(layout_.button_h,
            static_cast<int>(metrics.tmHeight + metrics.tmExternalLeading) + 2 * layout_.margin);
        layout_.toolbar_h = layout_.button_h + 2 * layout_.margin;
        layout_.sidebar_btn_h = (std::max)(layout_.sidebar_btn_h, layout_.button_h + layout_.margin);
      }
      if (previous) SelectObject(dc, previous);
      ReleaseDC(hwnd_, dc);
    }
    const auto& colors = theme_.colors();
    if (hTree_) {
      TreeView_SetBkColor(hTree_, colors.surface);
      TreeView_SetTextColor(hTree_, colors.text);
    }
    for (HWND list : {hList_, hProcList_, hEventsList_, hSessList_, hMetricsList_, hEventLogList_}) {
      if (!list) continue;
      ListView_SetBkColor(list, colors.surface);
      ListView_SetTextBkColor(list, colors.surface);
      ListView_SetTextColor(list, colors.text);
    }
    RedrawWindow(hwnd_, nullptr, nullptr, RDW_INVALIDATE | RDW_ERASE | RDW_ALLCHILDREN);
    checkThemeMenuItem();
    updateSettings();
    updateDiagnostics();
    onSize();
  }

  // ── Owner-draw sidebar buttons ────────────────────────────────────────

  void onDrawItem(LPDRAWITEMSTRUCT dis) {
    if (dis->CtlType != ODT_BUTTON) return;
    auto& c = theme_.colors();
    bool pressed = (dis->itemState & ODS_SELECTED) != 0;
    int tabId = (int)dis->CtlID;

    // Background: active tab gets highlight color, others get surface
    COLORREF bg = (tabId == active_tab_) ? c.highlight : c.surface;
    if (pressed) bg = c.accentHover;

    HBRUSH brush = CreateSolidBrush(bg);
    FillRect(dis->hDC, &dis->rcItem, brush);
    DeleteObject(brush);

    // Active tab: blue left border
    if (tabId == active_tab_) {
      RECT br = dis->rcItem;
      br.right = br.left + 3;
      HBRUSH ab = CreateSolidBrush(c.accent);
      FillRect(dis->hDC, &br, ab);
      DeleteObject(ab);
    }

    // All owner-draw buttons must display their actual native label.
    wchar_t label[256]{};
    GetWindowTextW(dis->hwndItem, label, 256);
    SetBkMode(dis->hDC, TRANSPARENT);
    const bool selected = tabId == active_tab_ || pressed;
    const COLORREF text = theme_.high_contrast() && selected
        ? GetSysColor(COLOR_HIGHLIGHTTEXT) : c.text;
    SetTextColor(dis->hDC, (dis->itemState & ODS_DISABLED) ? GetSysColor(COLOR_GRAYTEXT) : text);
    RECT tr = dis->rcItem;
    tr.left += MulDiv(8, dpi_, 96);
    DrawTextW(dis->hDC, label, -1, &tr, DT_LEFT | DT_VCENTER | DT_SINGLELINE | DT_END_ELLIPSIS);
    if (dis->itemState & ODS_FOCUS) {
      RECT focus = dis->rcItem;
      InflateRect(&focus, -2, -2);
      DrawFocusRect(dis->hDC, &focus);
    }
  }

  // ── Commands ──────────────────────────────────────────────────────────

  void onCommand(int id, int notification) {
    if (id == ID_SEARCH_EDIT) {
      if (notification == EN_CHANGE && observation_current_ && !rebuilding_) {
        inspection_.invalidate();
        ListView_DeleteAllItems(hList_);
        if (GetFocus() == hTree_) SetFocus(hSearchEdit_);
        EnableWindow(hTree_, FALSE);
        search_pending_ = true;
        setStatus(L"Searching current snapshot...");
        KillTimer(hwnd_, IDT_SEARCH);
        if (!SetTimer(hwnd_, IDT_SEARCH, 150, nullptr)) {
          search_pending_ = false;
          renderTree();
          EnableWindow(hTree_, observation_current_ ? TRUE : FALSE);
        }
      }
      return;
    }
    if (id == ID_SEARCH_FOCUS) { switchTab(TAB_WINDOWS); SetFocus(hSearchEdit_); return; }
    if (notification != BN_CLICKED && notification != 1) return;
    if (id >= TAB_FIRST && id < TAB_FIRST + (TAB_COUNT - TAB_FIRST)) {
      switchTab(id);
      return;
    }
    // Handle mouse direction buttons (401-409)
    if (id >= 401 && id <= 409) { onMouseDir(id); return; }
    switch (id) {
      case ID_REFRESH_BTN: refresh(); return;
      case ID_HIGHLIGHT_BTN: onHighlight(); return;
      case ID_KILL_BTN: onKillProcess(); return;
      case ID_START_DAEMON_BTN: onStartDaemon(); return;
      case ID_CONNECT_BTN: onConnect(); return;
      case ID_ABOUT_CMD: onAbout(); return;
      case ID_KEYBOARD_HELP: onKeyboardHelp(); return;
      case ID_LANGUAGE_EN: changeLanguage(UiLanguage::English); return;
      case ID_LANGUAGE_DE: changeLanguage(UiLanguage::German); return;
      case ID_LANGUAGE_TH: changeLanguage(UiLanguage::Thai); return;
      case ID_DIAG_REFRESH: requestDiagnostics(); return;
      case ID_ACTIVITY_STREAM: toggleEventStream(); return;
      case ID_ACTIVITY_CLEAR:
        if (hEventLogList_) ListView_DeleteAllItems(hEventLogList_);
        return;
      case ID_AUTO_REFRESH:
        auto_refresh_ = SendMessageW(hAutoRefresh_, BM_GETCHECK, 0, 0) == BST_CHECKED;
        updateSettings(); updateDiagnostics();
        return;
      case 301: case 302: case 303: onCapture(id); return;
      case 410: onMouseClick(L"left"); return;
      case 411: onMouseClick(L"right"); return;
      case 420: onSendText(); return;
      case 430: onSendHotkey(); return;
      case ID_THEME_LIGHT: theme_.set_mode(ThemeMode::Light); applyTheme(); return;
      case ID_THEME_DARK:  theme_.set_mode(ThemeMode::Dark); applyTheme(); return;
      case ID_THEME_SYSTEM: theme_.set_mode(ThemeMode::System); applyTheme(); return;
    }
  }

  void switchTab(int tabId) {
    if (tabId != TAB_WINDOWS && tabId != TAB_PROCESSES && tabId != TAB_EVENTS &&
        tabId != TAB_METRICS && tabId != TAB_DASHBOARD) return;
    if (tabId != TAB_EVENTS && event_enabled_) stopEvents(L"Stopped when leaving Activity; start a new observation when ready");
    const HWND focused = GetFocus();
    const HWND oldPanel = hPanels_[active_tab_ - TAB_FIRST];
    const bool focusWillBeHidden = focused && tabId != active_tab_ &&
        ((oldPanel && (focused == oldPanel || IsChild(oldPanel, focused))) ||
         (focused == hSearchEdit_ && tabId != TAB_WINDOWS));
    active_tab_ = tabId;
    EnableWindow(hSearchEdit_, tabId == TAB_WINDOWS);
    for (const int id : {TAB_WINDOWS, TAB_PROCESSES, TAB_EVENTS, TAB_METRICS, TAB_DASHBOARD}) {
      HWND button = GetDlgItem(hwnd_, id);
      if (button) {
        SendMessageW(button, BM_SETCHECK, id == tabId ? BST_CHECKED : BST_UNCHECKED, 0);
        auto style = GetWindowLongPtrW(button, GWL_STYLE);
        SetWindowLongPtrW(button, GWL_STYLE, id == tabId ? style | WS_TABSTOP : style & ~WS_TABSTOP);
      }
    }
    for (int i = 0; i < (TAB_COUNT - TAB_FIRST); i++)
      if (hPanels_[i])
        ShowWindow(hPanels_[i], (TAB_FIRST + i) == tabId ? SW_SHOW : SW_HIDE);
    InvalidateRect(hSidebar_, nullptr, TRUE);
    if (tabId == TAB_METRICS) updateDiagnostics();
    if (tabId == TAB_DASHBOARD) updateSettings();
    if (focusWillBeHidden) focusWorkspace();
    if (tabId == TAB_WINDOWS) requestPendingDetails();
  }

  static constexpr int workspaceOrder_[workspace_count] = {
    TAB_WINDOWS, TAB_PROCESSES, TAB_EVENTS, TAB_METRICS, TAB_DASHBOARD
  };

  HWND primaryWorkspaceControl() const {
    switch (active_tab_) {
      case TAB_WINDOWS: return hTree_ && IsWindowEnabled(hTree_) ? hTree_ : hRefreshBtn_;
      case TAB_PROCESSES: return hProcList_;
      case TAB_EVENTS: return hEventLogList_;
      case TAB_METRICS: return hMetricsList_;
      case TAB_DASHBOARD:
        for (HWND button : hThemeButtons_)
          if (button && SendMessageW(button, BM_GETCHECK, 0, 0) == BST_CHECKED) return button;
        return hThemeButtons_[0];
      default: return hConnectBtn_;
    }
  }

  void focusWorkspace() {
    const auto control = primaryWorkspaceControl();
    if (control && IsWindowVisible(control) && IsWindowEnabled(control)) SetFocus(control);
  }

  void cycleWorkspace(bool reverse) {
    std::size_t current = workspace_count;
    for (std::size_t i = 0; i < workspace_count; ++i)
      if (workspaceOrder_[i] == active_tab_) current = i;
    switchTab(workspaceOrder_[cycle_index(current, workspace_count, reverse)]);
    focusWorkspace();
  }

  void cyclePane(bool reverse) {
    const auto focused = GetFocus();
    std::size_t current = 0;
    const auto panel = hPanels_[active_tab_ - TAB_FIRST];
    if (focused == hStatus_) current = 3;
    else if (panel && (focused == panel || IsChild(panel, focused))) current = 2;
    else for (const int id : workspaceOrder_)
      if (focused == GetDlgItem(hwnd_, id)) current = 1;
    switch (cycle_index(current, focus_area_count, reverse)) {
      case 0: SetFocus(hConnectBtn_); break;
      case 1: SetFocus(GetDlgItem(hwnd_, active_tab_)); break;
      case 2: focusWorkspace(); break;
      case 3: SetFocus(hStatus_); break;
    }
  }

  void onKeyboardHelp() {
    MessageBoxW(hwnd_, keyboard_help(ui_language_), tr(L"WinInspect keyboard help"),
                MB_OK | MB_ICONINFORMATION);
  }

  void onMouseDir(int id) {
    const wchar_t* dirs[] = {L"up-left",L"up",L"up-right",L"left",L"center",L"right",L"down-left",L"down",L"down-right"};
    int idx = id - 401;
    if (idx >= 0 && idx < 9) onInputAction(std::wstring(L"Mouse: ") + dirs[idx]);
  }

  void onMouseClick(const wchar_t* btn) {
    onInputAction(std::wstring(L"Mouse click: ") + btn);
  }

  void onSendText() {
    wchar_t buf[256] = {}; GetWindowTextW(hInputText_, buf, 256);
    onInputAction(std::wstring(L"Text: ") + buf);
  }

  void onSendHotkey() {
    wchar_t buf[256] = {}; GetWindowTextW(hInputHotkey_, buf, 256);
    onInputAction(std::wstring(L"Hotkey: ") + buf);
  }

  void onInputAction(const std::wstring& msg) {
    setUiText(hInputStatus_, msg.c_str());
    setStatus(msg);
  }

  void onConnect() {
    refresh(); // Current GUI supports the local named pipe only.
  }

  void onAbout() {
    std::wstring theme = theme_.mode() == ThemeMode::Light ? L"Light" :
                         theme_.mode() == ThemeMode::Dark ? L"Dark" : L"System";
    std::string ver{wininspect::WININSPECT_VERSION.data(), wininspect::WININSPECT_VERSION.size()};
    std::wstring wver(ver.begin(), ver.end());
    std::wstring msg =
        L"WinInspect " + wver + L"\n"
        L"Window inspection for Windows and Wine\n"
        L"\n"
        L"• Theme: " + theme + L"\n"
        L"• Runtime: " +
        runtimeLabel() +
        L"\n"
        L"• License: PolyForm Noncommercial 1.0.0\n"
        L"  Free for open-source and non-commercial use.\n"
        L"  Commercial licenses available on request.\n"
        L"  Contact: mark.e.deyoung+wininspect-license@gmail.com\n"
        L"\n"
        L"“Strix the Window Owl” inspects Windows\n"
        L"and Wine desktops on your behalf.\n"
        L"\n"
        L"Support the project:\n"
        L"  GitHub Sponsors: github.com/sponsors/mark-e-deyoung\n"
        L"  Ko-fi: ko-fi.com/peaceactivist\n"
        L"\n"
        L"Copyright © 2026 Mark E. DeYoung";
    MessageBoxW(hwnd_, msg.c_str(), L"About WinInspect", MB_OK | MB_ICONINFORMATION);
  }

  void onCapture(int id) {
    const wchar_t* mode = id == 301 ? L"Full Screen" : (id == 302 ? L"Region" : L"Window");
    int sel = (int)SendMessageW(hCaptureStrategy_, CB_GETCURSEL, 0, 0);
    wchar_t strategy[32] = {}; SendMessageW(hCaptureStrategy_, CB_GETLBTEXT, sel, (LPARAM)strategy);
    setStatus((std::wstring(L"Capture: ") + mode + L" via " + strategy).c_str());
  }

  void onTimer(WPARAM id) {
    if (id == IDT_COMPLETION) {
      completeObservation();
      if (!closing_ && event_enabled_ && active_tab_ == TAB_EVENTS && !work_.valid() &&
          GetTickCount64() >= next_event_poll_) requestEvents();
    }
    else if (id == IDT_SEARCH) {
      KillTimer(hwnd_, IDT_SEARCH);
      search_pending_ = false;
      if (observation_current_ && !closing_) { renderTree(); EnableWindow(hTree_, TRUE); }
    }
    // Do not replace a selected target or its properties under the operator.
    else if (id == IDT_REFRESH) {
      const auto focused = GetFocus();
      const auto panel = hPanels_[active_tab_ - TAB_FIRST];
      const bool reading = focused == hSearchEdit_ || focused == hStatus_ ||
          (panel && (focused == panel || IsChild(panel, focused)));
      const bool processSelected = hProcList_ &&
          ListView_GetNextItem(hProcList_, -1, LVNI_SELECTED) >= 0;
      if (may_refresh_automatically({auto_refresh_, closing_, work_.valid(), search_pending_,
          inspection_.selected() || processSelected,
          active_tab_ == TAB_WINDOWS || active_tab_ == TAB_PROCESSES,
          GetForegroundWindow() == hwnd_, reading})) refresh();
    }
  }

  // ── Controls ──────────────────────────────────────────────────────────

  // A STATIC container receives its children's notifications; forward only
  // the relevant native messages to the owning top-level window.
  static LRESULT CALLBACK panelProc(HWND panel, UINT message, WPARAM wp, LPARAM lp,
                                    UINT_PTR id, DWORD_PTR root) {
    switch (message) {
      case WM_COMMAND: case WM_NOTIFY: case WM_DRAWITEM:
      case WM_CTLCOLORBTN: case WM_CTLCOLORSTATIC: case WM_CTLCOLORLISTBOX:
      case WM_CTLCOLOREDIT: case WM_CTLCOLORSCROLLBAR:
        return SendMessageW(reinterpret_cast<HWND>(root), message, wp, lp);
      case WM_NCDESTROY:
        RemoveWindowSubclass(panel, panelProc, id);
        break;
    }
    return DefSubclassProc(panel, message, wp, lp);
  }

  const wchar_t* tr(const wchar_t* text) const {
    return localized_text(text, ui_language_).data();
  }

  void setUiText(HWND control, const wchar_t* text) {
    if (!control) return;
    auto item = std::find_if(ui_captions_.begin(), ui_captions_.end(),
        [control](const auto& caption) { return caption.first == control; });
    if (item == ui_captions_.end()) ui_captions_.push_back({control, text});
    else {
      if (item->second == text) return;
      item->second = text;
    }
    SetWindowTextW(control, tr(text));
  }

  HWND createControl(DWORD exStyle, LPCWSTR cls, LPCWSTR caption, DWORD style,
                     int x, int y, int width, int height, HWND parent, HMENU id,
                     HINSTANCE instance, LPVOID data) {
    const auto control = CreateWindowExW(exStyle, cls, tr(caption), style,
        x, y, width, height, parent, id, instance, data);
    if (control && caption && *caption) ui_captions_.push_back({control, caption});
    return control;
  }

  void updateMenuLanguage() {
    if (!hMenu_ || !hViewMenu_ || !hHelpMenu_) return;
    ModifyMenuW(hMenu_, 0, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(hViewMenu_), tr(L"&View"));
    ModifyMenuW(hMenu_, 1, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(hHelpMenu_), tr(L"&Help"));
    if (hLanguageMenu_)
      ModifyMenuW(hMenu_, 2, MF_BYPOSITION | MF_POPUP, reinterpret_cast<UINT_PTR>(hLanguageMenu_), tr(L"Lan&guage"));
    ModifyMenuW(hViewMenu_, ID_THEME_LIGHT, MF_BYCOMMAND | MF_STRING, ID_THEME_LIGHT, tr(L"&Light"));
    ModifyMenuW(hViewMenu_, ID_THEME_DARK, MF_BYCOMMAND | MF_STRING, ID_THEME_DARK, tr(L"&Dark"));
    ModifyMenuW(hViewMenu_, ID_THEME_SYSTEM, MF_BYCOMMAND | MF_STRING, ID_THEME_SYSTEM, tr(L"&System"));
    ModifyMenuW(hHelpMenu_, ID_KEYBOARD_HELP, MF_BYCOMMAND | MF_STRING, ID_KEYBOARD_HELP, tr(L"&Keyboard help\tF1"));
    ModifyMenuW(hHelpMenu_, ID_ABOUT_CMD, MF_BYCOMMAND | MF_STRING, ID_ABOUT_CMD, tr(L"&About WinInspect"));
    if (hLanguageMenu_) CheckMenuRadioItem(hLanguageMenu_, ID_LANGUAGE_EN, ID_LANGUAGE_TH,
        ui_language_ == UiLanguage::German ? ID_LANGUAGE_DE :
        ui_language_ == UiLanguage::Thai ? ID_LANGUAGE_TH : ID_LANGUAGE_EN, MF_BYCOMMAND);
    DrawMenuBar(hwnd_);
  }

  void localizeColumns() {
    const auto set = [this](HWND list, int index, const wchar_t* text) {
      if (!list) return;
      LVCOLUMNW column{}; column.mask = LVCF_TEXT;
      column.pszText = const_cast<LPWSTR>(tr(text));
      ListView_SetColumn(list, index, &column);
    };
    for (HWND list : {hList_, hMetricsList_}) { set(list, 0, L"Property"); set(list, 1, L"Value"); }
    set(hEventLogList_, 0, L"Received"); set(hEventLogList_, 1, L"Outcome");
    set(hProcList_, 0, L"PID"); set(hProcList_, 1, L"Name"); set(hProcList_, 2, L"Memory");
  }

  void changeLanguage(UiLanguage language) {
    ui_language_ = language;
    for (const auto& caption : ui_captions_)
      if (IsWindow(caption.first)) SetWindowTextW(caption.first, tr(caption.second.c_str()));
    updateMenuLanguage(); checkThemeMenuItem(); localizeColumns();
    if (hProcList_) for (int i = 0; i < ListView_GetItemCount(hProcList_); ++i)
      ListView_SetItemText(hProcList_, i, 2, const_cast<LPWSTR>(tr(L"Not reported")));
    updateSettings(); updateDiagnostics();
    onSize();
    // Preserve the selected target, HWNDs, focus and observation state.
    // Existing event history keeps the language in which it was received.
  }

  bool createControls() {
    // Toolbar: connect button + search
    int tbH = 30;
    hConnectBtn_ = createControl(0, L"BUTTON", L"&Connect",
        WS_VISIBLE | WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
        layout_.margin, layout_.margin, 70, tbH - 4, hwnd_, (HMENU)(INT_PTR)ID_CONNECT_BTN, hInst_, nullptr);
    hSearchLabel_ = createControl(0, L"STATIC", L"&Find:",
        WS_VISIBLE | WS_CHILD, 0, 0, 1, 1, hwnd_, nullptr, hInst_, nullptr);
    hSearchEdit_ = createControl(0, L"EDIT", L"",
        WS_VISIBLE | WS_CHILD | WS_TABSTOP | WS_BORDER | ES_AUTOHSCROLL,
        layout_.margin + 75, layout_.margin, 120, tbH - 4, hwnd_, (HMENU)(INT_PTR)ID_SEARCH_EDIT, hInst_, nullptr);

    // Textual connection state; meaning never depends on a colored dot.
    int indicatorX = layout_.margin + 205;
    hDaemonIndicator_ = createControl(0, L"STATIC", L"No verified connection",
        WS_VISIBLE | WS_CHILD | SS_SUNKEN,
        indicatorX, layout_.margin, 160, tbH - 4, hwnd_, nullptr, hInst_, nullptr);

    // Start Daemon button (hidden by default, shown when daemon is not running)
    hStartDaemonBtn_ = createControl(0, L"BUTTON", L"Start Daemon",
        WS_CHILD | BS_OWNERDRAW,
        indicatorX, layout_.margin, 110, tbH - 4, hwnd_, (HMENU)(INT_PTR)ID_START_DAEMON_BTN, hInst_, nullptr);

    // Sidebar panel (below toolbar)
    hSidebar_ = createControl(0, L"STATIC", L"",
        WS_VISIBLE | WS_CHILD | SS_NOTIFY,
        0, tbH, layout_.sidebar_w, 100,
        hwnd_, nullptr, hInst_, nullptr);

    // Expose only implemented workspaces in this intermediate candidate.
    // The other panels remain for subsequent functional implementation.
    createControl(0, L"BUTTON", L"Inspect", WS_VISIBLE | WS_CHILD | WS_GROUP |
        WS_TABSTOP | BS_AUTORADIOBUTTON, 0, 0, 1, 1, hwnd_,
        (HMENU)(INT_PTR)TAB_WINDOWS, hInst_, nullptr);
    createControl(0, L"BUTTON", L"Processes", WS_VISIBLE | WS_CHILD |
        BS_AUTORADIOBUTTON, 0, 0, 1, 1, hwnd_,
        (HMENU)(INT_PTR)TAB_PROCESSES, hInst_, nullptr);

    for (const auto& entry : std::initializer_list<std::pair<int, const wchar_t*>>{
        {TAB_EVENTS, L"Activity"}, {TAB_METRICS, L"Diagnostics"}, {TAB_DASHBOARD, L"Settings"}}) {
      createControl(0, L"BUTTON", entry.second, WS_VISIBLE | WS_CHILD | BS_AUTORADIOBUTTON,
          0, 0, 1, 1, hwnd_, (HMENU)(INT_PTR)entry.first, hInst_, nullptr);
    }

    // ── Windows tab content ───────────────────────────────────────────
    HWND hWinPanel = createControl(WS_EX_CONTROLPARENT, L"STATIC", L"",
        WS_VISIBLE | WS_CHILD | WS_GROUP,
        0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
    hPanels_[TAB_WINDOWS - TAB_FIRST] = hWinPanel;

    hRefreshBtn_ = createControl(0, L"BUTTON", L"&Refresh",
        WS_VISIBLE | WS_CHILD | WS_TABSTOP | BS_PUSHBUTTON,
        layout_.margin, layout_.margin, layout_.button_w, layout_.button_h,
        hWinPanel, (HMENU)(INT_PTR)ID_REFRESH_BTN, hInst_, nullptr);

    hHighlightBtn_ = createControl(0, L"BUTTON", L"Highlight",
        WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
        layout_.margin * 2 + layout_.button_w, layout_.margin, layout_.button_w, layout_.button_h,
        hWinPanel, (HMENU)(INT_PTR)ID_HIGHLIGHT_BTN, hInst_, nullptr);

    hTreeLabel_ = createControl(0, L"STATIC", L"Window hierarchy",
        WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, hWinPanel, nullptr, hInst_, nullptr);
    hTree_ = createControl(0, WC_TREEVIEWW, L"Window hierarchy",
        WS_VISIBLE | WS_CHILD | WS_TABSTOP | WS_BORDER | TVS_HASBUTTONS | TVS_LINESATROOT | TVS_HASLINES,
        0, layout_.toolbar_h, layout_.split_w, 100,
        hWinPanel, (HMENU)(INT_PTR)ID_TREE, hInst_, nullptr);

    hPropertiesLabel_ = createControl(0, L"STATIC", L"Selected window properties",
        WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, hWinPanel, nullptr, hInst_, nullptr);
    hList_ = createControl(0, WC_LISTVIEWW, L"Selected window properties",
        WS_VISIBLE | WS_CHILD | WS_TABSTOP | WS_BORDER | LVS_REPORT,
        layout_.split_w, layout_.toolbar_h, 100, 100,
        hWinPanel, (HMENU)(INT_PTR)ID_LIST, hInst_, nullptr);

    ListView_SetExtendedListViewStyle(hList_, LVS_EX_FULLROWSELECT | LVS_EX_GRIDLINES | LVS_EX_DOUBLEBUFFER);
    LVCOLUMNW col = {};
    col.mask = LVCF_TEXT | LVCF_WIDTH;
    col.cx = layout_.col_prop; col.pszText = (LPWSTR)L"Property";
    ListView_InsertColumn(hList_, 0, &col);
    col.cx = layout_.col_val; col.pszText = (LPWSTR)L"Value";
    ListView_InsertColumn(hList_, 1, &col);

    // ── Settings (session-local preferences) ─────────────────────────
    {
      HWND panel = createControl(WS_EX_CONTROLPARENT, L"STATIC", L"",
          WS_CHILD | WS_GROUP, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_DASHBOARD - TAB_FIRST] = panel;
      hThemeLabel_ = createControl(0, L"STATIC", L"Appearance",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
      const wchar_t* labels[] = {L"S&ystem", L"&Light", L"Da&rk"};
      const int ids[] = {ID_THEME_SYSTEM, ID_THEME_LIGHT, ID_THEME_DARK};
      for (int i = 0; i < 3; ++i)
        hThemeButtons_[i] = createControl(0, L"BUTTON", labels[i],
            WS_CHILD | WS_VISIBLE | BS_AUTORADIOBUTTON | (i == 0 ? WS_GROUP | WS_TABSTOP : 0),
            0, 0, 1, 1, panel, (HMENU)(INT_PTR)ids[i], hInst_, nullptr);
      hAutoRefresh_ = createControl(0, L"BUTTON", L"Automatically refresh &when idle",
          WS_CHILD | WS_VISIBLE | WS_GROUP | WS_TABSTOP | BS_AUTOCHECKBOX | BS_MULTILINE,
          0, 0, 1, 1, panel, (HMENU)(INT_PTR)ID_AUTO_REFRESH, hInst_, nullptr);
      hSettingsNote_ = createControl(0, L"STATIC", L"",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
    }

    // ── Capture tab ───────────────────────────────────────────────────
    {
      HWND hPanel = createControl(0, L"STATIC", L"",
          WS_VISIBLE | WS_CHILD, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_CAPTURE - TAB_FIRST] = hPanel;

      // Capture preview area (larger, left side)
      hCapturePreview_ = createControl(0, L"STATIC", L"Capture preview",
          WS_VISIBLE | WS_CHILD | SS_CENTER,
          layout_.margin, layout_.margin, 400, 280, hPanel, nullptr, hInst_, nullptr);

      // Capture buttons
      int bx = 420, by = layout_.margin;
      int bw = 130, bh = 28;
      hCaptureBtn_ = createControl(0, L"BUTTON", L"Capture Full Screen",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          bx, by, bw, bh, hPanel, (HMENU)301, hInst_, nullptr);
      hCaptureRegionBtn_ = createControl(0, L"BUTTON", L"Capture Region",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          bx, by + 34, bw, bh, hPanel, (HMENU)302, hInst_, nullptr);
      hCaptureWindowBtn_ = createControl(0, L"BUTTON", L"Capture Window",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          bx, by + 68, bw, bh, hPanel, (HMENU)303, hInst_, nullptr);

      // Strategy selector
      int oy = by + 110;
      createControl(0, L"STATIC", L"Strategy",
          WS_VISIBLE | WS_CHILD, bx, oy, bw, 20, hPanel, nullptr, hInst_, nullptr);
      hCaptureStrategy_ = createControl(0, WC_COMBOBOXW, L"",
          WS_VISIBLE | WS_CHILD | CBS_DROPDOWNLIST,
          bx, oy + 20, bw, 100, hPanel, nullptr, hInst_, nullptr);
      SendMessageW(hCaptureStrategy_, CB_ADDSTRING, 0, (LPARAM)L"Auto (best)");
      SendMessageW(hCaptureStrategy_, CB_ADDSTRING, 0, (LPARAM)L"DXGI");
      SendMessageW(hCaptureStrategy_, CB_ADDSTRING, 0, (LPARAM)L"WARP D3D11");
      SendMessageW(hCaptureStrategy_, CB_ADDSTRING, 0, (LPARAM)L"GDI BitBlt");
      SendMessageW(hCaptureStrategy_, CB_SETCURSEL, 0, 0);

      // Format selector
      createControl(0, L"STATIC", L"Format",
          WS_VISIBLE | WS_CHILD, bx, oy + 55, bw, 20, hPanel, nullptr, hInst_, nullptr);
      hCaptureFormat_ = createControl(0, WC_COMBOBOXW, L"",
          WS_VISIBLE | WS_CHILD | CBS_DROPDOWNLIST,
          bx, oy + 75, bw, 100, hPanel, nullptr, hInst_, nullptr);
      SendMessageW(hCaptureFormat_, CB_ADDSTRING, 0, (LPARAM)L"PNG");
      SendMessageW(hCaptureFormat_, CB_ADDSTRING, 0, (LPARAM)L"JPEG");
      SendMessageW(hCaptureFormat_, CB_ADDSTRING, 0, (LPARAM)L"BMP");
      SendMessageW(hCaptureFormat_, CB_SETCURSEL, 0, 0);
    }

    // ── Input tab ─────────────────────────────────────────────────────
    {
      HWND hPanel = createControl(0, L"STATIC", L"",
          WS_VISIBLE | WS_CHILD, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_INPUT - TAB_FIRST] = hPanel;

      // Mouse pad section
      int mx = layout_.margin + 10, my = layout_.margin;
      const wchar_t* dirLabels[9] = {L"↖",L"↑",L"↗",L"←",L"●",L"→",L"↙",L"↓",L"↘"};
      for (int d = 0; d < 9; d++) {
        int col = d % 3, row = d / 3;
        hMouseBtns_[d] = createControl(0, L"BUTTON", dirLabels[d],
            WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
            mx + col * 50, my + row * 50, 48, 48,
            hPanel, (HMENU)(INT_PTR)(401 + d), hInst_, nullptr);
      }
      // Click buttons
      hLeftClickBtn_ = createControl(0, L"BUTTON", L"Left Click",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          mx, my + 170, 100, 28, hPanel, (HMENU)410, hInst_, nullptr);
      hRightClickBtn_ = createControl(0, L"BUTTON", L"Right Click",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          mx + 110, my + 170, 100, 28, hPanel, (HMENU)411, hInst_, nullptr);
      // Mouse position label
      createControl(0, L"STATIC", L"Mouse: - , -",
          WS_VISIBLE | WS_CHILD, mx, my + 210, 220, 20,
          hPanel, nullptr, hInst_, nullptr);

      // Text input section
      int tx = 280;
      createControl(0, L"STATIC", L"Text",
          WS_VISIBLE | WS_CHILD, tx, my, 60, 20, hPanel, nullptr, hInst_, nullptr);
      hInputText_ = createControl(0, L"EDIT", L"",
          WS_VISIBLE | WS_CHILD | WS_BORDER | ES_AUTOHSCROLL,
          tx, my + 22, 200, 24, hPanel, nullptr, hInst_, nullptr);
      hTextSendBtn_ = createControl(0, L"BUTTON", L"Send",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          tx + 210, my + 22, 60, 24, hPanel, (HMENU)420, hInst_, nullptr);

      // Hotkey section
      createControl(0, L"STATIC", L"Hotkey",
          WS_VISIBLE | WS_CHILD, tx, my + 60, 60, 20, hPanel, nullptr, hInst_, nullptr);
      hInputHotkey_ = createControl(0, L"EDIT", L"",
          WS_VISIBLE | WS_CHILD | WS_BORDER | ES_AUTOHSCROLL,
          tx, my + 82, 200, 24, hPanel, nullptr, hInst_, nullptr);
      hHotkeySendBtn_ = createControl(0, L"BUTTON", L"Send",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          tx + 210, my + 82, 60, 24, hPanel, (HMENU)430, hInst_, nullptr);

      // Status area
      hInputStatus_ = createControl(0, L"STATIC", L"Input ready",
          WS_VISIBLE | WS_CHILD, tx, my + 120, 300, 20, hPanel, nullptr, hInst_, nullptr);
    }

    // ── Sessions tab ──────────────────────────────────────────────────
    {
      HWND hPanel = createControl(0, L"STATIC", L"",
          WS_VISIBLE | WS_CHILD, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_SESSIONS - TAB_FIRST] = hPanel;

      // Recording bar
      createControl(0, L"BUTTON", L"⏺ Start Recording",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          layout_.margin, layout_.margin, 130, 28, hPanel, (HMENU)(INT_PTR)501, hInst_, nullptr);
      hSessStatus_ = createControl(0, L"STATIC", L"No active recording",
          WS_VISIBLE | WS_CHILD, layout_.margin + 140, layout_.margin, 300, 28,
          hPanel, nullptr, hInst_, nullptr);

      // Session history
      createControl(0, L"STATIC", L"Recorded Sessions",
          WS_VISIBLE | WS_CHILD, layout_.margin, 50, 200, 20, hPanel, nullptr, hInst_, nullptr);
      hSessList_ = createControl(0, WC_LISTVIEWW, L"",
          WS_VISIBLE | WS_CHILD | WS_BORDER | LVS_REPORT,
          layout_.margin, 74, 540, 200, hPanel, (HMENU)502, hInst_, nullptr);
      ListView_SetExtendedListViewStyle(hSessList_, LVS_EX_FULLROWSELECT);
      LVCOLUMNW sc = {}; sc.mask = LVCF_TEXT | LVCF_WIDTH;
      sc.cx = 100; sc.pszText = (LPWSTR)L"Name";    ListView_InsertColumn(hSessList_, 0, &sc);
      sc.cx = 80;  sc.pszText = (LPWSTR)L"Duration"; ListView_InsertColumn(hSessList_, 1, &sc);
      sc.cx = 70;  sc.pszText = (LPWSTR)L"Frames";   ListView_InsertColumn(hSessList_, 2, &sc);
      sc.cx = 80;  sc.pszText = (LPWSTR)L"Size";     ListView_InsertColumn(hSessList_, 3, &sc);
      sc.cx = 90;  sc.pszText = (LPWSTR)L"Date";     ListView_InsertColumn(hSessList_, 4, &sc);
    }

    // ── Activity: bounded local outcomes and opt-in native daemon events ──
    {
      HWND panel = createControl(WS_EX_CONTROLPARENT, L"STATIC", L"",
          WS_CHILD | WS_GROUP, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_EVENTS - TAB_FIRST] = panel;
      hActivityHeader_ = createControl(0, L"STATIC", L"Activity (last 100 entries)",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
      hActivityClear_ = createControl(0, L"BUTTON", L"C&lear",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, 0, 1, 1, panel, (HMENU)(INT_PTR)ID_ACTIVITY_CLEAR, hInst_, nullptr);
      hActivityToggle_ = createControl(0, L"BUTTON", L"&Start live events",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, 0, 1, 1, panel, (HMENU)(INT_PTR)ID_ACTIVITY_STREAM, hInst_, nullptr);
      hActivityState_ = createControl(0, L"STATIC", L"Native event observation not started",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
      hActivityListLabel_ = createControl(0, L"STATIC", L"Event history",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
      hEventLogList_ = createControl(0, WC_LISTVIEWW, L"Local and native event receipt history",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | LVS_REPORT,
          0, 0, 1, 1, panel, (HMENU)503, hInst_, nullptr);
      ListView_SetExtendedListViewStyle(hEventLogList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
      LVCOLUMNW col{}; col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.cx = 110; col.pszText = const_cast<LPWSTR>(L"Received"); ListView_InsertColumn(hEventLogList_, 0, &col);
      col.cx = 350; col.pszText = const_cast<LPWSTR>(L"Outcome"); ListView_InsertColumn(hEventLogList_, 1, &col);
    }

    // ── Diagnostics: truthful local client measurements ─────────────────
    {
      HWND panel = createControl(WS_EX_CONTROLPARENT, L"STATIC", L"",
          WS_CHILD | WS_GROUP, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_METRICS - TAB_FIRST] = panel;
      hDiagnosticsHeader_ = createControl(0, L"STATIC", L"Client and daemon diagnostics",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
      hDiagnosticsRefresh_ = createControl(0, L"BUTTON", L"Query &daemon",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | BS_PUSHBUTTON,
          0, 0, 1, 1, panel, (HMENU)(INT_PTR)ID_DIAG_REFRESH, hInst_, nullptr);
      hDiagnosticsListLabel_ = createControl(0, L"STATIC", L"Diagnostic values",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, panel, nullptr, hInst_, nullptr);
      hMetricsList_ = createControl(0, WC_LISTVIEWW, L"Client and reported daemon diagnostics",
          WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | LVS_REPORT,
          0, 0, 1, 1, panel, (HMENU)504, hInst_, nullptr);
      ListView_SetExtendedListViewStyle(hMetricsList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
      LVCOLUMNW col{}; col.mask = LVCF_TEXT | LVCF_WIDTH;
      col.cx = 180; col.pszText = const_cast<LPWSTR>(L"Property"); ListView_InsertColumn(hMetricsList_, 0, &col);
      col.cx = 350; col.pszText = const_cast<LPWSTR>(L"Value"); ListView_InsertColumn(hMetricsList_, 1, &col);
    }

    // ── Processes tab ─────────────────────────────────────────────────
    {
      HWND hPanel = createControl(0, L"STATIC", L"",
          WS_VISIBLE | WS_CHILD, 0, 0, 100, 100, hwnd_, nullptr, hInst_, nullptr);
      hPanels_[TAB_PROCESSES - TAB_FIRST] = hPanel;
      SetWindowLongPtrW(hPanel, GWL_EXSTYLE, GetWindowLongPtrW(hPanel, GWL_EXSTYLE) | WS_EX_CONTROLPARENT);
      hProcessStatus_ = createControl(0, L"STATIC", L"Process observation not yet available",
          WS_VISIBLE | WS_CHILD, 0, 0, 1, 1, hPanel, nullptr, hInst_, nullptr);

      hProcessLabel_ = createControl(0, L"STATIC", L"Observed processes",
          WS_CHILD | WS_VISIBLE, 0, 0, 1, 1, hPanel, nullptr, hInst_, nullptr);
      hProcList_ = createControl(0, WC_LISTVIEWW, L"Observed processes",
          WS_VISIBLE | WS_CHILD | WS_TABSTOP | WS_BORDER | LVS_REPORT,
          layout_.margin, layout_.toolbar_h, 540, 350, hPanel, (HMENU)505, hInst_, nullptr);
      ListView_SetExtendedListViewStyle(hProcList_, LVS_EX_FULLROWSELECT | LVS_EX_DOUBLEBUFFER);
      LVCOLUMNW pc = {}; pc.mask = LVCF_TEXT | LVCF_WIDTH;
      pc.cx = 70;  pc.pszText = (LPWSTR)L"PID";     ListView_InsertColumn(hProcList_, 0, &pc);
      pc.cx = 200; pc.pszText = (LPWSTR)L"Name";    ListView_InsertColumn(hProcList_, 1, &pc);
      pc.cx = 80;  pc.pszText = (LPWSTR)L"Memory";  ListView_InsertColumn(hProcList_, 2, &pc);

      hProcKillBtn_ = createControl(0, L"BUTTON", L"Kill Process",
          WS_VISIBLE | WS_CHILD | BS_OWNERDRAW,
          layout_.margin, layout_.margin, layout_.button_w + 20, layout_.button_h,
          hPanel, (HMENU)(INT_PTR)ID_KILL_BTN, hInst_, nullptr);
    }

    // A native read-only edit exposes a stable named value, selection, and
    // keyboard scrolling. Keep outcome/recovery text available in every view.
    hStatusLabel_ = createControl(0, L"STATIC", L"Stat&us",
        WS_CHILD | WS_VISIBLE | WS_GROUP, 0, 0, 1, 1, hwnd_, nullptr, hInst_, nullptr);
    hStatus_ = createControl(0, L"EDIT", L"Initializing...",
        WS_CHILD | WS_VISIBLE | WS_TABSTOP | WS_BORDER | WS_VSCROLL |
        ES_MULTILINE | ES_AUTOVSCROLL | ES_READONLY,
        0, 0, 1, 1, hwnd_, (HMENU)(INT_PTR)ID_STATUS, hInst_, nullptr);

    // Native notification and keyboard routing on the actual workspaces.
    if (!hStatus_ || !hStatusLabel_ || !hTreeLabel_ || !hPropertiesLabel_ ||
        !hActivityListLabel_ || !hDiagnosticsListLabel_ || !hProcessLabel_ ||
        !hSearchEdit_ || !hSearchLabel_ || !hConnectBtn_ || !hRefreshBtn_ ||
        !hTree_ || !hList_ || !hProcList_ || !hProcessStatus_ ||
        !hActivityHeader_ || !hActivityClear_ || !hActivityToggle_ || !hActivityState_ || !hEventLogList_ || !hDiagnosticsHeader_ || !hDiagnosticsRefresh_ || !hMetricsList_ ||
        !hThemeLabel_ || !hThemeButtons_[0] || !hThemeButtons_[1] || !hThemeButtons_[2] || !hAutoRefresh_ || !hSettingsNote_ ||
        !GetDlgItem(hwnd_, TAB_EVENTS) || !GetDlgItem(hwnd_, TAB_METRICS) || !GetDlgItem(hwnd_, TAB_DASHBOARD) ||
        !GetDlgItem(hwnd_, TAB_WINDOWS) || !GetDlgItem(hwnd_, TAB_PROCESSES) ||
        !hPanels_[TAB_WINDOWS - TAB_FIRST] || !hPanels_[TAB_PROCESSES - TAB_FIRST])
      return false;
    for (const int id : {TAB_WINDOWS, TAB_PROCESSES, TAB_EVENTS, TAB_METRICS, TAB_DASHBOARD}) {
      if (!hPanels_[id - TAB_FIRST] || !SetWindowSubclass(hPanels_[id - TAB_FIRST], panelProc, 1,
                             reinterpret_cast<DWORD_PTR>(hwnd_))) return false;
    }
    switchTab(active_tab_);
    EnableWindow(hHighlightBtn_, FALSE);
    EnableWindow(hProcKillBtn_, FALSE);
    EnableWindow(hStartDaemonBtn_, FALSE);
    ShowWindow(hHighlightBtn_, SW_HIDE);
    ShowWindow(hProcKillBtn_, SW_HIDE);
    localizeColumns();
    applyTheme();
    return true;
  }

  void onSize() {
    if (!hwnd_ || !hTree_) return;
    RECT r{}; if (!GetClientRect(hwnd_, &r)) return;
    const int cw = r.right - r.left, ch = r.bottom - r.top;
    const int m = layout_.margin, h = layout_.button_h;
    const int tbH = layout_.toolbar_h;
    const int y = (tbH - h) / 2;
    const auto nonnegative = [](int value) { return (std::max)(0, value); };
    const int connectW = (std::max)(MulDiv(90, dpi_, 96), measureControlCaption(hConnectBtn_) + 4*m);
    const int labelW = (std::max)(MulDiv(40, dpi_, 96), measureControlCaption(hSearchLabel_) + m);
    const int searchW = (std::min)(MulDiv(200, dpi_, 96),
        nonnegative(cw - connectW - labelW - 8*m) / 2);
    const int labelX = 2*m + connectW;
    const int indicatorX = 4*m + connectW + labelW + searchW;
    MoveWindow(hConnectBtn_, m, y, connectW, h, TRUE);
    MoveWindow(hSearchLabel_, labelX, y, labelW, h, TRUE);
    MoveWindow(hSearchEdit_, labelX+labelW+m, y, searchW, h, TRUE);
    MoveWindow(hDaemonIndicator_, indicatorX, y, nonnegative(cw-indicatorX-m), h, TRUE);

    // The global status is deliberately selectable and scrollable at every size.
    const int statusHeight = 2*h;
    const int statusTop = nonnegative(ch-statusHeight-h-2*m);
    MoveWindow(hStatusLabel_, m, statusTop, nonnegative(cw-2*m), h, TRUE);
    MoveWindow(hStatus_, m, statusTop+h, nonnegative(cw-2*m), statusHeight, TRUE);
    const int contentHeight = nonnegative(statusTop-tbH-m);
    const int sidebar = (std::min)(layout_.sidebar_w, cw/3);
    MoveWindow(hSidebar_, 0, tbH, sidebar, contentHeight, TRUE);
    int row = 0;
    for (const int id : workspaceOrder_) {
      const auto button = GetDlgItem(hwnd_, id);
      if (button) MoveWindow(button, m, tbH+row++*layout_.sidebar_btn_h,
                             nonnegative(sidebar-2*m), layout_.sidebar_btn_h, TRUE);
    }
    const int w = nonnegative(cw-sidebar), inner = nonnegative(w-2*m);
    for (auto& panel : hPanels_)
      if (panel) MoveWindow(panel, sidebar, tbH, w, contentHeight, TRUE);

    const int refreshW = (std::max)(layout_.button_w, measureControlCaption(hRefreshBtn_)+4*m);
    MoveWindow(hRefreshBtn_, m, m, (std::min)(inner, refreshW), h, TRUE);
    const int labelY = tbH;
    const int bodyY = labelY+h;
    const int bodyH = nonnegative(contentHeight-bodyY-m);
    const int split = w/2;
    if (w >= MulDiv(440, dpi_, 96)) {
      MoveWindow(hTreeLabel_, m, labelY, nonnegative(split-2*m), h, TRUE);
      MoveWindow(hTree_, m, bodyY, nonnegative(split-2*m), bodyH, TRUE);
      MoveWindow(hPropertiesLabel_, split+m, labelY, nonnegative(w-split-2*m), h, TRUE);
      MoveWindow(hList_, split+m, bodyY, nonnegative(w-split-2*m), bodyH, TRUE);
    } else {
      const int treeHeight = nonnegative(bodyH-h-m)/2;
      MoveWindow(hTreeLabel_, m, labelY, inner, h, TRUE);
      MoveWindow(hTree_, m, bodyY, inner, treeHeight, TRUE);
      MoveWindow(hPropertiesLabel_, m, bodyY+treeHeight+m, inner, h, TRUE);
      MoveWindow(hList_, m, bodyY+treeHeight+m+h, inner, treeHeight, TRUE);
    }
    // Keep horizontal scrolling for complete property values; narrow layouts
    // must not silently truncate or remove the selected object's identity.
    ListView_SetColumnWidth(hList_, 0, (std::max)(MulDiv(140, dpi_, 96), measureLabel(L"Property")+2*m));
    ListView_SetColumnWidth(hList_, 1, MulDiv(300, dpi_, 96));
    MoveWindow(hProcessStatus_, m, m, inner, h, TRUE);
    MoveWindow(hProcessLabel_, m, labelY, inner, h, TRUE);
    MoveWindow(hProcList_, m, bodyY, inner, bodyH, TRUE);

    // Separate headings, actions, status and data into rows. Text expansion
    // cannot overlap controls placed on the same fixed-width toolbar.
    MoveWindow(hActivityHeader_, m, m, inner, h, TRUE);
    const int clearW = (std::max)(MulDiv(80, dpi_, 96), measureControlCaption(hActivityClear_)+4*m);
    const int streamW = nonnegative(inner-clearW-m);
    MoveWindow(hActivityToggle_, m, tbH, streamW, h, TRUE);
    MoveWindow(hActivityClear_, m+streamW+m, tbH, (std::min)(inner, clearW), h, TRUE);
    MoveWindow(hActivityState_, m, 2*tbH, inner, 2*h, TRUE);
    const int activityLabelY = 2*tbH+2*h;
    MoveWindow(hActivityListLabel_, m, activityLabelY, inner, h, TRUE);
    MoveWindow(hEventLogList_, m, activityLabelY+h, inner,
               nonnegative(contentHeight-activityLabelY-h-m), TRUE);
    const int timeW = MulDiv(110, dpi_, 96);
    ListView_SetColumnWidth(hEventLogList_, 0, timeW);
    ListView_SetColumnWidth(hEventLogList_, 1, (std::max)(MulDiv(260, dpi_, 96), inner-timeW));

    MoveWindow(hDiagnosticsHeader_, m, m, inner, h, TRUE);
    const int diagW = (std::max)(MulDiv(120, dpi_, 96), measureControlCaption(hDiagnosticsRefresh_)+4*m);
    MoveWindow(hDiagnosticsRefresh_, m, tbH, (std::min)(inner, diagW), h, TRUE);
    MoveWindow(hDiagnosticsListLabel_, m, 2*tbH, inner, h, TRUE);
    MoveWindow(hMetricsList_, m, 2*tbH+h, inner,
               nonnegative(contentHeight-2*tbH-h-m), TRUE);
    const int keyW = MulDiv(185, dpi_, 96);
    ListView_SetColumnWidth(hMetricsList_, 0, keyW);
    ListView_SetColumnWidth(hMetricsList_, 1, (std::max)(MulDiv(260, dpi_, 96), inner-keyW));

    MoveWindow(hThemeLabel_, m, m, inner, h, TRUE);
    for (int i = 0; i < 3; ++i)
      MoveWindow(hThemeButtons_[i], m, tbH+i*(h+m), inner, h, TRUE);
    const int autoY = tbH+3*(h+m)+m;
    MoveWindow(hAutoRefresh_, m, autoY, inner, 2*h, TRUE);
    MoveWindow(hSettingsNote_, m, autoY+2*h+m, inner,
               nonnegative(contentHeight-autoY-2*h-2*m), TRUE);
  }

  void onMinMaxInfo(MINMAXINFO* mmi) {
    MONITORINFO monitor{}; monitor.cbSize = sizeof(monitor);
    const bool found = GetMonitorInfoW(MonitorFromWindow(hwnd_, MONITOR_DEFAULTTONEAREST), &monitor) != FALSE;
    mmi->ptMinTrackSize.x = found ? (std::min)(layout_.min_w, static_cast<int>(monitor.rcWork.right-monitor.rcWork.left)) : layout_.min_w;
    mmi->ptMinTrackSize.y = found ? (std::min)(layout_.min_h, static_cast<int>(monitor.rcWork.bottom-monitor.rcWork.top)) : layout_.min_h;
  }

  void onDpiChanged(WPARAM wParam, LPARAM lParam) {
    dpi_ = HIWORD(wParam); layout_.scale(dpi_);
    RECT* r = (RECT*)lParam;
    SetWindowPos(hwnd_, nullptr, r->left, r->top, r->right - r->left, r->bottom - r->top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
    applyTheme(); onSize();
  }

  // ── Daemon lifecycle ─────────────────────────────────────────────────

  void onStartDaemon() {
    setStatus(L"Start the daemon using its approved local configuration, then Connect");
  }

  void setConnectionState(bool verified) {
    ShowWindow(hStartDaemonBtn_, SW_HIDE);
    ShowWindow(hDaemonIndicator_, SW_SHOW);
    setUiText(hDaemonIndicator_, verified ? L"Local observation received" : L"No verified connection");
    InvalidateRect(hDaemonIndicator_, nullptr, TRUE);
  }

  // ── Commands ──────────────────────────────────────────────────────────

  void onHighlight() {
    setStatus(L"Highlight unavailable pending verified live target identity");
  }

  void onKillProcess() {
    setStatus(L"Process termination unavailable pending verified live target identity");
  }

  // ── Data refresh ──────────────────────────────────────────────────────

  // Only this worker accesses the ViewModel and sends RPCs. No HWND,
  // SendMessage, or UI state is read or written by the worker.
  static std::wstring wide(const std::string& value) {
    if (value.empty()) return {};
    if (value.size() > static_cast<size_t>((std::numeric_limits<int>::max)()))
      return L"[invalid text]";
    const int length = static_cast<int>(value.size());
    const int needed = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), length, nullptr, 0);
    if (needed <= 0) return L"[invalid UTF-8]";
    std::wstring result(static_cast<size_t>(needed), L'\0');
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value.data(), length, result.data(), needed) != needed)
      return L"[invalid UTF-8]";
    // A Win32 text control cannot represent embedded NUL.
    for (auto& ch : result) if (ch == L'\0') ch = L'\uFFFD';
    return result;
  }

  void refresh() {
    if (closing_) return;
    if (event_enabled_) stopEvents(L"Stopped for desktop refresh; start a new observation when ready");
    if (work_.valid()) {
      // Invalidate when refresh is requested, not after the previous worker.
      // Its late result must not repopulate the selected properties.
      inspection_.invalidate();
      observation_current_ = false;
      ListView_DeleteAllItems(hList_);
      if (GetFocus() == hTree_) SetFocus(hRefreshBtn_);
      EnableWindow(hTree_, FALSE);
      refresh_pending_ = true;
      setStatus(L"Refresh queued; waiting for the current observation.");
      return;
    }
    observation_current_ = false;
    KillTimer(hwnd_, IDT_SEARCH);
    search_pending_ = false;
    daemon_diag_rows_.clear();
    daemon_diag_status_ = L"Not current after refresh; query daemon again";
    process_observation_ok_ = false;
    observed_processes_ = 0;
    ++refresh_attempts_;
    refresh_started_ = GetTickCount64();
    ListView_DeleteAllItems(hProcList_);
    setUiText(hProcessStatus_, L"Refreshing process observations...");
    inspection_.invalidate();
    ListView_DeleteAllItems(hList_);
    // Never leave the keyboard focus on a disabled control. Completion does
    // not steal focus back; F6/Tab can return when the observation is ready.
    if (GetFocus() == hTree_) SetFocus(hRefreshBtn_);
    EnableWindow(hTree_, FALSE);
    setStatus(L"Observing local desktop...");
    setConnectionState(false);
    updateDiagnostics();
    try {
      work_kind_ = ObservationKind::Refresh;
      work_ = std::async(std::launch::async, [this] {
        Observation out;
        try {
          vm_->refresh();
          out.tree = vm_->tree();
          out.ok = true;
        } catch (const ObservationError& error) {
          out.failure = error.failure();
          return out;
        } catch (...) { return out; }
        try {
          using namespace wininspect::json;
          Object req;
          req["id"] = std::string("gui-proc");
          req["method"] = std::string("process.list");
          req["params"] = Object{};
          const auto value = parse(transport_->request(dumps(req)));
          if (!value.is_obj()) return out;
          const auto& obj = value.as_obj();
          const auto id = obj.find("id");
          const auto ok = obj.find("ok");
          const auto result = obj.find("result");
          if (id == obj.end() || !id->second.is_str() || id->second.as_str() != "gui-proc" ||
              ok == obj.end() || !ok->second.is_bool() || !ok->second.as_bool() ||
              result == obj.end() || !result->second.is_arr()) return out;
          for (const auto& entry : result->second.as_arr()) {
            if (!entry.is_obj()) return out;
            const auto& row = entry.as_obj();
            const auto pid = row.find("pid");
            const auto name = row.find("name");
            if (pid == row.end() || !pid->second.is_num() || name == row.end() || !name->second.is_str())
              return out;
            const double n = pid->second.as_num();
            if (!std::isfinite(n) || n < 0 || n > 4294967295.0 || std::floor(n) != n)
              return out;
            out.processes.push_back({std::to_wstring(static_cast<unsigned long>(n)), wide(name->second.as_str())});
          }
          out.processes_ok = true;
        } catch (...) { /* process observation is independently unavailable */ }
        return out;
      });
    } catch (...) {
      EnableWindow(hTree_, TRUE);
      refresh_elapsed_ = GetTickCount64() - refresh_started_;
      refresh_measured_ = true;
      recordActivity(L"Unable to start observation");
      updateDiagnostics();
      setStatus(L"Unable to start observation; retry");
    }
  }

  void requestDiagnostics() {
    if (closing_ || work_.valid()) {
      daemon_diag_status_ = L"Observer busy; query again when complete";
      setStatus(daemon_diag_status_);
      updateDiagnostics();
      return;
    }
    daemon_diag_rows_.clear();
    daemon_diag_status_ = L"Querying daemon...";
    setStatus(daemon_diag_status_);
    updateDiagnostics();
    try {
      work_kind_ = ObservationKind::Diagnostics;
      work_ = std::async(std::launch::async, [this] {
        Observation out;
        out.kind = ObservationKind::Diagnostics;
        try {
          using namespace wininspect::json;
          const Object req{{"id", std::string("gui-diag")},
                           {"method", std::string("daemon.diag")}, {"params", Object{}}};
          out.diagnostic_rows = parse_daemon_diagnostics(transport_->request(dumps(req)));
          out.ok = true;
        } catch (...) {}
        return out;
      });
      // Keep the focused button operable; repeated requests are rejected by
      // the existing single-observer guard with visible status feedback.
    } catch (...) {
      daemon_diag_status_ = L"Unable to start diagnostic query";
      setStatus(daemon_diag_status_);
      updateDiagnostics();
    }
  }

  void setEventStatus(const wchar_t* status) {
    if (hActivityState_) setUiText(hActivityState_, status);
    setStatus(status);
  }

  void stopEvents(const wchar_t* status) {
    event_enabled_ = false;
    ++event_generation_;
    event_cursor_ = {};
    if (hActivityToggle_) setUiText(hActivityToggle_, L"&Start live events");
    setEventStatus(status);
  }

  void toggleEventStream() {
    if (event_enabled_) {
      stopEvents(L"Stopped; history retained, no resume claim");
      return;
    }
    if (event_requires_refresh_) {
      setEventStatus(L"Connect to refresh the desktop before starting a new event stream");
      return;
    }
    if (closing_ || work_.valid()) {
      setEventStatus(L"Observer busy; retry Start when idle");
      return;
    }
    ++event_generation_;
    event_enabled_ = true;
    event_cursor_ = {};
    next_event_poll_ = 0;
    setUiText(hActivityToggle_, L"&Stop live events");
    setEventStatus(L"Opening native read-only event stream...");
    requestEvents();
  }

  static std::uint64_t observerSequence(const wininspect::json::Value& value) {
    if (!value.is_num()) throw std::runtime_error("Invalid observer sequence");
    const double n = value.as_num();
    if (!std::isfinite(n) || n < 0 || n > static_cast<double>(max_observer_sequence) ||
        std::floor(n) != n)
      throw std::runtime_error("Invalid observer sequence");
    return static_cast<std::uint64_t>(n);
  }

  void requestEvents() {
    if (closing_ || !event_enabled_ || work_.valid()) return;
    const auto cursor = event_cursor_;
    const auto generation = event_generation_;
    const bool opening = cursor.stream.empty();
    try {
      work_kind_ = ObservationKind::Events;
      work_event_generation_ = generation;
      work_ = std::async(std::launch::async, [this, cursor, generation, opening] {
        Observation out;
        out.kind = ObservationKind::Events;
        out.event_open = opening;
        out.event_generation = generation;
        try {
          using namespace wininspect::json;
          Object params;
          if (!opening) {
            params["stream"] = cursor.stream;
            params["after_sequence"] = static_cast<double>(cursor.after);
            params["max_events"] = static_cast<double>(observer_batch_limit);
          }
          const std::string id = opening ? "gui-events-open" : "gui-events-poll";
          const Object req{{"id", id}, {"method", std::string(opening ? "observer.open" : "observer.poll")}, {"params", params}};
          const auto value = parse(transport_->request(dumps(req)));
          const auto& envelope = value.as_obj();
          if (envelope.at("id").as_str() != id || !envelope.at("ok").as_bool()) return out;
          const auto& result = envelope.at("result").as_obj();
          if (result.at("contract").as_str() != "wininspect.observer.read.v0" ||
              result.at("scope").as_str() != "desktop") return out;
          if (opening) {
            if (result.at("source").as_str() != "win32.setwineventhook" ||
                result.at("cursor_mode").as_str() != "explicit_stream_and_offset") return out;
            out.event_cursor = {result.at("stream").as_str(), observerSequence(result.at("after_sequence"))};
            out.ok = valid_observer_cursor(out.event_cursor);
          } else {
            const auto& events = result.at("events").as_arr();
            if (events.size() > observer_batch_limit) return out;
            for (const auto& entry : events) {
              const auto& event = entry.as_obj();
              if (event.at("contract").as_str() != "observer.portable.v0" ||
                  event.at("source").as_str() != "win32.setwineventhook" ||
                  event.at("status").as_str() != "observed") return out;
              out.events.push_back({event.at("stream").as_str(), observerSequence(event.at("sequence")),
                                    event.at("kind").as_str()});
            }
            out.ok = advance_observer_cursor(cursor, result.at("status").as_str(),
                       result.at("reinspect_required").as_bool(), observerSequence(result.at("next_sequence")),
                       out.events, out.event_cursor);
          }
        } catch (...) { /* never publish an incomplete or malformed event batch */ }
        return out;
      });
    } catch (...) {
      event_requires_refresh_ = true;
      stopEvents(L"Unable to start event observation; refresh required");
    }
  }

  void requestPendingDetails() {
    if (!inspection_.pending()) return;
    if (work_.valid()) {
      if (!closing_ && active_tab_ == TAB_WINDOWS)
        setStatus(L"Inspection queued; waiting for the current observation.");
      return;
    }
    const auto request = inspection_.take_pending({false, observation_current_,
        search_pending_, closing_, active_tab_ == TAB_WINDOWS});
    if (!request) return;
    setStatus(L"Inspecting selected snapshot...");
    const auto generation = request->generation;
    try {
      work_kind_ = ObservationKind::Detail;
      work_selection_generation_ = generation;
      work_ = std::async(std::launch::async, [this, hwnd = request->hwnd, generation] {
        Observation out;
        out.kind = ObservationKind::Detail;
        out.generation = generation;
        try {
          vm_->select_hwnd(hwnd);
          out.properties = vm_->props();
          out.ok = true;
        } catch (const ObservationError& error) {
          out.failure = error.failure();
        } catch (...) {}
        return out;
      });
    } catch (...) {
      setStatus(L"Selection unavailable; refresh and select again");
    }
  }

  void completeObservation() {
    if (closing_ || !work_.valid() ||
        work_.wait_for(std::chrono::milliseconds(0)) != std::future_status::ready) return;
    Observation out;
    out.kind = work_kind_;
    out.generation = work_selection_generation_;
    out.event_generation = work_event_generation_;
    try { out = work_.get(); }
    catch (const ObservationError& error) { out.failure = error.failure(); }
    catch (...) { /* Preserve operation identity and handle a failed result. */ }
    if (out.kind == ObservationKind::Events) {
      if (event_enabled_ && out.event_generation == event_generation_) {
        if (!out.ok) {
          event_requires_refresh_ = true;
          recordActivity(L"Native event observation lost or rejected; history may be incomplete");
          stopEvents(L"Event gap, restart, refusal or transport failure; refresh and start again");
        } else {
          event_cursor_ = std::move(out.event_cursor);
          if (out.event_open) recordActivity(L"Native event stream opened at current offset (no backlog claim)");
          for (const auto& event : out.events) {
            const auto label = L"Daemon event #" + std::to_wstring(event.sequence) + L" — " + wide(event.kind);
            recordActivity(label.c_str());
          }
          setEventStatus(L"Native read-only events active; no target or control authority");
          next_event_poll_ = GetTickCount64() + 1000;
        }
      }
    } else if (out.kind == ObservationKind::Diagnostics) {
      daemon_diag_rows_ = out.ok ? std::move(out.diagnostic_rows) : DiagnosticRows{};
      daemon_diag_status_ = out.ok ? L"Observation received; not authority to act" : L"Daemon diagnostic unavailable or rejected";
      recordActivity(out.ok ? L"Daemon diagnostic received" : L"Daemon diagnostic unavailable");
      setStatus(daemon_diag_status_);
      EnableWindow(hDiagnosticsRefresh_, TRUE);
      updateDiagnostics();
    } else if (out.kind == ObservationKind::Refresh) {
      last_observation_failure_ = out.ok ? ObservationFailure::None : out.failure;
      displayed_tree_ = out.ok ? std::move(out.tree) : std::vector<Node>{};
      renderTree();
      ListView_DeleteAllItems(hProcList_);
      setUiText(hProcessStatus_, out.ok && out.processes_ok ? L"Observed processes (snapshot)" : L"Process observation unavailable; Connect to retry");
      if (out.ok) {
        if (out.processes_ok) {
          int i = 0;
          for (const auto& row : out.processes) {
            LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = i;
            item.pszText = const_cast<LPWSTR>(row.pid.c_str());
            ListView_InsertItem(hProcList_, &item);
            ListView_SetItemText(hProcList_, i, 1, const_cast<LPWSTR>(row.name.c_str()));
            ListView_SetItemText(hProcList_, i, 2, const_cast<LPWSTR>(tr(L"Not reported")));
            ++i;
          }
        }
      }
      observation_current_ = out.ok;
      if (out.ok && event_requires_refresh_) {
        event_requires_refresh_ = false;
        const auto* status = L"Desktop refreshed; start a new event observation when ready";
        if (hActivityState_) setUiText(hActivityState_, status);
        // Activity recovery must not overwrite Inspect's empty/search feedback.
        if (active_tab_ == TAB_EVENTS) setStatus(status);
      }
      refresh_elapsed_ = GetTickCount64() - refresh_started_;
      refresh_measured_ = true;
      if (out.ok) ++refresh_successes_;
      process_observation_ok_ = out.ok && out.processes_ok;
      observed_processes_ = process_observation_ok_ ? out.processes.size() : 0;
      recordActivity(out.ok ? (out.processes_ok ? L"Window and process observation received" : L"Windows observed; processes unavailable") : L"Observation unavailable or rejected");
      updateDiagnostics();
      EnableWindow(hTree_, TRUE);
      setConnectionState(out.ok);
      if (!out.ok) setStatus(observation_failure_message(out.failure));
      // renderTree owns populated, empty, filtered and partial outcomes.
      // Process availability remains in Processes, Diagnostics and Activity.
    } else if (inspection_.accepts(out.generation)) {
      last_observation_failure_ = out.ok ? ObservationFailure::None : out.failure;
      // A complete result replaces the previous property set; never append a
      // second table, even if a future caller requests the same target again.
      SendMessageW(hList_, WM_SETREDRAW, FALSE, 0);
      ListView_DeleteAllItems(hList_);
      if (out.ok) {
        int i = 0;
        for (const auto& property : out.properties) {
          LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = i;
          auto key = wide(property.key), value = wide(property.value);
          item.pszText = const_cast<LPWSTR>(key.c_str());
          ListView_InsertItem(hList_, &item);
          ListView_SetItemText(hList_, i, 1, const_cast<LPWSTR>(value.c_str()));
          ++i;
        }
        recordActivity(L"Snapshot details received (not live action authority)");
        setStatus(L"Snapshot details (not live action authority)");
      } else {
        recordActivity(L"Selected snapshot details unavailable");
        setStatus(out.failure == ObservationFailure::Unexpected
            ? L"Selection unavailable; refresh and select again"
            : observation_failure_message(out.failure));
      }
      updateDiagnostics();
      SendMessageW(hList_, WM_SETREDRAW, TRUE, 0);
      InvalidateRect(hList_, nullptr, TRUE);
    }
    if (refresh_pending_) {
      refresh_pending_ = false;
      refresh();
    } else {
      // Every worker releases the same slot. Only an unconsumed selection can
      // request details, including after a stopped event poll or diagnostics.
      requestPendingDetails();
    }
  }

  void stopObserver() noexcept {
    closing_ = true;
    inspection_.invalidate();
    if (transport_) transport_->cancel();
    // No UI-thread callback is required by the worker; join before member destruction.
    // Cancellation completion still depends on the OS/provider.
    if (work_.valid()) {
      try { work_.get(); } catch (...) {}
    }
  }

  static std::wstring runtimeLabel() {
    const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll");
    if (ntdll && GetProcAddress(ntdll, "wine_get_version")) return L"Wine runtime detected";
    return L"Windows runtime (Wine marker not detected)";
  }

  void updateSettings() {
    if (!hThemeLabel_ || !hAutoRefresh_ || !hSettingsNote_) return;
    const ThemeMode modes[] = {ThemeMode::System, ThemeMode::Light, ThemeMode::Dark};
    for (int i = 0; i < 3; ++i)
      if (hThemeButtons_[i]) SendMessageW(hThemeButtons_[i], BM_SETCHECK,
          theme_.mode() == modes[i] ? BST_CHECKED : BST_UNCHECKED, 0);
    SendMessageW(hAutoRefresh_, BM_SETCHECK, auto_refresh_ ? BST_CHECKED : BST_UNCHECKED, 0);
    setUiText(hSettingsNote_, theme_.high_contrast()
        ? L"Windows contrast theme is active and overrides the selected appearance. Preferences apply to this session only."
        : L"Preferences apply to this session only. Windows contrast themes take precedence. Automatic refresh is off by default and pauses while you read or select an observation. Use F1 for keyboard help.");
  }

  void appendRow(HWND list, const std::wstring& key, const std::wstring& value,
                 UiTextOrigin origin = UiTextOrigin::Authored) {
    LVITEMW item{}; item.mask = LVIF_TEXT; item.iItem = ListView_GetItemCount(list);
    const std::wstring label(display_text(key, ui_language_, origin));
    const std::wstring display(display_text(value, ui_language_, origin));
    item.pszText = const_cast<LPWSTR>(label.c_str());
    const int index = ListView_InsertItem(list, &item);
    if (index >= 0) {
      ListView_SetItemText(list, index, 1, const_cast<LPWSTR>(display.c_str()));
      if (list == hMetricsList_) diagnostic_keys_.push_back(
          std::wstring(origin == UiTextOrigin::Reported ? L"reported:" : L"local:") + key);
    }
  }

  void recordActivity(const wchar_t* message) {
    if (!hEventLogList_) return;
    SYSTEMTIME now{}; GetLocalTime(&now);
    wchar_t time[32]{};
    std::swprintf(time, sizeof(time)/sizeof(time[0]), L"%02u:%02u:%02u", unsigned(now.wHour), unsigned(now.wMinute), unsigned(now.wSecond));
    // Only locally authored outcomes or validated event kinds and sequences.
    // No titles, credentials, input text, payloads or target handles.
    while (ListView_GetItemCount(hEventLogList_) >= 100)
      if (!ListView_DeleteItem(hEventLogList_, 0)) return;
    appendRow(hEventLogList_, time, message);
  }

  void updateDiagnostics() {
    if (!hMetricsList_) return;
    // Retain the reader's row identity across language/theme and measurement
    // updates. Never reinterpret a prior row index as a different diagnostic.
    const auto oldKey = [this](int index) -> std::wstring {
      return index >= 0 && static_cast<std::size_t>(index) < diagnostic_keys_.size()
          ? diagnostic_keys_[static_cast<std::size_t>(index)] : std::wstring{};
    };
    std::vector<std::wstring> selected;
    for (int index = ListView_GetNextItem(hMetricsList_, -1, LVNI_SELECTED); index >= 0;
         index = ListView_GetNextItem(hMetricsList_, index, LVNI_SELECTED)) {
      const auto key = oldKey(index);
      if (!key.empty()) selected.push_back(key);
    }
    const auto focused = oldKey(ListView_GetNextItem(hMetricsList_, -1, LVNI_FOCUSED));
    const int oldTopIndex = ListView_GetTopIndex(hMetricsList_);
    const auto top = oldKey(oldTopIndex);
    RECT oldTopRect{};
    const bool haveTopRect = !top.empty() &&
        ListView_GetItemRect(hMetricsList_, oldTopIndex, &oldTopRect, LVIR_BOUNDS);
    ListView_DeleteAllItems(hMetricsList_);
    diagnostic_keys_.clear();
    appendRow(hMetricsList_, L"Client version", wide(std::string(wininspect::WININSPECT_VERSION)));
    appendRow(hMetricsList_, L"Client runtime", runtimeLabel());
    appendRow(hMetricsList_, L"Transport", L"Local named pipe; no remote endpoint");
    appendRow(hMetricsList_, L"Expected wire version", wide(std::string(wininspect::PROTOCOL_VERSION)));
    appendRow(hMetricsList_, L"Observation", observation_current_ ? L"Snapshot received; live authority unverified" : L"No verified current observation");
    appendRow(hMetricsList_, L"Observation recovery", observation_failure_message(last_observation_failure_));
    appendRow(hMetricsList_, L"Refresh attempts", std::to_wstring(refresh_attempts_));
    appendRow(hMetricsList_, L"Successful refreshes", std::to_wstring(refresh_successes_));
    appendRow(hMetricsList_, L"Last completed refresh", refresh_measured_ ? std::to_wstring(refresh_elapsed_) + L" ms (client elapsed)" : L"Not yet measured");
    appendRow(hMetricsList_, L"Observed processes", process_observation_ok_ ? std::to_wstring(observed_processes_) : L"Unavailable");
    appendRow(hMetricsList_, L"Automatic refresh", auto_refresh_ ? L"Enabled when idle" : L"Disabled");
    appendRow(hMetricsList_, L"Daemon diagnostics", daemon_diag_status_);
    for (const auto& row : daemon_diag_rows_)
      appendRow(hMetricsList_, wide(row.first), wide(row.second), UiTextOrigin::Reported);
    int nextTop = -1;
    for (std::size_t i = 0; i < diagnostic_keys_.size(); ++i) {
      const auto& key = diagnostic_keys_[i];
      UINT state = key == focused ? LVIS_FOCUSED : 0;
      if (std::find(selected.begin(), selected.end(), key) != selected.end()) state |= LVIS_SELECTED;
      if (state) ListView_SetItemState(hMetricsList_, static_cast<int>(i), state, LVIS_FOCUSED | LVIS_SELECTED);
      if (key == top) nextTop = static_cast<int>(i);
    }
    if (nextTop >= 0 && haveTopRect) {
      ListView_EnsureVisible(hMetricsList_, nextTop, FALSE);
      RECT nextRect{};
      if (ListView_GetItemRect(hMetricsList_, nextTop, &nextRect, LVIR_BOUNDS))
        ListView_Scroll(hMetricsList_, 0, nextRect.top-oldTopRect.top);
    }
  }

  void setStatus(const std::wstring& text) {
    if (!hStatus_ || text == status_text_) return;
    status_text_ = text;
    setUiText(hStatus_, status_text_.c_str());
    // Value changes stay observable without moving keyboard focus or opening
    // a dialog. Repeated idle statuses are deduplicated to reduce AT chatter.
    NotifyWinEvent(EVENT_OBJECT_VALUECHANGE, hStatus_, OBJID_CLIENT, 0);
  }

  static bool matchText(const std::wstring& text, const std::wstring& query) {
    if (query.empty()) return true;
    // Windows invariant case-insensitive matching, not ASCII byte lowercasing.
    if (query.size() > text.size()) return false;
    for (size_t i = 0; i + query.size() <= text.size(); ++i) {
      if (CompareStringOrdinal(text.data() + i, static_cast<int>(query.size()),
                               query.data(), static_cast<int>(query.size()), TRUE) == CSTR_EQUAL)
        return true;
    }
    return false;
  }

  void renderTree() {
    rebuilding_ = true;
    search_partial_ = false;
    inspection_.invalidate();
    ListView_DeleteAllItems(hList_);
    SendMessageW(hTree_, WM_SETREDRAW, FALSE, 0);
    TreeView_DeleteAllItems(hTree_);
    hwnd_storage_.clear();
    wchar_t queryText[256]{};
    GetWindowTextW(hSearchEdit_, queryText, 256);
    const std::wstring query(queryText);
    SearchBudget budget;
    if (GetWindowTextLengthW(hSearchEdit_) >= 256) budget.partial = true;
    try {
      const auto match = [&](const Node& node) {
        if (query.empty()) return true;
        // Limit pathological label comparisons; never claim complete results
        // if a long label had to be skipped.
        bool found = false;
        for (const auto* value : {&node.label, &node.hwnd}) {
          if (value->size() > 4096) { budget.partial = true; continue; }
          if (matchText(wide(*value), query)) found = true;
        }
        return found;
      };
      for (const auto& node : displayed_tree_) {
        if (budget.remaining == 0 || hwnd_storage_.size() >= max_rendered_rows) {
          budget.partial = true;
          break;
        }
        Node retained;
        if (bounded_filter(node, retained, budget, match))
          addNode(TVI_ROOT, retained, !query.empty());
      }
      search_partial_ = search_partial_ || budget.partial;
    } catch (...) {
      TreeView_DeleteAllItems(hTree_);
      hwnd_storage_.clear();
      search_partial_ = true;
    }
    SendMessageW(hTree_, WM_SETREDRAW, TRUE, 0);
    InvalidateRect(hTree_, nullptr, TRUE);
    rebuilding_ = false;
    setStatus(window_list_feedback(!hwnd_storage_.empty(), !query.empty(), search_partial_));
  }

  void addNode(HTREEITEM parent, const Node& n, bool expand) {
    if (hwnd_storage_.size() >= max_rendered_rows) { search_partial_ = true; return; }
    TVINSERTSTRUCTW tvi = {};
    tvi.hParent = parent; tvi.hInsertAfter = TVI_LAST;
    tvi.item.mask = TVIF_TEXT | TVIF_PARAM;
    std::wstring wlabel = wide(n.label);
    if (wlabel.size() > 512) { wlabel.resize(512); wlabel += L"…"; }
    tvi.item.pszText = const_cast<LPWSTR>(wlabel.c_str());
    hwnd_storage_.push_back(n.hwnd);
    tvi.item.lParam = static_cast<LPARAM>(hwnd_storage_.size() - 1);
    HTREEITEM item = TreeView_InsertItem(hTree_, &tvi);
    if (!item) {
      hwnd_storage_.pop_back();
      search_partial_ = true;
      return; // never attach descendants to an unrelated parent
    }
    for (const auto& child : n.children) {
      if (hwnd_storage_.size() >= max_rendered_rows) { search_partial_ = true; break; }
      addNode(item, child, expand);
    }
    if (expand && !n.children.empty()) TreeView_Expand(hTree_, item, TVE_EXPAND);
  }

  LRESULT onNotify(LPARAM lParam) {
    LPNMHDR nm = (LPNMHDR)lParam;
    if (nm->hwndFrom == hTree_ && nm->code == NM_CUSTOMDRAW) return CDRF_DODEFAULT;
    if ((nm->hwndFrom == hList_ || nm->hwndFrom == hEventsList_ ||
         nm->hwndFrom == hSessList_ || nm->hwndFrom == hMetricsList_ ||
         nm->hwndFrom == hProcList_ || nm->hwndFrom == hEventLogList_) &&
        nm->code == NM_CUSTOMDRAW) return CDRF_DODEFAULT;
    if (nm->hwndFrom == hTree_ && nm->code == TVN_SELCHANGEDW && !rebuilding_) {
      const auto* notification = reinterpret_cast<LPNMTREEVIEWW>(lParam);
      ListView_DeleteAllItems(hList_);
      if (!observation_current_ || search_pending_ || !notification->itemNew.hItem) {
        inspection_.invalidate();
        return 0;
      }
      const size_t index = static_cast<size_t>(notification->itemNew.lParam);
      if (index >= hwnd_storage_.size()) {
        inspection_.invalidate();
        return 0;
      }
      inspection_.select(hwnd_storage_[index]);
      requestPendingDetails();
    }
    return 0;
  }
};

int WINAPI WinMain(HINSTANCE hInst, HINSTANCE, LPSTR, int nCmdShow) {
  // Enable per-monitor DPI awareness (Windows 10+)
  HMODULE hShcore = LoadLibraryW(L"shcore.dll");
  if (hShcore) {
    typedef HRESULT(WINAPI* SetProcessDpiAwarenessFunc)(int);
    auto setDpiAwareness = (SetProcessDpiAwarenessFunc)GetProcAddress(hShcore, "SetProcessDpiAwareness");
    if (setDpiAwareness) setDpiAwareness(2); // PROCESS_PER_MONITOR_DPI_AWARE
    FreeLibrary(hShcore);
  } else {
    SetProcessDPIAware(); // Fallback for older Windows
  }

  INITCOMMONCONTROLSEX icc = {sizeof(icc), ICC_TREEVIEW_CLASSES | ICC_LISTVIEW_CLASSES};
  InitCommonControlsEx(&icc);
  WinInspectWindow win;
  if (!win.init(hInst)) return 1;
  win.show(nCmdShow);
  MSG msg;
  BOOL retrieved;
  while ((retrieved = GetMessage(&msg, nullptr, 0, 0)) > 0) {
    if (!win.translate_accel(&msg)) {
      TranslateMessage(&msg);
      DispatchMessage(&msg);
    }
  }
  return retrieved == -1 ? 1 : 0;
}
#else
int main() { return 0; }
#endif
