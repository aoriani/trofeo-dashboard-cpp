#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "trofeo/config.hpp"
#include "trofeo/dashboard.hpp"
#include "trofeo/linux_sensors.hpp"
#include "trofeo/log.hpp"

namespace {

// The sensor probe reuses the daemon's LinuxSensors class, but owns a smaller
// command line. It exists to answer "can this machine provide the numbers?"
// without involving JPEG rendering or USB display state.
struct ProbeConfig {
  trofeo::Config sensor_config;
  int samples = 1;
  std::chrono::milliseconds interval{1000};
};

[[nodiscard]] std::string_view require_value(int& index,
                                             int argc,
                                             char* argv[],
                                             std::string_view option) {
  // Keep argument validation centralized so every option has the same error
  // style when the value is missing.
  if (index + 1 >= argc) {
    throw std::runtime_error(std::format("{} requires a value", option));
  }
  ++index;
  return argv[index];
}

[[nodiscard]] int parse_int(std::string_view value, std::string_view option) {
  // Reject partially numeric values. Without the parsed-size check, "1000ms"
  // would be accepted as 1000, which hides mistakes in test commands.
  std::size_t parsed = 0;
  const auto text = std::string{value};
  const int result = std::stoi(text, &parsed);
  if (parsed != text.size()) {
    throw std::runtime_error(std::format("{} expects an integer", option));
  }
  return result;
}

void print_help(const char* program) {
  std::cout
      << "Usage: " << program << " [options]\n\n"
      << "Read Linux sensor values and print the same metric snapshot used by the\n"
      << "Trofeo dashboard daemon. This does not render JPEGs and does not touch USB.\n\n"
      << "Options:\n"
      << "  --samples N         Number of printed samples, default 1\n"
      << "  --interval-ms N     Delay between samples, default 1000\n"
      << "  --gpu0 ID           Pin dashboard GPU0 by UUID or PCI address (e.g., 'E1:00.0')\n"
      << "  --gpu1 ID           Pin dashboard GPU1 by UUID or PCI address\n"
      << "  --gpu2 ID           Pin dashboard GPU2 by UUID or PCI address\n"
      << "  --gpu3 ID           Pin the external GPU by UUID (preferred) or PCI address\n"
      << "  --log-level LEVEL   trace, debug, info, warn, error, off\n"
      << "  --help              Show this help\n\n"
      << "The probe performs one hidden warm-up read first so CPU usage has a\n"
      << "previous sample to compare against.\n";
}

[[nodiscard]] ProbeConfig parse_args(int argc, char* argv[]) {
  ProbeConfig config;

  // Use the same GPU UUID fields as the daemon Config. That makes the probe the
  // safest place to validate GPU ordering before running the service.
  for (int i = 1; i < argc; ++i) {
    const auto arg = std::string_view{argv[i]};

    if (arg == "--help" || arg == "-h") {
      print_help(argv[0]);
      std::exit(0);
    }

    if (arg == "--samples") {
      config.samples = parse_int(require_value(i, argc, argv, arg), arg);
    } else if (arg == "--interval-ms") {
      config.interval = std::chrono::milliseconds{
          parse_int(require_value(i, argc, argv, arg), arg)};
    } else if (arg == "--gpu0") {
      config.sensor_config.gpu0_id = std::string{require_value(i, argc, argv, arg)};
    } else if (arg == "--gpu1") {
      config.sensor_config.gpu1_id = std::string{require_value(i, argc, argv, arg)};
    } else if (arg == "--gpu2") {
      config.sensor_config.gpu2_id = std::string{require_value(i, argc, argv, arg)};
    } else if (arg == "--gpu3") {
      config.sensor_config.gpu3_id = std::string{require_value(i, argc, argv, arg)};
    } else if (arg == "--log-level") {
      config.sensor_config.log_level =
          trofeo::parse_log_level(require_value(i, argc, argv, arg));
    } else {
      throw std::runtime_error(std::format("unknown option: {}", arg));
    }
  }

  if (config.samples < 1) {
    throw std::runtime_error("--samples must be at least 1");
  }
  if (config.interval.count() < 100) {
    throw std::runtime_error("--interval-ms must be at least 100");
  }

  return config;
}

[[nodiscard]] std::string label_or(std::string_view label,
                                   std::string_view fallback) {
  return label.empty() ? std::string{fallback} : std::string{label};
}

void print_metric(std::string_view name, double value, std::string_view unit) {
  // Most missing hardware paths currently report 0. Keep the raw number visible
  // instead of hiding it so the target-machine agent can distinguish "missing"
  // from "present but idle" by cross-checking logs and system files.
  std::cout << std::format("  {:<14} {:>8.1f} {}\n", name, value, unit);
}

void print_snapshot(const trofeo::MetricsSnapshot& metrics, int index) {
  // Print the DTO exactly as the renderer sees it. If a value is wrong here,
  // the bug is in sensor discovery/mapping, not Cairo layout or USB transfer.
  std::cout << std::format("\nSample {}\n", index);

  std::cout << "CPU\n";
  print_metric("temp", metrics.cpu.temp_c, "C");
  print_metric("usage", metrics.cpu.usage_pct, "%");
  print_metric("clock", metrics.cpu.clock_mhz, "MHz");
  print_metric("power", metrics.cpu.power_w, "W");

  const auto print_gpu = [](std::string_view fallback,
                            const trofeo::GpuMetrics& gpu) {
    std::cout << std::format("{} ({})\n", fallback, label_or(gpu.label, "missing"));
    if (!gpu.connected) {
      std::cout << "  No connection\n";
      return;
    }
    std::cout << std::format("  uuid           {}\n", gpu.uuid);
    print_metric("temp", gpu.temp_c, "C");
    print_metric("usage", gpu.usage_pct, "%");
    print_metric("clock", gpu.clock_mhz, "MHz");
    print_metric("power", gpu.power_w, "W");
    std::cout << std::format("  {:<14} {:>8.1f} / {:.1f} GB\n",
                             "vram",
                             gpu.vram_used_gb,
                             gpu.vram_total_gb);
  };
  print_gpu("GPU0", metrics.gpu0);
  print_gpu("GPU1", metrics.gpu1);
  print_gpu("GPU2", metrics.gpu2);
  print_gpu(metrics.gpu3.external ? "GPU3 EXTERNAL" : "GPU3", metrics.gpu3);

  const auto print_storage = [](std::string_view fallback,
    const trofeo::StorageMetrics& storage) {
    std::cout << std::format("{} ({})\n", fallback, label_or(storage.label, "missing"));
    print_metric("temp", storage.temp_c, "C");
    // Free/total is more actionable for this workstation than instantaneous
    // throughput because the display is a status panel, not a benchmark graph.
    print_metric("free", storage.free_gb, "GB");
    print_metric("total", storage.total_gb, "GB");
    print_metric("used", storage.used_pct, "%");
  };
  print_storage("NVME0", metrics.nvme0);
  print_storage("NVME1", metrics.nvme1);
  print_storage("NVME2", metrics.nvme2);

  std::cout << std::format("UPS ({})\n", label_or(metrics.ups.status, "unknown"));
  print_metric("load", metrics.ups.load_pct, "%");
  print_metric("watts", metrics.ups.watts, "W");
  print_metric("runtime", metrics.ups.runtime_min, "min");
  print_metric("battery", metrics.ups.battery_pct, "%");

  if (metrics.memory.total_gb > 0) {
    std::cout << "MEMORY\n";
    print_metric("total", metrics.memory.total_gb, "GB");
    print_metric("used", metrics.memory.used_gb, "GB");
    print_metric("available", metrics.memory.available_gb, "GB");
  }

  if (metrics.ddr5.dimm0_c > 0 || metrics.ddr5.dimm1_c > 0) {
    std::cout << "DDR5\n";
    if (metrics.ddr5.dimm0_c > 0) print_metric("dimm0", metrics.ddr5.dimm0_c, "C");
    if (metrics.ddr5.dimm1_c > 0) print_metric("dimm1", metrics.ddr5.dimm1_c, "C");
  }

}

}  // namespace

int main(int argc, char* argv[]) {
  try {
    const auto config = parse_args(argc, argv);
    trofeo::Logger::instance().set_level(config.sensor_config.log_level);

    auto sensors = trofeo::LinuxSensors{config.sensor_config};

    // CPU usage is computed from deltas between /proc/stat samples. The first
    // read seeds the previous sample; the printed read happens after a delay so
    // usage is meaningful instead of always zero.
    trofeo::log_info("warming sensor probe");
    static_cast<void>(sensors.read());
    std::this_thread::sleep_for(config.interval);

    for (int sample = 1; sample <= config.samples; ++sample) {
      print_snapshot(sensors.read(), sample);
      if (sample < config.samples) {
        std::this_thread::sleep_for(config.interval);
      }
    }

    return 0;
  } catch (const std::exception& error) {
    trofeo::log_error(error.what());
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}
