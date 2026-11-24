#include "trofeo/config.hpp"

#include <cstring>
#include <iostream>
#include <stdexcept>

namespace trofeo {

Config parse_args(int argc, char** argv) {
  // Start from defaults defined in include/trofeo/config.hpp. Every argument
  // below mutates only the field it owns, which keeps command-line behavior easy
  // to audit when this is later installed as a systemd service.
  Config config;

  // Keep argument parsing boring and explicit. Every setting here maps directly
  // to one runtime behavior, so it is obvious what a systemd ExecStart line
  // changes.
  for (int i = 1; i < argc; ++i) {
    const char* arg = argv[i];
    if (std::strcmp(arg, "--dry-run") == 0) {
      // Dry-run renders once and exits. This is for testing the render/JPEG path
      // without requiring USB permissions or the Trofeo display.
      config.dry_run = true;
    } else if (std::strcmp(arg, "--preview") == 0) {
      // Output path used only by --dry-run. The normal daemon never writes
      // frames to disk; it sends them to the LCD.
      if (++i >= argc) {
        throw std::runtime_error("--preview requires a path");
      }
      config.preview_path = argv[i];
    } else if (std::strcmp(arg, "--interval-ms") == 0) {
      // Refresh interval controls both visual update rate and LCD keepalive
      // behavior. Too slow may let the controller revert to its own screen.
      if (++i >= argc) {
        throw std::runtime_error("--interval-ms requires a value");
      }
      config.refresh_interval = std::chrono::milliseconds(std::stoi(argv[i]));
    } else if (std::strcmp(arg, "--gpu0") == 0) {
      // NVML indices can change after driver/PCI changes. UUID or PCI address pinning is the
      // stable way to keep the left/right GPU panels assigned correctly.
      // Accept formats: "E1:00.0" or "0000:E1:00.0" for PCI, or full NVML UUID
      if (++i >= argc) {
        throw std::runtime_error("--gpu0 requires a UUID or PCI address");
      }
      config.gpu0_id = argv[i];
    } else if (std::strcmp(arg, "--gpu1") == 0) {
      // Same as --gpu0, but for the second workstation GPU.
      if (++i >= argc) {
        throw std::runtime_error("--gpu1 requires a UUID or PCI address");
      }
      config.gpu1_id = argv[i];
    } else if (std::strcmp(arg, "--gpu2") == 0) {
      // Same as --gpu0, but for the third workstation GPU.
      if (++i >= argc) {
        throw std::runtime_error("--gpu2 requires a UUID or PCI address");
      }
      config.gpu2_id = argv[i];
    } else if (std::strcmp(arg, "--gpu3") == 0) {
      if (++i >= argc) {
        throw std::runtime_error("--gpu3 requires a UUID or PCI address");
      }
      config.gpu3_id = argv[i];
    } else if (std::strcmp(arg, "--log-level") == 0) {
      // trace is useful for USB chunking; debug is usually enough for ordinary
      // bring-up; info is the service default.
      if (++i >= argc) {
        throw std::runtime_error("--log-level requires trace/debug/info/warn/error/off");
      }
      config.log_level = parse_log_level(argv[i]);
    } else if (std::strcmp(arg, "--log-file") == 0) {
      // Optional persistent log for target-machine debugging. stderr is always
      // used too, so systemd journal still receives the same lines.
      if (++i >= argc) {
        throw std::runtime_error("--log-file requires a path");
      }
      config.log_file = argv[i];
    } else if (std::strcmp(arg, "--help") == 0) {
      std::cout
          << "trofeo-dashboard [--dry-run] [--preview frame.jpg]\n"
          << "                 [--interval-ms 1500]\n"
          << "                 [--gpu0 <id>] [--gpu1 <id>] [--gpu2 <id>] [--gpu3 <id>]\n"
          << "                       --gpu3 pins the external GPU; missing cards show No connection\n"
          << "                       where <id> is either NVML UUID or PCI address (e.g., 'E1:00.0')\n"
          << "                 [--log-level info] [--log-file /path/to/log]\n";
      std::exit(0);
    } else {
      // Fail hard on unknown arguments. Silent typos in a systemd ExecStart line
      // are worse than refusing to start.
      throw std::runtime_error(std::string("unknown argument: ") + arg);
    }
  }

  return config;
}

}  // namespace trofeo
