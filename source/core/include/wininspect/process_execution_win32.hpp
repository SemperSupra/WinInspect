#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Native adapter for process.execute only. Reuses the existing capture handle
// and ownership pattern without changing capture's fixed-image/WIC1 contract.
#ifdef _WIN32
#include "capture_process_win32.hpp"
#include "process_execution.hpp"
#include <memory>
#include <mutex>
#include <vector>

namespace wininspect::detail {
  class ProcessExecutionChild {
  public:
    uint32_t pid = 0;
    DWORD error = 0;
    const char* stage = "";

    bool launch(std::wstring command, ChildClock::time_point deadline)
    {
#ifndef PROC_THREAD_ATTRIBUTE_JOB_LIST
      (void)command; (void)deadline;
      stage = "job_attribute_unavailable";
      error = ERROR_NOT_SUPPORTED;
      return false;
#else
      auto fail = [&](const char* where) { stage = where; error = GetLastError(); return false; };
      if (ChildClock::now() >= deadline) {
        stage = "launch_deadline"; error = WAIT_TIMEOUT; return false;
      }
      job_.reset(CreateJobObjectW(nullptr, nullptr));
      if (!job_) return fail("create_job");
      JOBOBJECT_EXTENDED_LIMIT_INFORMATION limits{};
      limits.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
      if (!SetInformationJobObject(job_.get(), JobObjectExtendedLimitInformation,
                                   &limits, static_cast<DWORD>(sizeof(limits)))) return fail("job_limits");
      // No breakaway flags. Unlike the fixed capture child, an existing command
      // may create children; the owned job must observe and retire them too.
      SECURITY_ATTRIBUTES inheritable{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
      CaptureHandle out_writer, err_writer;
      HANDLE rd = nullptr, wr = nullptr;
      if (!CreatePipe(&rd, &wr, &inheritable, 0)) return fail("stdout_pipe");
      stdout_.reset(rd); out_writer.reset(wr);
      if (!CreatePipe(&rd, &wr, &inheritable, 0)) return fail("stderr_pipe");
      stderr_.reset(rd); err_writer.reset(wr);
      if (!SetHandleInformation(stdout_.get(), HANDLE_FLAG_INHERIT, 0) ||
          !SetHandleInformation(stderr_.get(), HANDLE_FLAG_INHERIT, 0)) return fail("pipe_inheritance");
      CaptureHandle input(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                      &inheritable, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
      if (!input) return fail("stdin_handle");

      SIZE_T bytes = 0;
      InitializeProcThreadAttributeList(nullptr, 2, 0, &bytes);
      if (!bytes) return fail("attribute_size");
      std::vector<unsigned char> storage(bytes);
      const auto attrs = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(storage.data());
      if (!InitializeProcThreadAttributeList(attrs, 2, 0, &bytes)) return fail("attributes");
      struct AttributesOwner {
        LPPROC_THREAD_ATTRIBUTE_LIST value;
        ~AttributesOwner() { DeleteProcThreadAttributeList(value); }
      } owner{attrs};
      HANDLE inherited[] = {input.get(), out_writer.get(), err_writer.get()};
      HANDLE jobs[] = {job_.get()};
      if (!UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                     inherited, sizeof(inherited), nullptr, nullptr) ||
          !UpdateProcThreadAttribute(attrs, 0, PROC_THREAD_ATTRIBUTE_JOB_LIST,
                                     jobs, sizeof(jobs), nullptr, nullptr)) return fail("attribute_values");
      STARTUPINFOEXW startup{};
      startup.StartupInfo.cb = sizeof(startup);
      startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES | STARTF_USESHOWWINDOW;
      startup.StartupInfo.hStdInput = input.get();
      startup.StartupInfo.hStdOutput = out_writer.get();
      startup.StartupInfo.hStdError = err_writer.get();
      startup.StartupInfo.wShowWindow = SW_HIDE;
      startup.lpAttributeList = attrs;
      PROCESS_INFORMATION process{};
      if (ChildClock::now() >= deadline) {
        stage = "launch_deadline"; error = WAIT_TIMEOUT; return false;
      }
      // Preserve the existing command-line/environment contract. Handle-list
      // inheritance restricts this launch to the three owned standard handles.
      if (!CreateProcessW(nullptr, command.data(), nullptr, nullptr, TRUE,
                          EXTENDED_STARTUPINFO_PRESENT | CREATE_SUSPENDED | CREATE_NO_WINDOW,
                          nullptr, nullptr, &startup.StartupInfo, &process)) return fail("create_process");
      process_.reset(process.hProcess);
      CaptureHandle thread(process.hThread);
      pid = process.dwProcessId;
      out_writer.reset(); err_writer.reset(); input.reset();
      BOOL assigned = FALSE;
      if (!IsProcessInJob(process_.get(), job_.get(), &assigned)) return fail("job_membership");
      if (!assigned) { stage = "job_membership"; error = ERROR_ACCESS_DENIED; return false; }
      if (ChildClock::now() >= deadline) {
        stage = "launch_deadline"; error = WAIT_TIMEOUT; return false;
      }
      const auto suspended = ResumeThread(thread.get());
      if (suspended == static_cast<DWORD>(-1)) return fail("resume_thread");
      if (suspended != 1) {
        stage = "resume_thread_state"; error = ERROR_INVALID_STATE; return false;
      }
      return true;
#endif
    }

    ChildChunk read(bool is_stderr, char* buffer, std::size_t maximum)
    {
      const auto pipe = is_stderr ? stderr_.get() : stdout_.get();
      if (!pipe || !maximum || maximum > 8192) return {ChildRead::Error, 0};
      DWORD available = 0;
      if (!PeekNamedPipe(pipe, nullptr, 0, nullptr, &available, nullptr)) {
        const auto e = GetLastError();
        if (e == ERROR_BROKEN_PIPE) return {ChildRead::End, 0};
        stage = "pipe_peek"; error = e; return {ChildRead::Error, 0};
      }
      if (!available) return {ChildRead::Idle, 0};
      DWORD count = 0;
      const auto amount = static_cast<DWORD>((std::min)(maximum, static_cast<std::size_t>(available)));
      if (!ReadFile(pipe, buffer, amount, &count, nullptr)) {
        const auto e = GetLastError();
        if (e == ERROR_BROKEN_PIPE) return {ChildRead::End, 0};
        stage = "pipe_read"; error = e; return {ChildRead::Error, 0};
      }
      return count ? ChildChunk{ChildRead::Data, count} : ChildChunk{ChildRead::End, 0};
    }

    bool exit_code(int& code)
    {
      if (!process_) return false;
      const auto wait = WaitForSingleObject(process_.get(), 0);
      if (wait == WAIT_TIMEOUT) return false;
      if (wait != WAIT_OBJECT_0) { stage = "process_wait"; error = GetLastError(); return false; }
      DWORD value = 0;
      if (!GetExitCodeProcess(process_.get(), &value)) {
        stage = "exit_code"; error = GetLastError(); return false;
      }
      code = static_cast<int>(value);
      return true;
    }

    ChildExit poll()
    {
      if (!process_) return ChildExit::Unverified;
      const auto wait = WaitForSingleObject(process_.get(), 0);
      if (wait == WAIT_TIMEOUT) return ChildExit::Running;
      if (wait != WAIT_OBJECT_0) { stage = "process_wait"; error = GetLastError(); return ChildExit::Unverified; }
      JOBOBJECT_BASIC_ACCOUNTING_INFORMATION info{};
      if (!job_ || !QueryInformationJobObject(job_.get(), JobObjectBasicAccountingInformation,
                                              &info, sizeof(info), nullptr)) {
        stage = "job_accounting"; error = GetLastError(); return ChildExit::Unverified;
      }
      if (info.ActiveProcesses) return ChildExit::Running;
      int code = -1;
      if (!exit_code(code)) return ChildExit::Unverified;
      return code == 0 ? ChildExit::Clean : ChildExit::Failed;
    }

    bool stop_and_reap(ChildClock::time_point deadline)
    {
      if (!process_) return true;
      if (!cleanup_started_) {
        cleanup_started_ = true;
        cleanup_deadline_ = deadline;
      }
      deadline = (std::min)(deadline, cleanup_deadline_);
      auto state = poll();
      if (state == ChildExit::Clean || state == ChildExit::Failed) return true;
      if (job_) (void)TerminateJobObject(job_.get(), 1);
      (void)TerminateProcess(process_.get(), 1); // owned suspended launch failure
      do {
        state = poll();
        if (state == ChildExit::Clean || state == ChildExit::Failed) return true;
        std::this_thread::sleep_until((std::min)(deadline, ChildClock::now() + std::chrono::milliseconds(2)));
      } while (ChildClock::now() < deadline);
      return false;
    }
  private:
    CaptureHandle job_, process_, stdout_, stderr_;
    bool cleanup_started_ = false;
    ChildClock::time_point cleanup_deadline_{};
  };
}

namespace wininspect {
  inline ProcessExecResult execute_process_command(std::wstring command,
      std::chrono::milliseconds operation_budget = process_operation_budget)
  {
    // One command at a time per daemon; no queue or detached waiter. Retain an
    // uncertain owned job and refuse new command admission until process restart.
    static std::mutex mutex;
    static std::unique_ptr<detail::ProcessExecutionChild> faulted;
    ProcessExecResult result;
    result.cleanup_verified = true; // this attempt has not created a process
    std::unique_lock<std::mutex> lock(mutex, std::try_to_lock);
    if (!lock.owns_lock()) {
      result.failure_stage = "busy"; result.native_error = ERROR_BUSY; return result;
    }
    if (faulted) {
      result.cleanup_verified = false;
      result.failure_stage = "prior_cleanup_unverified"; return result;
    }
    if (command.empty() || command.size() >= 32767 || command.find(L'\0') != std::wstring::npos ||
        operation_budget.count() <= 0 || operation_budget > process_operation_budget) {
      result.failure_stage = "command_or_budget"; result.native_error = ERROR_INVALID_PARAMETER; return result;
    }
    const auto deadline = ChildClock::now() + operation_budget;
    auto child = std::make_unique<detail::ProcessExecutionChild>();
    bool retired = false;
    struct RetainUnverified {
      std::unique_ptr<detail::ProcessExecutionChild>& owned;
      std::unique_ptr<detail::ProcessExecutionChild>& fault;
      bool& retired;
      ~RetainUnverified() noexcept {
        if (owned && !retired) fault = std::move(owned);
      }
    } custody{child, faulted, retired};
    bool launched = false;
    const char* exception_stage = "";
    try { launched = child->launch(std::move(command), deadline); }
    catch (...) { exception_stage = "launch_exception"; }
    result.pid = child->pid;
    result.started = child->pid != 0;
    result.cleanup_verified = false;
    if (launched) {
      try {
        result = collect_process_output(*child, std::move(result), deadline, process_cleanup_budget);
      } catch (...) {
        // No allocating diagnostics before owned-process cleanup/custody. The
        // guard retains the group even if later receipt allocation also fails.
        result = ProcessExecResult{};
        result.pid = child->pid;
        result.started = child->pid != 0;
        result.status = ProcessExecStatus::ObservationFailed;
        exception_stage = "collection_exception";
        try { result.cleanup_verified = child->stop_and_reap(ChildClock::now() + process_cleanup_budget); }
        catch (...) { result.cleanup_verified = false; }
        int code = -1;
        if (child->exit_code(code)) { result.exit_code = code; result.exit_code_observed = true; }
      }
    } else {
      if (std::string_view(child->stage) == "launch_deadline") {
        result.status = ProcessExecStatus::TimedOut;
        result.timed_out = true;
      }
      try { result.cleanup_verified = child->stop_and_reap(ChildClock::now() + process_cleanup_budget); }
      catch (...) { result.cleanup_verified = false; }
      int code = -1;
      if (child->exit_code(code)) { result.exit_code = code; result.exit_code_observed = true; }
    }
    retired = result.cleanup_verified;
    if (child->error) result.native_error = child->error;
    if (*exception_stage) result.failure_stage = exception_stage;
    else if (*child->stage) result.failure_stage = child->stage;
    return result;
  }
}
#endif
