#pragma once

#include <chrono>
#include <filesystem>
#include <string>

#include "trofeo/log.hpp"

namespace trofeo {

// Runtime settings shared by the final daemon and the sensor layer. This struct
// intentionally contains plain values only: no file handles, no USB handles, and
// no callbacks. That makes it safe to copy into helper classes like LinuxSensors.
struct Config {
  // How often a new metric sample is rendered and sent. The same frame also
  // acts as a keepalive for the Trofeo, whose firmware may revert if it stops
  // receiving frames.
  std::chrono::milliseconds refresh_interval{1500};

  // Dry-run renders exactly one JPEG to disk and never opens USB. Use it while
  // adjusting layout or while developing on a machine without the LCD attached.
  bool dry_run{false};
  std::filesystem::path preview_path{"trofeo-frame.jpg"};

  // Future NVML wiring can pin GPU order by UUID. That is more reliable than
  // assuming NVIDIA index 0/1 never changes after driver or PCI changes.
  std::string gpu0_uuid{};
  std::string gpu1_uuid{};

  // Runtime logging. Default is info to keep normal service logs readable.
  // Use --log-level debug/trace while bringing up hardware.
  LogLevel log_level = LogLevel::info;
  // Empty path means "stderr only". A non-empty path appends the same log lines
  // to a persistent file for debugging outside systemd/journalctl.
  std::filesystem::path log_file{};
};

// Minimal argument parser. This project is deliberately small enough that a
// full CLI framework would add more machinery than value.
Config parse_args(int argc, char** argv);

}  // namespace trofeo
