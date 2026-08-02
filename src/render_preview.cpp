#include <algorithm>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "trofeo/dashboard.hpp"
#include "trofeo/jpeg_encoder.hpp"
#include "trofeo/log.hpp"

namespace {

// Settings for the render-only preview app. This intentionally has no access to
// LinuxSensors or TrofeoLyDevice: it should be possible to validate layout and
// JPEG generation on a machine with no target hardware attached.
struct PreviewConfig {
  std::filesystem::path output{"trofeo-render-preview.jpg"};
  int frames = 1;
  std::uint32_t seed = 9970;
  int jpeg_quality = 88;
  trofeo::LogLevel log_level = trofeo::LogLevel::info;
};

[[nodiscard]] std::string_view require_value(int& index,
                                             int argc,
                                             char* argv[],
                                             std::string_view option) {
  // Every option with a following value goes through this helper so missing
  // values fail early with a message that names the bad option.
  if (index + 1 >= argc) {
    throw std::runtime_error(std::format("{} requires a value", option));
  }
  ++index;
  return argv[index];
}

[[nodiscard]] int parse_int(std::string_view value, std::string_view option) {
  // Reject partial parses. std::stoi would accept "5abc" as 5 without this
  // check, which is not useful for a diagnostic command.
  std::size_t parsed = 0;
  const auto text = std::string{value};
  const int result = std::stoi(text, &parsed);
  if (parsed != text.size()) {
    throw std::runtime_error(std::format("{} expects an integer", option));
  }
  return result;
}

[[nodiscard]] std::uint32_t parse_seed(std::string_view value) {
  // The seed controls every generated metric. Keeping it explicit makes preview
  // JPEGs reproducible, so layout changes can be compared against the same data.
  std::size_t parsed = 0;
  const auto text = std::string{value};
  const auto result = std::stoul(text, &parsed);
  if (parsed != text.size()) {
    throw std::runtime_error("--seed expects an unsigned integer");
  }
  return static_cast<std::uint32_t>(result);
}

void print_help(const char* program) {
  std::cout
      << "Usage: " << program << " [options]\n\n"
      << "Generate Trofeo dashboard JPEGs from deterministic fake metrics.\n"
      << "This does not read Linux sensors and does not talk to the USB LCD.\n\n"
      << "Options:\n"
      << "  --output PATH       Output JPEG path, default trofeo-render-preview.jpg\n"
      << "  --frames N          Number of JPEGs to generate, default 1\n"
      << "  --seed N            Random seed, default 9970\n"
      << "  --quality N         JPEG quality 1-100, default 88\n"
      << "  --log-level LEVEL   trace, debug, info, warn, error, off\n"
      << "  --help              Show this help\n\n"
      << "If --frames is greater than 1, PATH is used as a base name and files are\n"
      << "written as PATH-000.jpg, PATH-001.jpg, and so on.\n";
}

[[nodiscard]] PreviewConfig parse_args(int argc, char* argv[]) {
  PreviewConfig config;

  for (int i = 1; i < argc; ++i) {
    const auto arg = std::string_view{argv[i]};

    if (arg == "--help" || arg == "-h") {
      print_help(argv[0]);
      std::exit(0);
    }

    if (arg == "--output") {
      config.output = std::filesystem::path{require_value(i, argc, argv, arg)};
    } else if (arg == "--frames") {
      config.frames = parse_int(require_value(i, argc, argv, arg), arg);
    } else if (arg == "--seed") {
      config.seed = parse_seed(require_value(i, argc, argv, arg));
    } else if (arg == "--quality") {
      config.jpeg_quality = parse_int(require_value(i, argc, argv, arg), arg);
    } else if (arg == "--log-level") {
      config.log_level = trofeo::parse_log_level(require_value(i, argc, argv, arg));
    } else {
      throw std::runtime_error(std::format("unknown option: {}", arg));
    }
  }

  if (config.frames < 1) {
    throw std::runtime_error("--frames must be at least 1");
  }

  if (config.jpeg_quality < 1 || config.jpeg_quality > 100) {
    throw std::runtime_error("--quality must be in the range 1-100");
  }

  return config;
}

[[nodiscard]] double sample(std::mt19937& rng, double min, double max) {
  return std::uniform_real_distribution<double>{min, max}(rng);
}

[[nodiscard]] trofeo::StorageMetrics make_storage(std::mt19937& rng,
                                                  std::string label,
                                                  int frame,
                                                  double temp_bias) {
  // 4 TB NVMe devices report roughly 3.7 TB in decimal GB after formatting.
  // The small per-frame drift makes multi-frame previews visibly change without
  // making the numbers look like benchmark output.
  const auto drift = static_cast<double>(frame % 12) * 6.0;
  const auto total_gb = 3725.0;
  const auto free_gb = std::max(0.0, sample(rng, 650.0, 2800.0) - drift);
  return trofeo::StorageMetrics{
      .label = std::move(label),
      .temp_c = sample(rng, 34.0 + temp_bias, 67.0 + temp_bias),
      .free_gb = free_gb,
      .total_gb = total_gb,
      .used_pct = 100.0 * (total_gb - free_gb) / total_gb,
  };
}

[[nodiscard]] trofeo::GpuMetrics make_gpu(std::mt19937& rng,
                                          std::string label,
                                          int frame,
                                          double load_bias) {
  // Vary GPU load aggressively because high percentages produce the widest
  // value strings and are most likely to expose layout overlap.
  const auto activity = sample(rng, 0.0, 1.0);
  const auto burst = frame % 5 == 0 ? 1.0 : activity;
  const auto usage = std::min(100.0, sample(rng, 8.0, 96.0) + load_bias * burst);

  return trofeo::GpuMetrics{
      .label = std::move(label),
      .temp_c = sample(rng, 31.0, 78.0),
      .usage_pct = usage,
      .clock_mhz = sample(rng, 600.0, 2850.0),
      .power_w = sample(rng, 70.0, 455.0),
      .vram_used_gb = sample(rng, 6.0, 67.0),
      .vram_total_gb = 72.0,
  };
}

[[nodiscard]] trofeo::MetricsSnapshot make_metrics(std::mt19937& rng,
                                                   int frame) {
  // Build the exact DTO consumed by dashboard.cpp. This is the key property of
  // the preview app: fake values enter at the same boundary as real sensor
  // values, so renderer bugs reproduce without the hardware stack.
  return trofeo::MetricsSnapshot{
      .cpu =
          trofeo::CpuMetrics{
              .temp_c = sample(rng, 38.0, 82.0),
              .usage_pct = sample(rng, 6.0, 97.0),
              .clock_mhz = sample(rng, 2600.0, 5200.0),
              .power_w = sample(rng, 75.0, 350.0),
          },
      .gpu0 = make_gpu(rng, "RTX PRO 5000 #0", frame, 8.0),
      .gpu1 = make_gpu(rng, "RTX PRO 5000 #1", frame + 2, 3.0),
      .gpu2 = make_gpu(rng, "RTX PRO 5000 #2", frame + 4, 5.0),
      .nvme0 = make_storage(rng, "T705", frame, 0.0),
      .nvme1 = make_storage(rng, "T710", frame + 4, -2.0),
      .ups =
          trofeo::UpsMetrics{
              .status = "ONLINE",
              .load_pct = sample(rng, 18.0, 72.0),
              .watts = sample(rng, 310.0, 1020.0),
              .runtime_min = sample(rng, 5.0, 34.0),
              .battery_pct = sample(rng, 82.0, 100.0),
          },
      .ddr5 =
          trofeo::Ddr5Metrics{
              .dimm0_c = sample(rng, 34.0, 42.0),
              .dimm1_c = sample(rng, 34.0, 42.0),
          },
  };
}

[[nodiscard]] std::filesystem::path frame_path(const std::filesystem::path& base,
                                               int frame,
                                               int total_frames) {
  // Single-frame mode writes exactly the requested path. Multi-frame mode keeps
  // the user-provided stem and adds a stable frame number before the extension.
  if (total_frames == 1) {
    return base;
  }

  const auto parent = base.parent_path();
  const auto stem = base.stem().string();
  const auto extension = base.extension().empty() ? ".jpg" : base.extension().string();
  const auto filename = std::format("{}-{:03d}{}", stem, frame, extension);
  return parent.empty() ? std::filesystem::path{filename} : parent / filename;
}

void write_bytes(const std::filesystem::path& path,
                 const std::vector<std::uint8_t>& bytes) {
  // Create parent directories so commands like
  //   --output /tmp/trofeo/previews/frame.jpg
  // work without manual setup.
  if (!path.parent_path().empty()) {
    std::filesystem::create_directories(path.parent_path());
  }

  auto output = std::ofstream{path, std::ios::binary};
  if (!output) {
    throw std::runtime_error(std::format("failed to open {}", path.string()));
  }

  output.write(reinterpret_cast<const char*>(bytes.data()),
               static_cast<std::streamsize>(bytes.size()));
  if (!output) {
    throw std::runtime_error(std::format("failed to write {}", path.string()));
  }
}

}  // namespace

int main(int argc, char* argv[]) {
  try {
    const auto config = parse_args(argc, argv);
    trofeo::Logger::instance().set_level(config.log_level);

    auto rng = std::mt19937{config.seed};
    trofeo::log_info(std::format(
        "render preview start: frames={} seed={} quality={} native={}x{}",
        config.frames,
        config.seed,
        config.jpeg_quality,
        trofeo::kNativeWidth,
        trofeo::kNativeHeight));

    for (int frame = 0; frame < config.frames; ++frame) {
      // Same production pipeline minus sensors and USB:
      // fake MetricsSnapshot -> Cairo RGBA image -> TurboJPEG bytes -> file.
      const auto metrics = make_metrics(rng, frame);
      const auto image = trofeo::render_dashboard(metrics);
      const auto jpeg = trofeo::encode_jpeg(image, config.jpeg_quality);
      const auto output = frame_path(config.output, frame, config.frames);
      write_bytes(output, jpeg);

      trofeo::log_info(std::format("wrote {} bytes to {}",
                                   jpeg.size(),
                                   output.string()));
    }

    return 0;
  } catch (const std::exception& error) {
    trofeo::log_error(error.what());
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}
