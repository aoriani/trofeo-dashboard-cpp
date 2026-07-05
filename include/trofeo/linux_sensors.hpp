#pragma once

#include <cstdint>
#include <optional>
#include <string>

#include "trofeo/config.hpp"
#include "trofeo/dashboard.hpp"

namespace trofeo {

// Linux-only telemetry collector. This is the only class that should know about
// /proc, /sys, NVML, or upsc. The rest of the app receives a clean
// MetricsSnapshot and does not care where values came from.
class LinuxSensors {
 public:
  // Config is copied so GPU UUID pins remain stable for the lifetime of the
  // collector even if the caller later mutates its own Config object.
  explicit LinuxSensors(const Config& config);
  // Read one complete point-in-time snapshot. Some values, such as CPU usage,
  // need a previous sample and may be zero on the first call.
  MetricsSnapshot read();

  // Public so the Linux-only helper functions in linux_sensors.cpp can use the
  // small state records without becoming friends of the class. These are still
  // implementation details; callers only use read().
  struct CpuTimes {
    std::uint64_t idle = 0;
    std::uint64_t total = 0;
  };

 private:
  Config config_;
  // Previous aggregate CPU counters from /proc/stat. CPU usage is a delta, not
  // an instantaneous value, so the first read seeds this state.
  std::optional<CpuTimes> previous_cpu_;
};

}  // namespace trofeo
