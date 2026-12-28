#pragma once
// SPDX-License-Identifier: PolyForm-NC-1.0.0
// Copyright (c) 2026 Mark E. DeYoung

#include <stdexcept>
#include <string_view>

namespace wininspect_gui {

// Presentation failures are local, fixed vocabulary. Never expose arbitrary
// daemon messages, exception text, target titles or request payloads as advice.
enum class ObservationFailure {
  None, DaemonUnavailable, AccessDenied, IncompatibleDaemon, InvalidResponse,
  OutcomeUnknown, SnapshotExpired, CapacityUnavailable, InvalidRequest,
  Cancelled, Unexpected
};

class ObservationError : public std::runtime_error {
public:
  explicit ObservationError(ObservationFailure failure)
      : std::runtime_error("WinInspect observation failed"), failure_(failure) {}
  ObservationFailure failure() const noexcept { return failure_; }
private:
  ObservationFailure failure_;
};

inline ObservationFailure reported_observation_failure(std::string_view code) noexcept {
  // Called only after validating a complete, correlated daemon error envelope.
  if (code == "E_PROTOCOL_VERSION") return ObservationFailure::IncompatibleDaemon;
  if (code == "E_ACCESS_DENIED" || code == "E_UNAUTHORIZED" || code == "E_DENIED")
    return ObservationFailure::AccessDenied;
  if (code == "E_BAD_SNAPSHOT" || code == "E_SNAPSHOT_EVICTED" || code == "E_SNAPSHOT_SCOPE")
    return ObservationFailure::SnapshotExpired;
  if (code == "E_SNAPSHOT_LIMIT" || code == "E_TOO_MANY_SESSIONS" || code == "E_RESPONSE_TOO_LARGE")
    return ObservationFailure::CapacityUnavailable;
  return ObservationFailure::Unexpected;
}

inline const wchar_t* observation_failure_message(ObservationFailure failure) noexcept {
  switch (failure) {
    case ObservationFailure::None: return L"No observation failure";
    case ObservationFailure::DaemonUnavailable:
      return L"Cannot reach the local daemon. Start it with the approved configuration, then choose Connect.";
    case ObservationFailure::AccessDenied:
      return L"Access to the daemon was refused. Check its configured permissions before connecting again.";
    case ObservationFailure::IncompatibleDaemon:
      return L"The daemon and this client are incompatible. Start the daemon from the same WinInspect package, then choose Connect.";
    case ObservationFailure::InvalidResponse:
      return L"The daemon returned an invalid observation. Check the client and daemon versions in Diagnostics.";
    case ObservationFailure::OutcomeUnknown:
      return L"The connection was interrupted or timed out. The observation was not verified. Choose Connect for a fresh snapshot.";
    case ObservationFailure::SnapshotExpired:
      return L"This snapshot is no longer available. Choose Refresh, then select the window again.";
    case ObservationFailure::CapacityUnavailable:
      return L"The daemon reached an observation limit. Wait for current observations to finish, then choose Refresh.";
    case ObservationFailure::InvalidRequest:
      return L"This client could not prepare the observation request. Open Diagnostics and report the client version.";
    case ObservationFailure::Cancelled: return L"Observation cancelled.";
    case ObservationFailure::Unexpected:
    default: return L"Observation failed. Open Diagnostics for the client and daemon details.";
  }
}

} // namespace wininspect_gui
