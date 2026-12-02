#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace trofeo {

// The Trofeo Vision 9.16 firmware wants a landscape JPEG frame. Your physical
// plan is to mount the panel vertically, so the software draws in a portrait
// coordinate system first and rotates that finished image into the landscape
// wire buffer.
//
// Logical space: what you design and reason about.
// Native space:  what the USB device receives.
constexpr int kLogicalWidth = 462;
constexpr int kLogicalHeight = 1920;
constexpr int kNativeWidth = 1920;
constexpr int kNativeHeight = 462;

// These DTOs intentionally contain only the values the renderer needs.
// Sensor collection is allowed to be messy and machine-specific; rendering
// should stay dumb and deterministic: numbers in, pixels out.
struct CpuMetrics {
  // CPU package or representative die temperature in Celsius.
  double temp_c = 0.0;
  // Total CPU utilization from /proc/stat delta, 0..100.
  double usage_pct = 0.0;
  // Average effective/current core clock in MHz.
  double clock_mhz = 0.0;
  // CPU package/socket power in watts when exposed by hwmon.
  double power_w = 0.0;
};

struct GpuMetrics {
  // Missing devices are distinct from connected devices reporting zero load.
  bool connected = false;
  bool external = false;
  std::string uuid{};
  // Human-readable model name; the renderer supplies the slot heading.
  std::string label;
  // GPU temperature in Celsius from NVML.
  double temp_c = 0.0;
  // GPU core utilization percentage from NVML.
  double usage_pct = 0.0;
  // Graphics clock in MHz from NVML.
  double clock_mhz = 0.0;
  // Board/device power draw in watts from NVML.
  double power_w = 0.0;
  // Used and total VRAM in decimal GB. The RTX PRO cards are expected to be
  // 72 GB each, but the source of truth is NVML.
  double vram_used_gb = 0.0;
  double vram_total_gb = 0.0;
};

struct StorageMetrics {
  // Short label such as T705 or T710. Keep this short because the display has a
  // fixed label column.
  std::string label;
  // NVMe controller temperature in Celsius from sysfs hwmon.
  double temp_c = 0.0;
  // Free and total filesystem capacity in decimal GB for the mounted
  // filesystem associated with this NVMe drive.
  double free_gb = 0.0;
  double total_gb = 0.0;
  // Convenience percentage derived from free/total capacity.
  double used_pct = 0.0;
};

struct UpsMetrics {
  // NUT status string such as OL, OB, or ONLINE depending on the driver.
  std::string status{"unknown"};
  // UPS load percentage reported by NUT.
  double load_pct = 0.0;
  // Estimated or reported output power in watts.
  double watts = 0.0;
  // Remaining battery runtime in minutes.
  double runtime_min = 0.0;
  // Battery charge percentage.
  double battery_pct = 0.0;
};

struct MemoryMetrics {
  // System RAM is reported in GiB, matching /proc/meminfo conversion.
  double total_gb = 0.0;
  // Used memory (total - available) in GiB.
  double used_gb = 0.0;
  // Available memory estimate from /proc/meminfo in GiB.
  double available_gb = 0.0;
};

struct Ddr5Metrics {
  // DDR5 DIMM temperatures from SPD5118 sensors (via i2c/hwmon).
  double dimm0_c = 0.0;
  double dimm1_c = 0.0;
};

struct MetricsSnapshot {
  // One complete sample of the workstation. The main loop obtains one of these,
  // renders one full frame from it, JPEG-encodes that frame, then sends it.
  CpuMetrics cpu;
  GpuMetrics gpu0;
  GpuMetrics gpu1;
  GpuMetrics gpu2;
  GpuMetrics gpu3;
  StorageMetrics nvme0;
  StorageMetrics nvme1;
  StorageMetrics nvme2;
  UpsMetrics ups;
  MemoryMetrics memory;
  Ddr5Metrics ddr5;
};

struct RgbaImage {
  // Plain RGBA pixels, 8 bits per channel. Cairo draws into its own ARGB32
  // layout; dashboard.cpp converts into this simple format before handing the
  // image to TurboJPEG.
  int width = 0;
  int height = 0;
  // Row-major pixel buffer. Offset for (x, y) is (y * width + x) * 4.
  std::vector<std::uint8_t> pixels;
};

// Render a full native-size frame. This function does not talk to USB and does
// not read sensors. Keeping it pure makes it easy to test with --dry-run.
RgbaImage render_dashboard(const MetricsSnapshot& metrics);

}  // namespace trofeo
