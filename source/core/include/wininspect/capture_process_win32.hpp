#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Draft native process adapter; Windows/Wine qualification is mandatory.
// Job containment is a resource/lifetime boundary, NOT a privilege sandbox.
#ifdef _WIN32
#include "capture_child.hpp"
#include "capture_bmp.hpp"
#include "types.hpp"
#include <windows.h>
#include <charconv>
#include <memory>
#include <mutex>
#include <vector>

namespace wininspect {
  class CaptureHandle {
  public:
    CaptureHandle() = default;
    explicit CaptureHandle(HANDLE h) : handle_(h) {}
    ~CaptureHandle() { reset(); }
    CaptureHandle(const CaptureHandle&) = delete;
    CaptureHandle& operator=(const CaptureHandle&) = delete;
    HANDLE get() const { return handle_; }
    explicit operator bool() const { return handle_ && handle_ != INVALID_HANDLE_VALUE; }
    void reset(HANDLE h = nullptr) {
      if (*this) CloseHandle(handle_);
      handle_ = h;
    }
  private:
    HANDLE handle_ = nullptr;
  };

  class Win32CaptureChild {
  public:
    bool launch(const std::wstring& image, Rect region, bool dxgi, bool wine,
                ChildClock::time_point deadline)
    {
#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
      (void)image; (void)region; (void)dxgi; (void)wine; (void)deadline;
      return false; // no suspended-but-uncontained fallback
#else
      if (image.empty() || ChildClock::now() >= deadline) return false;
      job_.reset(CreateJobObjectW(nullptr, nullptr));
      if (!job_) return false;
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE |
          JOB_OBJECT_LIMIT_ACTIVE_PROCESS | JOB_OBJECT_LIMIT_JOB_MEMORY;
      limits.BasicLimitInformation.ActiveProcessLimit = 1;
      limits.JobMemoryLimit = 512ULL * 1024 * 1024; // provisional committed-memory cap
      if (!SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation, &limits,
                                   static_cast<DWORD>(sizeof(limits)))) return false;
      SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
      HANDLE read = nullptr, write = nullptr;
      if (!CreatePipe(&read, &write, &inheritable, 0)) return false;
      pipe_.reset(read);
      CaptureHandle writer(write);
      if (!SetHandleInformation(pipe_.get(), HANDLE_FLAG_INHERIT, 0)) return false;

      SIZE_T attribute_bytes = 0;
      InitializeProcThreadAttributeList(nullptr, 2, 0, &attribute_bytes);
      if (!attribute_bytes) return false;
      std::vector<unsigned char> storage(attribute_bytes);
      const auto attributes = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
      if (!InitializeProcThreadAttributeList(attributes, 2, 0, &attribute_bytes)) return false;
      struct DeleteAttributes {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~DeleteAttributes() { DeleteProcThreadAttributeList(value); }
      } cleanup{attributes};
      HANDLE inherited[] = {writer.get()};
      HANDLE jobs[] = {job_.get()};
      if (!UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inherited, sizeof(inherited), nullptr, nullptr) ||
          !UpdateProcThreadAttribute(attributes, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                     jobs, sizeof(jobs), nullptr, nullptr)) return false;

      // No arbitrary command, user-selected executable or inherited secret
      // environment. Only self image, fixed child mode, pipe and numeric extent.
      std::wstring command = L"\"" + image + L"\" --internal-capture-child-v1 " +
          std::to_wstring(reinterpret_cast<uintptr_t>(writer.get())) + L" " +
          std::to_wstring(region.left) + L" " + std::to_wstring(region.top) + L" " +
          std::to_wstring(region.right) + L" " + std::to_wstring(region.bottom) + L" " +
          (dxgi ? L"1" : L"0") + L" " + (wine ? L"1" : L"0");
      wchar_t windows[MAX_PATH]{};
      const auto length = GetWindowsDirectoryW(windows, MAX_PATH);
      if (!length || length >= MAX_PATH) return false;
      std::wstring environment = L"SystemRoot=" + std::wstring(windows);
      environment.push_back(L'\0');
      environment += L"WINDIR=" + std::wstring(windows);
      environment.push_back(L'\0');
      environment.push_back(L'\0');
      const auto slash = image.find_last_of(L"\\/");
      if (slash == std::wstring::npos) return false;
      const auto directory = image.substr(0, slash + 1);
      STARTUPINFOEXW startup{};
      startup.StartupInfo.cb = sizeof(startup);
      startup.lpAttributeList = attributes;
      PROCESS_INFORMATION process{};
      if (ChildClock::now() >= deadline ||
          !CreateProcessW(image.c_str(), command.data(), nullptr, nullptr, TRUE,
                          EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED |
                          CREATE_NO_WINDOW | CREATE_UNICODE_ENVIRONMENT,
                          environment.data(), directory.c_str(), &startup.StartupInfo, &process))
        return false;
      process_.reset(process.hProcess);
      CaptureHandle thread(process.hThread);
      writer.reset(); // only the child may retain the output writer
      BOOL assigned = FALSE;
      if (!IsProcessInJob(process_.get(), job_.get(), &assigned) || !assigned ||
          ChildClock::now() >= deadline) return false;
      return ResumeThread(thread.get()) == 1;
#endif
    }

    ChildChunk read(char* buffer, std::size_t maximum)
    {
      if (!pipe_ || !maximum || maximum > 8192) return {ChildRead::Error, 0};
      DWORD available = 0;
      if (!PeekNamedPipe(pipe_.get(), nullptr, 0, nullptr, &available, nullptr))
        return {GetLastError() == ERROR_BROKEN_PIPE ? ChildRead::End : ChildRead::Error, 0};
      if (!available) return {ChildRead::Idle, 0};
      DWORD count = 0;
      const auto wanted = static_cast<DWORD>((std::min)(maximum, static_cast<std::size_t>(available)));
      if (!ReadFile(pipe_.get(), buffer, wanted, &count, nullptr))
        return {GetLastError() == ERROR_BROKEN_PIPE ? ChildRead::End : ChildRead::Error, 0};
      return count ? ChildChunk{ChildRead::Data, count} : ChildChunk{ChildRead::End, 0};
    }

    ChildExit poll()
    {
      if (!process_) return ChildExit::Unverified;
      const auto wait = WaitForSingleObject(process_.get(), 0);
      if (wait == WAIT_TIMEOUT) return ChildExit::Running;
      if (wait != WAIT_OBJECT_0) return ChildExit::Unverified;
      JOBOBJECT_BASIC_ACCOUNTING_INFORMATION accounting{};
      if (!job_ || !QueryInformationJobObject(job_.get(), JobObjectBasicAccountingInformation,
                                              &accounting, sizeof(accounting), nullptr))
        return ChildExit::Unverified;
      if (accounting.ActiveProcesses) return ChildExit::Running;
      DWORD code = 0;
      if (!GetExitCodeProcess(process_.get(), &code)) return ChildExit::Unverified;
      return code == 0 ? ChildExit::Clean : ChildExit::Failed;
    }

    bool stop_and_reap(ChildClock::time_point deadline)
    {
      if (!process_) return true;
      auto state = poll();
      if (state == ChildExit::Clean || state == ChildExit::Failed) return true;
      // Only handles created by this launch, never caller-supplied PIDs/jobs.
      if (job_) (void)TerminateJobObject(job_.get(), 1);
      (void)TerminateProcess(process_.get(), 1); // suspended verification failure
      while (ChildClock::now() < deadline) {
        state = poll();
        if (state == ChildExit::Clean || state == ChildExit::Failed) return true;
        std::this_thread::sleep_for(std::chrono::milliseconds(2));
      }
      return false;
    }
  private:
    // Reverse destruction closes the pipe/process before the kill-on-close job.
    CaptureHandle job_, process_, pipe_;
  };

  enum class NativeCaptureOutcome { Complete, Busy, Invalid, Unavailable, Failed, TimedOut, Faulted };
  struct NativeCaptureReceipt {
    NativeCaptureOutcome outcome;
    std::optional<ScreenCapture> result;
  };

  class NativeCaptureSupervisor {
  public:
    NativeCaptureSupervisor() {
      std::vector<wchar_t> path(32768);
      const auto n = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
      if (n && n < path.size()) image_.assign(path.data(), n);
    }
    bool ready() const { return !image_.empty(); }
    NativeCaptureReceipt capture(Rect region, bool dxgi, bool wine) {
      using namespace std::chrono_literals;
      const auto deadline = ChildClock::now() + 5s;
      std::unique_lock<std::mutex> lock(mu_, std::try_to_lock);
      if (!lock.owns_lock()) return {NativeCaptureOutcome::Busy, {}};
      if (unresolved_) return {NativeCaptureOutcome::Faulted, {}};
      if (!ready()) return {NativeCaptureOutcome::Unavailable, {}};
      const auto layout = capture_layout(region.left, region.top, region.right, region.bottom);
      if (!layout) return {NativeCaptureOutcome::Invalid, {}};
      auto child = std::make_unique<Win32CaptureChild>();
      bool launched = false;
      try { launched = child->launch(image_, region, dxgi, wine, deadline); }
      catch (...) {}
      if (!launched) {
        if (!child->stop_and_reap(ChildClock::now() + 1s)) {
          unresolved_ = std::move(child);
          return {NativeCaptureOutcome::Faulted, {}};
        }
        return {NativeCaptureOutcome::Unavailable, {}};
      }
      auto receipt = collect_capture_child(*child, layout->encoded_bytes, deadline, 1s,
          [&](std::string_view encoded) { return bool(decode_capture_bmp(encoded, layout->width, layout->height)); });
      if (receipt.outcome == ChildOutcome::ContainmentUnverified) {
        unresolved_ = std::move(child); // no new process until supervised restart
        return {NativeCaptureOutcome::Faulted, {}};
      }
      if (receipt.outcome != ChildOutcome::Complete)
        return {receipt.outcome == ChildOutcome::TimedOut ? NativeCaptureOutcome::TimedOut : NativeCaptureOutcome::Failed, {}};
      return {NativeCaptureOutcome::Complete,
          ScreenCapture{static_cast<int>(layout->width), static_cast<int>(layout->height), std::move(receipt.payload)}};
    }
  private:
    std::mutex mu_;
    std::wstring image_;
    std::unique_ptr<Win32CaptureChild> unresolved_;
  };

  // Entry path is dispatched before daemon initialization. No config, sockets,
  // auth, arbitrary filesystem output or remote action APIs are opened here.
  template<class Provider>
  int capture_child_main(int argc, char** argv, Provider provider)
  {
    if (argc != 9) return 2;
    auto number = [](const char* input, auto& value) {
      const std::string_view text(input);
      const auto converted = std::from_chars(text.data(), text.data() + text.size(), value);
      return converted.ec == std::errc{} && converted.ptr == text.data() + text.size();
    };
    uintptr_t pipe = 0;
    Rect region{};
    int dxgi = 0, wine = 0;
    if (!number(argv[2], pipe) || !number(argv[3], region.left) || !number(argv[4], region.top) ||
        !number(argv[5], region.right) || !number(argv[6], region.bottom) ||
        !number(argv[7], dxgi) || !number(argv[8], wine) ||
        (dxgi != 0 && dxgi != 1) || (wine != 0 && wine != 1)) return 2;
    BOOL contained = FALSE;
    if (!IsProcessInJob(GetCurrentProcess(), nullptr, &contained) || !contained) return 2;
    CaptureHandle writer(reinterpret_cast<HANDLE>(pipe));
    DWORD flags = 0;
    if (!writer || GetFileType(writer.get()) != FILE_TYPE_PIPE ||
        !GetHandleInformation(writer.get(), &flags) || !(flags & HANDLE_FLAG_INHERIT)) return 2;
    const auto layout = capture_layout(region.left, region.top, region.right, region.bottom);
    if (!layout) return 2;
    try {
      auto result = provider(region, dxgi != 0, wine != 0);
      if (!result || result->width != static_cast<int>(layout->width) ||
          result->height != static_cast<int>(layout->height) ||
          !decode_capture_bmp(result->data_b64, layout->width, layout->height)) return 3;
      auto send = [&](std::string_view bytes) {
        std::size_t offset = 0;
        while (offset < bytes.size()) {
          DWORD written = 0;
          const auto count = static_cast<DWORD>((std::min)(bytes.size() - offset, std::size_t{65536}));
          if (!WriteFile(writer.get(), bytes.data() + offset, count, &written, nullptr) || !written)
            return false;
          offset += written;
        }
        return true;
      };
      return send("WIC1") && send(result->data_b64) ? 0 : 4;
    } catch (...) { return 3; }
  }
}
#endif
