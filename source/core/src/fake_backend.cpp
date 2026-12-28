// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "wininspect/fake_backend.hpp"
#include "wininspect/capture_layout.hpp"
#include "wininspect/base64.hpp"
#include <algorithm>
#include <iterator>

namespace wininspect {

  FakeBackend::FakeBackend(std::vector<FakeWindow> windows)
  {
    for (auto& w : windows)
      w_.emplace(w.hwnd, std::move(w));
  }

  void FakeBackend::set_fail_next(const std::string& method, bool should_fail)
  {
    std::lock_guard<std::mutex> lk(fail_mu_);
    if (should_fail)
      fail_next_.insert(method);
    else
      fail_next_.erase(method);
  }

  bool FakeBackend::fail_next(const std::string& method) const
  {
    std::lock_guard<std::mutex> lk(fail_mu_);
    return fail_next_.count(method) > 0;
  }

  void FakeBackend::set_config(const json::Object&)
  {
    // Fake backend doesn't currently use dynamic limits, but needs to implement the interface
  }

  void FakeBackend::set_snapshot_script(std::vector<Snapshot> snapshots)
  {
    std::lock_guard<std::mutex> lk(mu_);
    snapshot_script_ = std::move(snapshots);
    snapshot_index_ = 0;
  }

  Snapshot FakeBackend::capture_snapshot()
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (!snapshot_script_.empty()) {
      Snapshot s = snapshot_script_[snapshot_index_];
      if (snapshot_index_ + 1 < snapshot_script_.size())
        ++snapshot_index_;
      std::sort(s.top.begin(), s.top.end());
      return s;
    }
    Snapshot s;
    if (!empty_windows_) {
      for (const auto& [hwnd, w] : w_) {
        if (w.parent == 0)
          s.top.push_back(hwnd);
      }
    }
    std::sort(s.top.begin(), s.top.end());
    return s;
  }

  std::vector<hwnd_u64> FakeBackend::list_top(const Snapshot& s)
  {
    if (fail_next("window.listTop"))
      return {};
    std::lock_guard<std::mutex> lk(mu_);
    return s.top;
  }

  std::vector<hwnd_u64> FakeBackend::list_children(const Snapshot&, hwnd_u64 parent)
  {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<hwnd_u64> out;
    for (const auto& [hwnd, w] : w_)
      if (w.parent == parent)
        out.push_back(hwnd);
    std::sort(out.begin(), out.end());
    return out;
  }

  std::optional<WindowInfo> FakeBackend::get_info(const Snapshot&, hwnd_u64 hwnd)
  {
    if (fail_next("window.getInfo"))
      return std::nullopt;
    std::lock_guard<std::mutex> lk(mu_);
    if (null_results_)
      return std::nullopt;
    auto it = w_.find(hwnd);
    if (it == w_.end())
      return std::nullopt;
    const auto& fw = it->second;

    WindowInfo wi{};
    wi.hwnd = fw.hwnd;
    wi.parent = fw.parent;
    wi.owner = fw.owner;
    wi.class_name = fw.cls;
    wi.title = fw.title;
    wi.window_rect = {0, 0, 100, 100};
    wi.client_rect = {0, 0, 100, 100};
    wi.pid = 1234;
    wi.tid = 5678;
    wi.style = 0;
    wi.exstyle = 0;
    wi.visible = fw.visible;
    wi.enabled = true;
    wi.iconic = false;
    wi.zoomed = false;
    wi.process_image = "fake.exe";
    return wi;
  }

  std::optional<hwnd_u64> FakeBackend::pick_at_point(const Snapshot&, int, int, PickFlags)
  {
    // Deterministic: pick smallest top window hwnd
    auto s = capture_snapshot();
    if (s.top.empty())
      return std::nullopt;
    return s.top.front();
  }

  std::vector<WindowNode> FakeBackend::get_window_tree(const Snapshot&, hwnd_u64 root_u)
  {
    std::lock_guard<std::mutex> lk(mu_);
    std::vector<WindowNode> results;

    auto build_node = [&](auto self, hwnd_u64 h) -> WindowNode {
      WindowNode n;
      n.hwnd = h;
      auto it = w_.find(h);
      if (it != w_.end()) {
        n.title = it->second.title;
        n.class_name = it->second.cls;
      }
      for (const auto& [child_h, child_w] : w_) {
        if (child_w.parent == h) {
          n.children.push_back(self(self, child_h));
        }
      }
      return n;
    };

    if (root_u == 0) {
      for (const auto& [h, w] : w_) {
        if (w.parent == 0)
          results.push_back(build_node(build_node, h));
      }
    }
    else {
      results.push_back(build_node(build_node, root_u));
    }
    return results;
  }

  std::optional<std::pair<int, int>> FakeBackend::get_z_order(hwnd_u64 hwnd)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (w_.find(hwnd) == w_.end())
      return std::nullopt;
    return std::make_pair(0, (int)w_.size());
  }

  bool FakeBackend::highlight_window(hwnd_u64 hwnd)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("highlight_window:" + std::to_string(hwnd));
    return true;
  }

  bool FakeBackend::set_property(hwnd_u64 hwnd, const std::string& name, const std::string& value)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("set_property:" + name + "=" + value);
    return true;
  }

  bool FakeBackend::control_click(hwnd_u64 hwnd, int x, int y, int button)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("control_click:" + std::to_string(hwnd) + " at " +
                               std::to_string(x) + "," + std::to_string(y));
    return true;
  }

  bool FakeBackend::control_send(hwnd_u64 hwnd, const std::string& text)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("control_send:" + std::to_string(hwnd) + " text:" + text);
    return true;
  }

  std::optional<Color> FakeBackend::get_pixel(int, int)
  {
    return Color{255, 0, 0};
  }

  std::optional<ScreenCapture> FakeBackend::capture_screen(Rect region)
  {
    const auto layout = capture_layout(region.left, region.top, region.right, region.bottom);
    if (!layout) return std::nullopt;
    return ScreenCapture{static_cast<int>(layout->width), static_cast<int>(layout->height),
                         base64::encode(blank_capture_bmp(*layout))};
  }

  std::optional<std::pair<int, int>> FakeBackend::pixel_search(Rect, Color, int)
  {
    return std::make_pair(50, 50);
  }

  DesktopInfo FakeBackend::get_desktop_info()
  {
    return {1920, 1080, 96, 96, 1.0};
  }

  std::vector<ProcessInfo> FakeBackend::list_processes()
  {
    return {{1234, "fake.exe", "C:\\fake.exe"}};
  }

  bool FakeBackend::kill_process(uint32_t pid)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("kill_process:" + std::to_string(pid));
    return true;
  }

  ProcessExecResult FakeBackend::execute_process(const std::string&, const std::string&)
  {
    ProcessExecResult result;
    result.pid = 1; // synthetic identity; never a native process claim
    result.stdout_str = "fake output";
    result.exit_code = 0;
    result.status = ProcessExecStatus::Completed;
    result.started = result.completed = result.output_complete = true;
    result.cleanup_verified = result.exit_code_observed = true;
    return result;
  }

  std::optional<FileInfo> FakeBackend::get_file_info(const std::string& path)
  {
    return FileInfo{path, 1024, false, "2026-02-19"};
  }

  std::optional<std::string> FakeBackend::read_file_content(const std::string&)
  {
    return "fake content";
  }

  std::vector<hwnd_u64> FakeBackend::find_windows_regex(const std::string&, const std::string&)
  {
    return {0x1234};
  }

  std::optional<RegistryKeyInfo> FakeBackend::reg_read(const std::string& path)
  {
    return RegistryKeyInfo{path, {"SubKey1"}, {{"TestValue", "SZ", "TestData"}}};
  }

  bool FakeBackend::reg_write(const std::string& path, const RegistryValue& val)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("reg_write:" + path + "\\" + val.name + "=" + val.data);
    return true;
  }

  bool FakeBackend::reg_delete(const std::string& path, const std::string& value_name)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("reg_delete:" + path + " val:" + value_name);
    return true;
  }

  bool FakeBackend::reg_subscribe(const std::string& path)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("reg_subscribe:" + path);
    return true;
  }

  std::optional<std::string> FakeBackend::clipboard_read()
  {
    return "fake clipboard";
  }
  bool FakeBackend::clipboard_write(const std::string& text)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("clipboard_write:" + text);
    return true;
  }

  std::vector<ServiceInfo> FakeBackend::service_list()
  {
    return {{"FakeSvc", "Fake Service", "RUNNING"}};
  }
  std::string FakeBackend::service_status(const std::string&)
  {
    return "RUNNING";
  }
  bool FakeBackend::service_control(const std::string& name, const std::string& action)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("service_control:" + name + " " + action);
    return true;
  }

  std::vector<EnvVar> FakeBackend::env_get_all()
  {
    return {{"PATH", "C:\\fake"}};
  }
  bool FakeBackend::env_set(const std::string& name, const std::string& value)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("env_set:" + name + "=" + value);
    return true;
  }

  std::vector<DriveInfo> FakeBackend::wine_get_drives()
  {
    return {{"C", "C:\\", "Fixed"}};
  }
  std::vector<std::string> FakeBackend::wine_get_overrides()
  {
    return {"d3d11=native"};
  }

  bool FakeBackend::sync_check_mutex(const std::string&)
  {
    return true;
  }
  bool FakeBackend::sync_create_mutex(const std::string& name, bool)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("create_mutex:" + name);
    return true;
  }

  std::optional<MemoryRegion> FakeBackend::mem_read(uint32_t pid, uint64_t addr, size_t)
  {
    return MemoryRegion{addr, "ZmFrZSBtZW1vcnk="}; // "fake memory"
  }

  bool FakeBackend::mem_write(uint32_t pid, uint64_t addr, const std::vector<uint8_t>&)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("mem_write:" + std::to_string(pid) + "@" + std::to_string(addr));
    return true;
  }

  std::optional<ImageMatchResult> FakeBackend::image_match(Rect, const std::vector<uint8_t>&)
  {
    return ImageMatchResult{10, 10, 1.0};
  }

  bool FakeBackend::poll_local_input()
  {
    // FakeBackend returns false — no local input in tests unless explicitly set
    return false;
  }

  bool FakeBackend::input_hook_enable(bool enabled)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back(std::string("input_hook:") + (enabled ? "on" : "off"));
    return true;
  }

  EnsureResult FakeBackend::ensure_visible(hwnd_u64 hwnd, bool visible)
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = w_.find(hwnd);
    if (it == w_.end())
      return {false};
    bool changed = (it->second.visible != visible);
    it->second.visible = visible;
    return {changed};
  }

  EnsureResult FakeBackend::ensure_foreground(hwnd_u64 hwnd)
  {
    std::lock_guard<std::mutex> lk(mu_);
    bool changed = (foreground_ != hwnd);
    foreground_ = hwnd;
    return {changed};
  }

  bool FakeBackend::move_window(hwnd_u64, int, int)
  {
    return true;
  }

  bool FakeBackend::resize_window(hwnd_u64, int, int)
  {
    return true;
  }

  bool FakeBackend::post_message(hwnd_u64, uint32_t, uint64_t, uint64_t)
  {
    return true; // Mock success
  }

  bool FakeBackend::send_input(const std::vector<uint8_t>&)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("send_input");
    return true;
  }

  bool FakeBackend::send_mouse_click(int x, int y, int button)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("mouse_click:" + std::to_string(x) + "," + std::to_string(y) + "," +
                               std::to_string(button));
    return true;
  }

  bool FakeBackend::mouse_drag(int, int, int, int, int, int)
  {
    return true;
  }

  bool FakeBackend::send_key_press(int vk)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("key_press:" + std::to_string(vk));
    return true;
  }

  bool FakeBackend::send_text(const std::string& text)
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.push_back("text:" + text);
    return true;
  }

  bool FakeBackend::send_hotkey(const std::string&)
  {
    return true;
  }

  // The fake epoch simulates *window identity*, not UI-tree contents.
  // It increments only on explicit simulated target turnover.
  static std::string fake_ui_epoch(hwnd_u64 hwnd, std::uint64_t generation)
  {
    return "v1:fake:" + std::to_string(hwnd) + ":" + std::to_string(generation);
  }

  UIInspectResult FakeBackend::inspect_ui_elements(hwnd_u64 parent)
  {
    std::lock_guard<std::mutex> lk(mu_);
    auto it = ui_elements_.find(parent);
    if (it == ui_elements_.end())
      return {};
    const auto generation = ui_target_generation_[parent];
    return {fake_ui_epoch(parent, generation), it->second, true};
  }

  // Count up to two so duplicate AutomationIds cannot be turned into a
  // nondeterministic first-match action.
  static int fake_match_count(const std::vector<UIElementInfo>& elements,
                              const std::string& id)
  {
    int matches = 0;
    for (const auto& el : elements) {
      if (el.automation_id == id)
        ++matches;
      if (matches >= 2)
        return 2;
      matches += fake_match_count(el.children, id);
      if (matches >= 2)
        return 2;
    }
    return matches;
  }

  UIInvokeResult FakeBackend::invoke_ui_element(hwnd_u64 hwnd,
                                                const std::string& automation_id,
                                                const std::string& expected_target_epoch)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (automation_id.empty())
      return {UIInvokeStatus::InvalidSelector};
    const auto it = ui_elements_.find(hwnd);
    if (it == ui_elements_.end())
      return {UIInvokeStatus::TargetUnavailable};
    if (expected_target_epoch != fake_ui_epoch(hwnd, ui_target_generation_[hwnd]))
      return {UIInvokeStatus::StaleTarget};
    const int matches = fake_match_count(it->second, automation_id);
    if (!matches)
      return {UIInvokeStatus::NotFound};
    if (matches > 1)
      return {UIInvokeStatus::Ambiguous};
    injected_events_.push_back("invoke_ui_element:" + automation_id);
    // Synthetic provider may report failure after touching the control.
    // The request remains non-repeatable until an independent observation.
    if (fail_next("ui.invoke.post_action"))
      return {UIInvokeStatus::OutcomeUnknown};
    return {UIInvokeStatus::Invoked};
  }

  Capabilities FakeBackend::get_capabilities()
  {
    if (custom_caps_)
      return *custom_caps_;
    Capabilities caps;
    caps.os = "windows 10 (fake)";
    caps.is_wine = false;
    caps.arch = "x64";
    caps.win_major = 10;
    caps.win_minor = 0;
    caps.win_build = 19041;
    caps.uia_available = true;
    caps.clipboard_available = true;
    caps.registry_writable = true;
    caps.service_manager = true;
    caps.process_memory = true;
    caps.input_injection = true;
    caps.window_highlight = true;
    caps.dxgi_capture = false; // DXGI not available in fake backend
    caps.pipe_available = true;
    return caps;
  }

  json::Object FakeBackend::get_env_metadata()
  {
    auto caps = get_capabilities();
    json::Object o;
    o["os"] = caps.os;
    o["is_wine"] = caps.is_wine;
    o["arch"] = caps.arch;

    json::Object diag;
    diag["uia"] = caps.uia_available;
    diag["clipboard"] = caps.clipboard_available;
    diag["registry_write"] = caps.registry_writable;
    diag["service_manager"] = caps.service_manager;
    diag["input_injection"] = caps.input_injection;
    diag["window_highlight"] = caps.window_highlight;
    diag["pipe_available"] = caps.pipe_available;
    o["features"] = diag;

    return o;
  }

  InstanceIdentity FakeBackend::get_instance_identity()
  {
    InstanceIdentity id;
    id.uuid = "00000000-0000-4000-8000-000000000000";
    id.name = "test";
    id.hostname = "testhost";
    return id;
  }

  update::UpdateInfo FakeBackend::check_for_update()
  {
    update::UpdateInfo info;
    info.current_version = std::string(WININSPECT_VERSION);
    info.error = "update check not available in fake backend";
    return info;
  }

  std::string FakeBackend::download_update(const std::string&, const std::string&)
  {
    return {};
  }

  void FakeBackend::add_fake_ui_element(hwnd_u64 parent, const UIElementInfo& info)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (ui_target_generation_[parent] == 0)
      ui_target_generation_[parent] = 1;
    ui_elements_[parent].push_back(info);
  }

  void FakeBackend::advance_fake_ui_target(hwnd_u64 parent)
  {
    std::lock_guard<std::mutex> lk(mu_);
    if (ui_target_generation_[parent] > 0)
      ++ui_target_generation_[parent];
  }

  std::vector<std::string> FakeBackend::get_injected_events() const
  {
    std::lock_guard<std::mutex> lk(mu_);
    return injected_events_;
  }

  void FakeBackend::clear_injected_events()
  {
    std::lock_guard<std::mutex> lk(mu_);
    injected_events_.clear();
  }

  std::vector<Event> FakeBackend::poll_events(const Snapshot& old_snap,
                                              const Snapshot& new_snap)
  {
    // Synthetic snapshot delta only; no live WinEvent assertion or target trust.
    std::vector<hwnd_u64> before = old_snap.top;
    std::vector<hwnd_u64> after = new_snap.top;
    std::sort(before.begin(), before.end());
    std::sort(after.begin(), after.end());
    std::vector<hwnd_u64> appeared, disappeared;
    std::set_difference(after.begin(), after.end(), before.begin(), before.end(),
                        std::back_inserter(appeared));
    std::set_difference(before.begin(), before.end(), after.begin(), after.end(),
                        std::back_inserter(disappeared));
    std::vector<Event> events;
    for (const auto hwnd : appeared)
      events.push_back(Event{0, "window.created", hwnd, ""});
    for (const auto hwnd : disappeared)
      events.push_back(Event{0, "window.destroyed", hwnd, ""});
    return events;
  }

} // namespace wininspect
