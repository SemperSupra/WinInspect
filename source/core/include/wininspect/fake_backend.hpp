#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include "backend.hpp"
#include <map>
#include <set>
#include <mutex>

namespace wininspect {

  struct FakeWindow
  {
    hwnd_u64 hwnd{};
    hwnd_u64 parent{};
    hwnd_u64 owner{};
    std::string title;
    std::string cls;
    bool visible = true;
  };

  class FakeBackend final : public IBackend
  {
  public:
    explicit FakeBackend(std::vector<FakeWindow> windows);

    void set_config(const json::Object& config) override;

    Snapshot capture_snapshot() override;

    std::vector<hwnd_u64> list_top(const Snapshot& s) override;
    std::vector<hwnd_u64> list_children(const Snapshot& s, hwnd_u64 parent) override;
    std::optional<WindowInfo> get_info(const Snapshot& s, hwnd_u64 hwnd) override;
    std::optional<hwnd_u64> pick_at_point(const Snapshot& s, int x, int y,
                                          PickFlags flags) override;

    std::vector<WindowNode> get_window_tree(const Snapshot& s, hwnd_u64 root) override;
    std::optional<std::pair<int, int>> get_z_order(hwnd_u64 hwnd) override;

    EnsureResult ensure_visible(hwnd_u64 hwnd, bool visible) override;
    EnsureResult ensure_foreground(hwnd_u64 hwnd) override;
    bool move_window(hwnd_u64 hwnd, int x, int y) override;
    bool resize_window(hwnd_u64 hwnd, int width, int height) override;
    bool highlight_window(hwnd_u64 hwnd) override;
    bool set_property(hwnd_u64 hwnd, const std::string& name, const std::string& value) override;

    bool post_message(hwnd_u64 hwnd, uint32_t msg, uint64_t wparam, uint64_t lparam) override;
    bool send_input(const std::vector<uint8_t>& raw_input_data) override;

    bool send_mouse_click(int x, int y, int button) override;
    bool mouse_drag(int sx, int sy, int ex, int ey, int button, int duration_ms) override;
    bool send_key_press(int vk) override;
    bool send_text(const std::string& text) override;
    bool send_hotkey(const std::string& keys) override;

    bool control_click(hwnd_u64 hwnd, int x, int y, int button) override;
    bool control_send(hwnd_u64 hwnd, const std::string& text) override;

    std::optional<Color> get_pixel(int x, int y) override;
    std::optional<ScreenCapture> capture_screen(Rect region) override;
    std::optional<std::pair<int, int>> pixel_search(Rect region, Color target,
                                                    int variation) override;
    DesktopInfo get_desktop_info() override;

    // Process Management
    std::vector<ProcessInfo> list_processes() override;
    bool kill_process(uint32_t pid) override;
    ProcessExecResult execute_process(const std::string& cmd, const std::string& args) override;

    // File System
    std::optional<FileInfo> get_file_info(const std::string& path) override;
    std::optional<std::string> read_file_content(const std::string& path) override;

    // Advanced Discovery
    std::vector<hwnd_u64> find_windows_regex(const std::string& title_regex,
                                             const std::string& class_regex) override;

    // Registry Management
    std::optional<RegistryKeyInfo> reg_read(const std::string& path) override;
    bool reg_write(const std::string& path, const RegistryValue& val) override;
    bool reg_delete(const std::string& path, const std::string& value_name) override;
    bool reg_subscribe(const std::string& path) override;

    std::optional<std::string> clipboard_read() override;
    bool clipboard_write(const std::string& text) override;

    std::vector<ServiceInfo> service_list() override;
    std::string service_status(const std::string& name) override;
    bool service_control(const std::string& name, const std::string& action) override;

    std::vector<EnvVar> env_get_all() override;
    bool env_set(const std::string& name, const std::string& value) override;
    std::vector<DriveInfo> wine_get_drives() override;
    std::vector<std::string> wine_get_overrides() override;

    bool sync_check_mutex(const std::string& name) override;
    bool sync_create_mutex(const std::string& name, bool own) override;

    std::optional<MemoryRegion> mem_read(uint32_t pid, uint64_t address, size_t size) override;
    bool mem_write(uint32_t pid, uint64_t address, const std::vector<uint8_t>& data) override;
    std::optional<ImageMatchResult> image_match(Rect region,
                                                const std::vector<uint8_t>& sub_image_bmp) override;
    bool input_hook_enable(bool enabled) override;

    UIInspectResult inspect_ui_elements(hwnd_u64 parent) override;
    UIInvokeResult invoke_ui_element(hwnd_u64 hwnd, const std::string& automation_id,
                                     const std::string& expected_target_epoch) override;

    Capabilities get_capabilities() override;
    InstanceIdentity get_instance_identity() override;
    json::Object get_env_metadata() override;

    update::UpdateInfo check_for_update() override;
    std::string download_update(const std::string& url, const std::string& type_hint) override;

    // Test helpers
    // Reproducible snapshot timeline for bounded events.poll wait tests.
    // All accesses are serialized by mu_; no worker thread is required.
    void set_snapshot_script(std::vector<Snapshot> snapshots);
    void add_fake_ui_element(hwnd_u64 parent, const UIElementInfo& info);
    void advance_fake_ui_target(hwnd_u64 parent);
    std::vector<std::string> get_injected_events() const;
    void clear_injected_events();

    // Error injection — cause specific methods to fail for testing error paths
    void set_fail_next(const std::string& method, bool should_fail = true);
    bool fail_next(const std::string& method) const;
    void set_empty_windows(bool empty) { empty_windows_ = empty; }
    void set_null_results(bool null) { null_results_ = null; }
    void set_custom_capabilities(const Capabilities& caps) { custom_caps_ = caps; }

    std::vector<Event> poll_events(const Snapshot& old_snap, const Snapshot& new_snap) override;
    bool poll_local_input() override;

    bool start_recording(const std::string&, int, int, bool) override { return true; }
    bool stop_recording() override { return true; }

  private:
    mutable std::mutex mu_;
    std::map<hwnd_u64, FakeWindow> w_;
    hwnd_u64 foreground_ = 0;
    bool empty_windows_ = false;
    std::vector<Snapshot> snapshot_script_;
    std::size_t snapshot_index_ = 0;
    bool null_results_ = false;
    // fail_next_ set is accessed with its own mutex to avoid double-lock
    // when checked from methods that already hold mu_
    mutable std::mutex fail_mu_;
    std::set<std::string> fail_next_;
    std::optional<Capabilities> custom_caps_;

    std::map<hwnd_u64, std::vector<UIElementInfo>> ui_elements_;
    std::map<hwnd_u64, std::uint64_t> ui_target_generation_;
    std::vector<std::string> injected_events_;
  };

} // namespace wininspect
