#include "trofeo/linux_sensors.hpp"

#include "trofeo/log.hpp"

#include <dlfcn.h>
#include <sys/statvfs.h>

#include <algorithm>
#include <array>
#include <charconv>
#include <chrono>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <optional>
#include <ranges>
#include <sstream>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace trofeo {
namespace {

namespace fs = std::filesystem;

// Use decimal GB because storage vendors advertise 4 TB drives in decimal
// units, and the dashboard should visually line up with that expectation.
constexpr double kGigabyte = 1'000'000'000.0;

// Normalized filesystem capacity values used by StorageMetrics.
struct FilesystemSpace {
  double free_gb = 0.0;
  double total_gb = 0.0;
  double used_pct = 0.0;
};

std::optional<std::string> read_text(const fs::path& path) {
  // Small sysfs/procfs file reader. Missing files are normal on Linux hardware,
  // so return nullopt instead of throwing.
  std::ifstream in(path);
  if (!in) {
    return std::nullopt;
  }
  std::ostringstream ss;
  ss << in.rdbuf();
  auto out = ss.str();
  // sysfs values almost always end with a newline. Trim trailing whitespace so
  // string comparisons like hwmon name == "k10temp" work directly.
  while (!out.empty() && (out.back() == '\n' || out.back() == '\r' || out.back() == ' ')) {
    out.pop_back();
  }
  return out;
}

std::optional<double> read_double(const fs::path& path) {
  // Many sysfs numbers are plain ASCII. strtod handles integer and decimal
  // values and gives a simple failure signal through the end pointer.
  const auto text = read_text(path);
  if (!text.has_value() || text->empty()) {
    return std::nullopt;
  }
  char* end = nullptr;
  const double value = std::strtod(text->c_str(), &end);
  if (end == text->c_str()) {
    return std::nullopt;
  }
  return value;
}

std::optional<double> read_milli_value(const fs::path& path) {
  // Linux hwmon convention stores many temperatures as millidegrees Celsius.
  // Convert them immediately so all public DTOs use human units.
  if (auto value = read_double(path); value.has_value()) {
    return *value / 1000.0;
  }
  return std::nullopt;
}

std::vector<fs::path> list_dirs(const fs::path& root) {
  // Files under /sys may appear/disappear with drivers and devices. Use
  // error_code-based filesystem calls so discovery failure simply returns empty.
  std::vector<fs::path> out;
  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    return out;
  }
  for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code entry_error;
    if (it->is_directory(entry_error) && !entry_error) {
      out.push_back(it->path());
    }
  }
  // Stable ordering keeps NVMe/GPU-ish fallback behavior repeatable between
  // runs, which helps when comparing probe output.
  std::ranges::sort(out);
  return out;
}

std::vector<fs::path> list_files(const fs::path& root, std::string_view prefix) {
  // Generic "find files named temp*_input" / "power*_input" helper. Filtering
  // by prefix keeps call sites short while still letting them check suffixes.
  std::vector<fs::path> out;
  std::error_code ec;
  if (!fs::is_directory(root, ec)) {
    return out;
  }
  for (fs::directory_iterator it(root, ec), end; !ec && it != end; it.increment(ec)) {
    std::error_code entry_error;
    if (!it->is_regular_file(entry_error) || entry_error) {
      continue;
    }
    const auto name = it->path().filename().string();
    if (name.starts_with(prefix)) {
      out.push_back(it->path());
    }
  }
  std::ranges::sort(out);
  return out;
}

std::optional<LinuxSensors::CpuTimes> read_cpu_times() {
  // /proc/stat first line contains aggregate CPU counters since boot. These are
  // monotonically increasing jiffy counts, so usage must be computed as a delta
  // between two reads.
  std::ifstream in("/proc/stat");
  std::string cpu;
  std::uint64_t user = 0;
  std::uint64_t nice = 0;
  std::uint64_t system = 0;
  std::uint64_t idle = 0;
  std::uint64_t iowait = 0;
  std::uint64_t irq = 0;
  std::uint64_t softirq = 0;
  std::uint64_t steal = 0;
  if (!(in >> cpu >> user >> nice >> system >> idle >> iowait >> irq >> softirq >> steal)) {
    return std::nullopt;
  }
  if (cpu != "cpu") {
    return std::nullopt;
  }
  LinuxSensors::CpuTimes out;
  // Treat iowait as idle for dashboard usage. This is the common top-like view:
  // time not executing CPU work is not "load" for our purposes.
  out.idle = idle + iowait;
  out.total = user + nice + system + idle + iowait + irq + softirq + steal;
  return out;
}

double cpu_usage_from_delta(std::optional<LinuxSensors::CpuTimes>& previous) {
  // The first sample cannot produce a percentage because there is no prior
  // counter value. Return zero and seed the previous state.
  const auto current = read_cpu_times();
  if (!current.has_value()) {
    return 0.0;
  }
  if (!previous.has_value()) {
    previous = current;
    return 0.0;
  }
  const auto total_delta = current->total - previous->total;
  const auto idle_delta = current->idle - previous->idle;
  previous = current;
  if (total_delta == 0) {
    return 0.0;
  }
  // Clamp protects the dashboard from odd counter behavior during suspend,
  // hotplug, or virtualized environments.
  return std::clamp(100.0 * (1.0 - static_cast<double>(idle_delta) /
                                      static_cast<double>(total_delta)),
                    0.0, 100.0);
}

double average_cpu_clock_mhz() {
  // cpufreq exposes one scaling_cur_freq per CPU. Average all available cores
  // because the dashboard has room for one CPU clock number, not 64 values.
  const fs::path cpu_root{"/sys/devices/system/cpu"};
  double sum = 0.0;
  int count = 0;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(cpu_root, ec)) {
    if (ec || !entry.is_directory()) {
      continue;
    }
    const auto name = entry.path().filename().string();
    // Skip the aggregate "cpu" directory and keep numbered cpuN directories.
    if (!name.starts_with("cpu") || name.size() == 3) {
      continue;
    }
    const auto khz = read_double(entry.path() / "cpufreq/scaling_cur_freq");
    if (!khz.has_value()) {
      continue;
    }
    sum += *khz / 1000.0;
    ++count;
  }
  return count == 0 ? 0.0 : sum / static_cast<double>(count);
}

std::optional<fs::path> find_hwmon_by_name(std::initializer_list<std::string_view> names) {
  // hwmon directory numbers are not stable. The "name" file is the only robust
  // way to find k10temp/zenpower across boots and kernel versions.
  // First pass: look for the preferred name (first in the list).
  if (!names.begin()->empty()) {
    for (const auto& dir : list_dirs("/sys/class/hwmon")) {
      const auto name = read_text(dir / "name");
      if (name.has_value() && *name == *names.begin()) {
        return dir;
      }
    }
  }
  // Second pass: look for any of the fallback names.
  for (const auto& dir : list_dirs("/sys/class/hwmon")) {
    const auto name = read_text(dir / "name");
    if (!name.has_value()) {
      continue;
    }
    for (auto it = std::next(names.begin()); it != names.end(); ++it) {
      if (*name == *it) {
        return dir;
      }
    }
  }
  return std::nullopt;
}

double cpu_temp_c() {
  // AMD Threadripper temperature is usually exposed through k10temp. zenpower
  // is supported too because some Linux setups use that driver instead.
  const auto hwmon = find_hwmon_by_name({"k10temp", "zenpower"});
  if (!hwmon.has_value()) {
    return 0.0;
  }
  double best = 0.0;
  for (const auto& input : list_files(*hwmon, "temp")) {
    if (input.filename().string().find("_input") == std::string::npos) {
      continue;
    }
    if (auto temp = read_milli_value(input); temp.has_value()) {
      // Use the hottest exposed CPU temperature. For a status display, missing
      // a hot die is worse than showing a slightly conservative maximum.
      best = std::max(best, *temp);
    }
  }
  return best;
}

double cpu_power_w() {
  // CPU package power is not guaranteed on every TRX50/kernel combination. If
  // no power*_input file exists, return 0 and let the probe reveal that gap.
  // AMD Threadripper exposes power through amd_hsmp_hwmon, which must be checked
  // before k10temp/zenpower since find_hwmon_by_name returns on first match.
  const auto hwmon = find_hwmon_by_name({"amd_hsmp_hwmon", "k10temp", "zenpower"});
  if (!hwmon.has_value()) {
    return 0.0;
  }
  for (const auto& input : list_files(*hwmon, "power")) {
    if (input.filename().string().find("_input") == std::string::npos) {
      continue;
    }
    if (auto microwatts = read_double(input); microwatts.has_value()) {
      return *microwatts / 1'000'000.0;
    }
  }
  return 0.0;
}

struct NvmlGpu {
  // Private raw NVML DTO. It includes UUID and PCI info because GPU ordering may be pinned
  // before values are converted into public GpuMetrics.
  std::string label;
  std::string uuid;
  std::string pci_bus;
  unsigned int index = 0;
  double temp_c = 0.0;
  double usage_pct = 0.0;
  double clock_mhz = 0.0;
  double power_w = 0.0;
  double vram_used_gb = 0.0;
  double vram_total_gb = 0.0;
};

class NvmlRuntime {
 public:
  NvmlRuntime() = default;

  bool ensure_ready() {
    if (ready_) return true;
    // Load NVML at runtime instead of linking to it. That keeps this project
    // buildable on systems without NVIDIA headers/libs, while still using NVML
    // when the driver provides libnvidia-ml.so.1 on the target workstation.
    if (lib_ == nullptr) lib_ = dlopen("libnvidia-ml.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (lib_ == nullptr) {
      log_debug("NVML unavailable; GPUs disconnected, retrying next sample");
      return false;
    }

    // Resolve only the symbols the dashboard needs. If any are unavailable,
    // mark NVML unusable and keep the rest of the app running.
    init_ = symbol<InitFn>("nvmlInit_v2");
    shutdown_ = symbol<ShutdownFn>("nvmlShutdown");
    get_count_ = symbol<GetCountFn>("nvmlDeviceGetCount_v2");
    get_handle_ = symbol<GetHandleFn>("nvmlDeviceGetHandleByIndex_v2");
    get_name_ = symbol<GetNameFn>("nvmlDeviceGetName");
    get_uuid_ = symbol<GetUuidFn>("nvmlDeviceGetUUID");
    get_temp_ = symbol<GetTemperatureFn>("nvmlDeviceGetTemperature");
    get_util_ = symbol<GetUtilizationFn>("nvmlDeviceGetUtilizationRates");
    get_clock_ = symbol<GetClockFn>("nvmlDeviceGetClockInfo");
    get_power_ = symbol<GetPowerFn>("nvmlDeviceGetPowerUsage");
    get_memory_ = symbol<GetMemoryFn>("nvmlDeviceGetMemoryInfo");
    get_pci_ = symbol<GetPciFn>("nvmlDeviceGetPciInfo_v3");
    if (!(init_ && shutdown_ && get_count_ && get_handle_ && get_name_ && get_uuid_ &&
          get_temp_ && get_util_ && get_clock_ && get_power_ && get_memory_)) {
      log_debug("NVML symbols incomplete; GPUs disconnected");
      return false;
    }

    // nvmlInit_v2 may fail if the driver is not loaded or permissions are not
    // right. The sensor probe will show No connection in that case.
    if (init_() != 0) {
      log_debug("NVML initialization failed; retrying next sample");
      return false;
    }
    ready_ = true;
    return true;
  }

  ~NvmlRuntime() {
    // Balance nvmlInit_v2 and dlopen. This only runs at process shutdown because
    // nvml_runtime() uses one static NvmlRuntime.
    if (ready_ && shutdown_ != nullptr) {
      shutdown_();
    }
    if (lib_ != nullptr) {
      dlclose(lib_);
    }
  }

  NvmlRuntime(const NvmlRuntime&) = delete;
  NvmlRuntime& operator=(const NvmlRuntime&) = delete;

  std::vector<NvmlGpu> read_all() {
    // Return an empty vector on NVML failure. Callers already have fallback GPU
    // labels, so missing NVML does not crash the dashboard.
    std::vector<NvmlGpu> out;
    if (!ensure_ready()) {
      return out;
    }
    unsigned int count = 0;
    if (get_count_(&count) != 0) {
      log_debug("NVML enumeration failed; reconnecting next sample");
      reset();
      return out;
    }
    bool reconnect = false;
    for (unsigned int i = 0; i < count; ++i) {
      // NVML index order is used only as fallback. UUID pinning is preferred for
      // cards that may change enumeration order.
      void* device = nullptr;
      if (get_handle_(i, &device) != 0 || device == nullptr) {
        reconnect = true;
        continue;
      }
      NvmlGpu gpu;
      gpu.index = i;
      gpu.label = std::format("GPU {}", i);

      std::array<char, 128> name{};
      std::array<char, 96> uuid{};
      // A stale NVML handle may remain after unplugging. Successful identity
      // reads distinguish a usable card from a cached enumeration entry.
      if (get_name_(device, name.data(), name.size()) != 0 ||
          get_uuid_(device, uuid.data(), uuid.size()) != 0 || uuid[0] == '\0') {
        reconnect = true;
        continue;
      }
      if (name[0] != '\0') gpu.label = name.data();
      gpu.uuid = uuid.data();

      PciInfo pci{};
      if (get_pci_ && get_pci_(device, &pci) == 0) {
        gpu.pci_bus = pci.bus_id;
      }
      bool lost = false;
      const auto readable = [&](int rc) {
        // NVML_ERROR_GPU_IS_LOST / RESET_REQUIRED / UNKNOWN. Unsupported
        // individual sensors can still return zero on an otherwise live card.
        if (rc == 15 || rc == 16 || rc == 999) lost = true;
        return rc == 0;
      };

      unsigned int temp = 0;
      // NVML temperature sensor 0 is the standard GPU core temperature.
      if (readable(get_temp_(device, 0, &temp))) {
        gpu.temp_c = temp;
      }
      Utilization util{};
      // Only GPU core utilization is displayed. Memory controller utilization is
      // not currently worth a line on the small LCD.
      if (readable(get_util_(device, &util))) {
        gpu.usage_pct = util.gpu;
      }
      unsigned int clock = 0;
      // Clock type 0 corresponds to graphics clock for the NVML versions this
      // dashboard targets.
      if (readable(get_clock_(device, 0, &clock))) {
        gpu.clock_mhz = clock;
      }
      unsigned int milliwatts = 0;
      // NVML reports power in milliwatts; display wants watts.
      if (readable(get_power_(device, &milliwatts))) {
        gpu.power_w = static_cast<double>(milliwatts) / 1000.0;
      }
      Memory memory{};
      // Convert bytes to decimal GB for consistency with GPU marketing capacity.
      if (readable(get_memory_(device, &memory))) {
        gpu.vram_used_gb = static_cast<double>(memory.used) / 1'000'000'000.0;
        gpu.vram_total_gb = static_cast<double>(memory.total) / 1'000'000'000.0;
      }
      if (lost) {
        reconnect = true;
        continue;
      }
      out.push_back(std::move(gpu));
    }
    if (reconnect) reset();
    return out;
  }

  // Re-enumerate on the next sample after a configured card disappears.
  void reset() {
    if (ready_) shutdown_();
    ready_ = false;
  }

 private:
  // ABI of nvmlPciInfo_t for nvmlDeviceGetPciInfo_v3. Keep NVML optional at
  // build time while respecting the full legacy prefix and modern bus ID.
  struct PciInfo {
    char bus_id_legacy[16];
    unsigned int domain, bus, device, device_id, subsystem_id;
    char bus_id[32];
  };
  static_assert(sizeof(PciInfo) == 68);
  using GetPciFn = int (*)(void*, PciInfo*);
  GetPciFn get_pci_ = nullptr;

  struct Utilization {
    unsigned int gpu = 0;
    unsigned int memory = 0;
  };

  struct Memory {
    unsigned long long total = 0;
    unsigned long long free = 0;
    unsigned long long used = 0;
  };

  using InitFn = int (*)();
  using ShutdownFn = int (*)();
  using GetCountFn = int (*)(unsigned int*);
  using GetHandleFn = int (*)(unsigned int, void**);
  using GetNameFn = int (*)(void*, char*, unsigned int);
  using GetUuidFn = int (*)(void*, char*, unsigned int);
  using GetTemperatureFn = int (*)(void*, unsigned int, unsigned int*);
  using GetUtilizationFn = int (*)(void*, Utilization*);
  using GetClockFn = int (*)(void*, unsigned int, unsigned int*);
  using GetPowerFn = int (*)(void*, unsigned int*);
  using GetMemoryFn = int (*)(void*, Memory*);

  template <typename T>
  T symbol(const char* name) {
    // dlsym returns void*. The typed aliases above keep the rest of the code
    // readable once the symbol is resolved.
    return reinterpret_cast<T>(dlsym(lib_, name));
  }

  void* lib_ = nullptr;
  bool ready_ = false;
  InitFn init_ = nullptr;
  ShutdownFn shutdown_ = nullptr;
  GetCountFn get_count_ = nullptr;
  GetHandleFn get_handle_ = nullptr;
  GetNameFn get_name_ = nullptr;
  GetUuidFn get_uuid_ = nullptr;
  GetTemperatureFn get_temp_ = nullptr;
  GetUtilizationFn get_util_ = nullptr;
  GetClockFn get_clock_ = nullptr;
  GetPowerFn get_power_ = nullptr;
  GetMemoryFn get_memory_ = nullptr;
};

NvmlRuntime& nvml_runtime() {
  // Reuse NVML while healthy; reset on lost devices or a missing external pin
  // so the next sample can discover a newly available card.
  static NvmlRuntime nvml;
  return nvml;
}

// Parse both short and domain-qualified addresses, preserving nonzero PCI
// domains and treating hex letters case-insensitively. NVML uses eight domain
// digits; lspci commonly uses four.
std::optional<std::array<unsigned int, 4>> parse_pci_address(std::string_view value) {
  std::array<unsigned int, 4> result{};
  const auto first = value.find(':');
  const auto last = value.rfind(':');
  const auto dot = value.find('.');
  if (first == value.npos || dot == value.npos || dot <= last) return std::nullopt;
  const auto hex = [](std::string_view part, unsigned int& out) {
    if (part.empty()) return false;
    const auto [ptr, ec] = std::from_chars(part.data(), part.data() + part.size(), out, 16);
    return ec == std::errc{} && ptr == part.data() + part.size();
  };
  if (first != last && !hex(value.substr(0, first), result[0])) return std::nullopt;
  const auto bus_start = first == last ? 0 : first + 1;
  if (!hex(value.substr(bus_start, last - bus_start), result[1]) ||
      !hex(value.substr(last + 1, dot - last - 1), result[2]) ||
      !hex(value.substr(dot + 1), result[3]) ||
      result[1] > 255 || result[2] > 31 || result[3] > 7) return std::nullopt;
  return result;
}

bool matches_pci_address(const std::string& address, std::string_view target) {
  const auto left = parse_pci_address(address);
  const auto right = parse_pci_address(target);
  return left && right && *left == *right;
}

// Match GPU by either UUID or PCI address.
bool matches_gpu_id(const NvmlGpu& gpu, std::string_view target_id) {
  if (target_id.empty()) return false;

  // First try exact UUID match
  if (!gpu.uuid.empty() && gpu.uuid == target_id) {
    return true;
  }

  // Try PCI address match
  if (!gpu.pci_bus.empty()) {
    return matches_pci_address(gpu.pci_bus, target_id);
  }

  return false;
}

GpuMetrics pick_gpu(const std::vector<NvmlGpu>& gpus, const std::string& id, std::size_t index) {
  // Prefer ID selection when configured. The ID can be either an NVML UUID or a PCI address.
  // This protects the dashboard from NVIDIA index reordering after driver updates.
  const NvmlGpu* chosen = nullptr;

  if (!id.empty()) {
    for (const auto& gpu : gpus) {
      if (matches_gpu_id(gpu, id)) {
        chosen = &gpu;
        break;
      }
    }
    if (chosen == nullptr) {
      // Never substitute another card when the external GPU is absent.
      return {.label = std::format("GPU {}", index)};
    }
  }

  if (id.empty()) {
    for (const auto& gpu : gpus) {
      if (gpu.index == index) { chosen = &gpu; break; }
    }
  }

  if (chosen == nullptr) {
    // Return a labeled-but-empty GPU so the renderer still shows a stable panel.
    return {.label = std::format("GPU {}", index)};
  }

  return {
      .connected = true,
      .uuid = chosen->uuid,
      .label = chosen->label,
      .temp_c = chosen->temp_c,
      .usage_pct = chosen->usage_pct,
      .clock_mhz = chosen->clock_mhz,
      .power_w = chosen->power_w,
      .vram_used_gb = chosen->vram_used_gb,
      .vram_total_gb = chosen->vram_total_gb,
  };
}

std::vector<std::string> nvme_block_devices() {
  // Discover NVMe namespaces from /sys/block. Names look like nvme0n1; partition
  // names like nvme0n1p1 are not entries here, which is what we want.
  std::vector<std::string> names;
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator("/sys/block", ec)) {
    if (ec) {
      break;
    }
    const auto name = entry.path().filename().string();
    if (name.starts_with("nvme") && name.find('n') != std::string::npos) {
      names.push_back(name);
    }
  }
  std::ranges::sort(names);
  return names;
}

double nvme_temp_c(const std::string& block_name) {
  // Convert namespace name nvme0n1 to controller name nvme0.
  const auto ns_marker = block_name.find('n', 4);
  const auto controller = ns_marker == std::string::npos
      ? block_name
      : block_name.substr(0, ns_marker);

  // The hwmon path under /sys/class/nvme/<controller> is a symlink named "hwmonN"
  // pointing to the actual hwmon device. We need to discover which hwmonN belongs
  // to this controller by matching names or scanning all candidates.
  const fs::path controller_root = fs::path{"/sys/class/nvme"} / controller;
  double best = 0.0;

  // Find all hwmon* subdirectories under the NVMe controller and check for temp files.
  std::error_code ec;
  for (const auto& entry : fs::directory_iterator(controller_root, ec)) {
    if (ec || !entry.is_directory()) {
      continue;
    }
    const auto name = entry.path().filename().string();
    // Look for hwmon0, hwmon1, etc. subdirectories or a symlink named "hwmon*"
    if (!name.starts_with("hwmon")) {
      continue;
    }

    // Check for temp*_input files directly in this hwmon directory.
    for (const auto& input : list_files(entry.path(), "temp")) {
      const auto fname = input.filename().string();
      if (fname.find("_input") == std::string::npos) {
        continue;
      }
      if (auto temp = read_milli_value(input); temp.has_value()) {
        best = std::max(best, *temp);
      }
    }
  }
  return best;
}

std::string decode_mountinfo_path(std::string value) {
  // Linux mountinfo escapes spaces and a few other bytes as octal sequences,
  // for example "\040". Decode enough to make statvfs work for normal paths.
  std::string out;
  for (std::size_t i = 0; i < value.size(); ++i) {
    if (value[i] == '\\' && i + 3 < value.size() &&
        std::isdigit(static_cast<unsigned char>(value[i + 1])) &&
        std::isdigit(static_cast<unsigned char>(value[i + 2])) &&
        std::isdigit(static_cast<unsigned char>(value[i + 3]))) {
      const int decoded = (value[i + 1] - '0') * 64 +
                          (value[i + 2] - '0') * 8 +
                          (value[i + 3] - '0');
      out.push_back(static_cast<char>(decoded));
      i += 3;
    } else {
      out.push_back(value[i]);
    }
  }
  return out;
}

std::optional<FilesystemSpace> filesystem_space(const fs::path& mount_point) {
  struct statvfs vfs {};
  if (statvfs(mount_point.c_str(), &vfs) != 0 || vfs.f_blocks == 0) {
    return std::nullopt;
  }

  // f_bavail is what an unprivileged process can actually use. That is more
  // useful on the dashboard than root-reserved free blocks.
  const auto total = static_cast<double>(vfs.f_blocks) *
                     static_cast<double>(vfs.f_frsize);
  const auto free = static_cast<double>(vfs.f_bavail) *
                    static_cast<double>(vfs.f_frsize);
  const auto used_pct = total > 0.0 ? 100.0 * (total - free) / total : 0.0;
  return FilesystemSpace{
      .free_gb = free / kGigabyte,
      .total_gb = total / kGigabyte,
      .used_pct = used_pct,
  };
}

bool mount_source_matches_nvme(std::string_view source,
                               std::string_view block_name) {
  const auto device = std::string{"/dev/"} + std::string{block_name};
  return source == device || source.starts_with(device + "p");
}

FilesystemSpace nvme_filesystem_space(const std::string& block_name) {
  // NVMe capacity cannot be read from the controller alone in a way that maps
  // cleanly to "free space" for the user. Free space belongs to mounted
  // filesystems, so this function walks Linux mountinfo and finds filesystems
  // whose source device is this NVMe namespace or one of its partitions.
  std::ifstream in("/proc/self/mountinfo");
  if (!in) {
    return {};
  }

  FilesystemSpace best;
  std::string line;
  while (std::getline(in, line)) {
    const auto separator = line.find(" - ");
    if (separator == std::string::npos) {
      continue;
    }

    // mountinfo has two halves separated by " - ". The left half contains the
    // mount point. The right half contains filesystem type and source device.
    // See proc_pid_mountinfo(5) for the exact field layout.
    std::istringstream left(line.substr(0, separator));
    std::string id;
    std::string parent;
    std::string major_minor;
    std::string root;
    std::string mount_point;
    if (!(left >> id >> parent >> major_minor >> root >> mount_point)) {
      continue;
    }

    std::istringstream right(line.substr(separator + 3));
    std::string filesystem_type;
    std::string source;
    if (!(right >> filesystem_type >> source)) {
      continue;
    }

    if (!mount_source_matches_nvme(source, block_name)) {
      continue;
    }

    // A drive may have several mounted partitions. For the dashboard, pick the
    // largest matching filesystem as the representative free/total value. This
    // is a pragmatic default until the target machine maps T705/T710 precisely.
    const auto space = filesystem_space(decode_mountinfo_path(mount_point));
    if (space.has_value() && space->total_gb > best.total_gb) {
      best = *space;
    }
  }

  return best;
}

StorageMetrics read_nvme(
    const std::string& block_name,
    const std::string& label) {
  // Keep temperature and capacity discovery independent: temperature comes from
  // the NVMe controller hwmon path, while free/total comes from mounted
  // filesystems. Either side may be unavailable during target bring-up.
  const auto space = nvme_filesystem_space(block_name);
  return {
      .label = label,
      .temp_c = nvme_temp_c(block_name),
      .free_gb = space.free_gb,
      .total_gb = space.total_gb,
      .used_pct = space.used_pct,
  };
}

std::string run_command(const std::string& command) {
  // NUT is exposed through the upsc command-line client on many systems. Using
  // popen keeps the dashboard independent from libupsclient while still letting
  // the target machine report UPS status.
  std::array<char, 256> buffer{};
  std::string output;
  FILE* pipe = popen(command.c_str(), "r");
  if (pipe == nullptr) {
    return output;
  }
  while (fgets(buffer.data(), static_cast<int>(buffer.size()), pipe) != nullptr) {
    output += buffer.data();
  }
  // Ignore the exit status for now. An empty output is enough for callers to
  // treat UPS data as unavailable.
  pclose(pipe);
  return output;
}

std::unordered_map<std::string, std::string> parse_upsc(const std::string& text) {
  // upsc emits "key: value" lines. Store them in a map so read_ups() can pick
  // the fields that matter and gracefully ignore driver-specific extras.
  std::unordered_map<std::string, std::string> values;
  std::istringstream ss(text);
  std::string line;
  while (std::getline(ss, line)) {
    const auto pos = line.find(':');
    if (pos == std::string::npos) {
      continue;
    }
    auto key = line.substr(0, pos);
    auto value = line.substr(pos + 1);
    // upsc values normally have one space after the colon.
    while (!value.empty() && value.front() == ' ') {
      value.erase(value.begin());
    }
    values.emplace(std::move(key), std::move(value));
  }
  return values;
}

double map_double(const std::unordered_map<std::string, std::string>& map, std::string_view key) {
  // Missing or non-numeric NUT fields become 0.0 so probe output makes gaps
  // obvious without throwing exceptions from the daemon loop.
  const auto it = map.find(std::string(key));
  if (it == map.end()) {
    return 0.0;
  }
  char* end = nullptr;
  const auto value = std::strtod(it->second.c_str(), &end);
  return end == it->second.c_str() ? 0.0 : value;
}

UpsMetrics read_ups() {
  // NUT names are site-specific. `upsc -l` lists them; use the first one as a
  // practical default for this one-machine daemon.
  const auto names = run_command("upsc -l 2>/dev/null");
  std::istringstream name_stream(names);
  std::string name;
  if (!(name_stream >> name)) {
    return {};
  }
  const auto values = parse_upsc(run_command("upsc " + name + " 2>/dev/null"));
  if (values.empty()) {
    return {};
  }

  UpsMetrics ups;
  if (auto it = values.find("ups.status"); it != values.end()) {
    // Preserve the driver's exact status string. Different NUT drivers use
    // slightly different values, and seeing the raw string helps calibration.
    ups.status = it->second;
  }
  // These field names are common for CyberPower/NUT, but the target-machine
  // probe output will confirm what the PR1500RTXL2UC actually exposes.
  ups.load_pct = map_double(values, "ups.load");
  ups.battery_pct = map_double(values, "battery.charge");
  // NUT reports runtime in seconds; the dashboard displays minutes.
  ups.runtime_min = map_double(values, "battery.runtime") / 60.0;
  ups.watts = map_double(values, "ups.realpower");
  if (ups.watts == 0.0) {
    // Some drivers expose apparent/real power under ups.power instead.
    ups.watts = map_double(values, "ups.power");
  }
  if (ups.watts == 0.0) {
    // Last-resort estimate: nominal real power multiplied by UPS load.
    const auto nominal = map_double(values, "ups.realpower.nominal");
    if (nominal > 0.0 && ups.load_pct > 0.0) {
      ups.watts = nominal * ups.load_pct / 100.0;
    }
  }
  return ups;
}

MemoryMetrics read_memory() {
  MemoryMetrics mem{};

  std::ifstream in("/proc/meminfo");
  if (!in) {
    return mem;
  }

  std::uint64_t total_kb = 0, available_kb = 0;
  std::string line;

  while (std::getline(in, line)) {
    if (line.starts_with("MemTotal:")) {
      std::istringstream iss(line.substr(9));
      iss >> total_kb;
    } else if (line.starts_with("MemAvailable:")) {
      std::istringstream iss(line.substr(13));
      iss >> available_kb;
    }
  }

  const double k_kibibyte = 1024.0;
  const double k_gigabyte = 1'073'741'824.0;

  mem.total_gb = static_cast<double>(total_kb) * k_kibibyte / k_gigabyte;
  mem.available_gb = static_cast<double>(available_kb) * k_kibibyte / k_gigabyte;
  mem.used_gb = mem.total_gb - mem.available_gb;

  return mem;
}

std::string read_nvme_label(const std::string& block_name) {
  // Read model from /sys/block/<block_name>/device/model (e.g., "CT4000T710SSD8")
  const auto path = fs::path{"/sys/block"} / block_name / "device" / "model";
  if (auto model = read_text(path); model.has_value()) {
    // Keep known model labels short enough for the LCD.
    if (model->find("9100 PRO") != std::string::npos) {
      return "9100 PRO";
    }
    if (model->find("T710") != std::string::npos) {
      return "T710";
    }
    if (model->find("T705") != std::string::npos) {
      return "T705";
    }
  }
  return block_name;
}

// Read DDR5 DIMM temperatures from SPD5118 sensors via hwmon.
struct Ddr5Metrics read_ddr5() {
  Ddr5Metrics ddr{};

  // Find all spd5118 hwmon devices under /sys/class/hwmon/
  std::size_t found = 0;

  // GPU unplug can remove unrelated hwmon entries during this scan.
  for (const auto& directory : list_dirs("/sys/class/hwmon")) {
    const auto name_path = directory / "name";
    if (auto name = read_text(name_path); name.has_value() && *name == "spd5118") {
      // Found an spd5118 hwmon device - read temp1_input from it.
      const auto temp_path = directory / "temp1_input";
      if (auto temp_milli = read_milli_value(temp_path); temp_milli.has_value()) {
        if (found == 0) ddr.dimm0_c = *temp_milli;
        else if (found == 1) ddr.dimm1_c = *temp_milli;
        found++;
      }
    }
  }

  return ddr;
}

}  // namespace

LinuxSensors::LinuxSensors(const Config& config) : config_(config) {}

MetricsSnapshot LinuxSensors::read() {
  // Build the DTO in one place so all executables use identical sensor mapping:
  // the daemon, sensor probe, and future tests should see the same values.
  MetricsSnapshot m;

  // CPU values come from mixed Linux sources: /proc/stat for utilization,
  // cpufreq for clock, and hwmon for temperature/power.
  m.cpu = {
      .temp_c = cpu_temp_c(),
      .usage_pct = cpu_usage_from_delta(previous_cpu_),
      .clock_mhz = average_cpu_clock_mhz(),
      .power_w = cpu_power_w(),
  };

  // NVML discovery returns every NVIDIA GPU. Pick the four dashboard cards by
  // ID (PCI address or UUID) when configured, otherwise by current NVML index.
  auto& nvml = nvml_runtime();
  const auto gpus = nvml.read_all();

  // Priority: gpuX_id takes precedence over gpuX_uuid for backwards compatibility.
  m.gpu0 = pick_gpu(gpus, !config_.gpu0_id.empty() ? config_.gpu0_id : config_.gpu0_uuid, 0);
  m.gpu1 = pick_gpu(gpus, !config_.gpu1_id.empty() ? config_.gpu1_id : config_.gpu1_uuid, 1);
  m.gpu2 = pick_gpu(gpus, !config_.gpu2_id.empty() ? config_.gpu2_id : config_.gpu2_uuid, 2);
  m.gpu3 = pick_gpu(gpus, config_.gpu3_id, 3);
  m.gpu3.external = !config_.gpu3_id.empty();
  if (m.gpu3.external && !m.gpu3.connected) nvml.reset();

  // Read up to three NVMe namespaces, labeled by model when recognized.
  const auto nvmes = nvme_block_devices();
  if (!nvmes.empty()) {
    m.nvme0 = read_nvme(nvmes[0], read_nvme_label(nvmes[0]));
  }
  if (nvmes.size() > 1) {
    m.nvme1 = read_nvme(nvmes[1], read_nvme_label(nvmes[1]));
  }

  if (nvmes.size() > 2) {
    m.nvme2 = read_nvme(nvmes[2], read_nvme_label(nvmes[2]));
  }

  // UPS is optional. If NUT/upsc is not configured, this returns the default
  // unknown/zero metrics and the dashboard still renders.
  m.ups = read_ups();

  // System memory from /proc/meminfo.
  m.memory = read_memory();

  // DDR5 DIMM temperatures from SPD5118 sensors (if present).
  m.ddr5 = read_ddr5();

  // Trace summary is intentionally short so high-frequency logs remain readable
  // while still showing whether each subsystem is producing non-zero data.
  log_trace(std::format(
      "metrics cpu={:.0f}C/{:.0f}% gpu0={:.0f}C/{:.0f}% gpu1={:.0f}C/{:.0f}% gpu2={:.0f}C/{:.0f}% "
      "gpu3={} {:.0f}C/{:.0f}% nvme0={:.0f}C nvme1={:.0f}C nvme2={:.0f}C ups={} {:.0f}W",
      m.cpu.temp_c, m.cpu.usage_pct,
      m.gpu0.temp_c, m.gpu0.usage_pct,
      m.gpu1.temp_c, m.gpu1.usage_pct,
      m.gpu2.temp_c, m.gpu2.usage_pct,
      m.gpu3.connected ? "connected" : "No connection", m.gpu3.temp_c, m.gpu3.usage_pct,
      m.nvme0.temp_c, m.nvme1.temp_c, m.nvme2.temp_c,
      m.ups.status, m.ups.watts));
  return m;
}

std::string nvme_label_from_model(const std::string& block_name) {
  (void)block_name;  // Unused - placeholder for future T705/T710 mapping.
  return "";
}

}  // namespace trofeo
