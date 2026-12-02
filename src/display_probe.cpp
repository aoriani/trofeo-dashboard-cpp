#include <chrono>
#include <cstdlib>
#include <format>
#include <iostream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>

#include "trofeo/dashboard.hpp"
#include "trofeo/jpeg_encoder.hpp"
#include "trofeo/log.hpp"
#include "trofeo/trofeo_ly.hpp"

namespace {

// Command-line settings for the display-only probe. Keeping this separate from
// the daemon Config is intentional: this tool has no sensors, no service loop,
// and no preview file. It only verifies that the LCD can be opened and fed a
// frame through the real LY transport.
struct DisplayProbeConfig {
  bool handshake_only = false;
  int frames = 1;
  int jpeg_quality = 88;
  std::chrono::milliseconds interval{1000};
  trofeo::LogLevel log_level = trofeo::LogLevel::info;
};

[[nodiscard]] std::string_view require_value(int& index,
                                             int argc,
                                             char* argv[],
                                             std::string_view option) {
  // All options with values use the same small helper so missing arguments fail
  // consistently, for example "--frames" at the end of the command line.
  if (index + 1 >= argc) {
    throw std::runtime_error(std::format("{} requires a value", option));
  }
  ++index;
  return argv[index];
}

[[nodiscard]] int parse_int(std::string_view value, std::string_view option) {
  // std::stoi accepts prefixes like "12abc"; the parsed-size check rejects
  // those so CLI mistakes do not silently become valid settings.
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
      << "Verify Trofeo display USB communication. The probe opens the 0416:5408\n"
      << "device, performs the LY handshake, optionally sends one or more simple\n"
      << "dashboard JPEG frames, then exits.\n\n"
      << "Options:\n"
      << "  --handshake-only    Open USB and run LY handshake without sending a frame\n"
      << "  --frames N          Number of test frames to send, default 1\n"
      << "  --interval-ms N     Delay between frames, default 1000\n"
      << "  --quality N         JPEG quality 1-100, default 88\n"
      << "  --log-level LEVEL   trace, debug, info, warn, error, off\n"
      << "  --help              Show this help\n";
}

[[nodiscard]] DisplayProbeConfig parse_args(int argc, char* argv[]) {
  DisplayProbeConfig config;

  // The parser is deliberately hand-written because this project has only a few
  // tools and should stay easy to inspect on the target machine.
  for (int i = 1; i < argc; ++i) {
    const auto arg = std::string_view{argv[i]};

    if (arg == "--help" || arg == "-h") {
      print_help(argv[0]);
      std::exit(0);
    }

    if (arg == "--handshake-only") {
      config.handshake_only = true;
    } else if (arg == "--frames") {
      config.frames = parse_int(require_value(i, argc, argv, arg), arg);
    } else if (arg == "--interval-ms") {
      config.interval = std::chrono::milliseconds{
          parse_int(require_value(i, argc, argv, arg), arg)};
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
  if (config.interval.count() < 100) {
    throw std::runtime_error("--interval-ms must be at least 100");
  }
  if (config.jpeg_quality < 1 || config.jpeg_quality > 100) {
    throw std::runtime_error("--quality must be in the range 1-100");
  }

  return config;
}

[[nodiscard]] trofeo::MetricsSnapshot make_test_metrics(int frame) {
  // The display probe needs real-looking values, but must not depend on the
  // LinuxSensors collector. These deterministic values exercise all renderer
  // sections and change slightly per frame so repeated sends are visible.
  const auto step = static_cast<double>(frame % 10);
  return trofeo::MetricsSnapshot{
      .cpu =
          trofeo::CpuMetrics{
              .temp_c = 48.0 + step,
              .usage_pct = 25.0 + step * 6.0,
              .clock_mhz = 4200.0,
              .power_w = 180.0 + step * 8.0,
          },
      .gpu0 =
          trofeo::GpuMetrics{
              .connected = true,
              .label = "RTX PRO #0",
              .temp_c = 44.0 + step,
              .usage_pct = 35.0 + step * 5.0,
              .clock_mhz = 2300.0,
              .power_w = 260.0 + step * 10.0,
              .vram_used_gb = 20.0 + step,
              .vram_total_gb = 72.0,
          },
      .gpu1 =
          trofeo::GpuMetrics{
              .connected = true,
              .label = "RTX PRO #1",
              .temp_c = 42.0 + step,
              .usage_pct = 30.0 + step * 4.0,
              .clock_mhz = 2250.0,
              .power_w = 245.0 + step * 9.0,
              .vram_used_gb = 18.0 + step,
              .vram_total_gb = 72.0,
          },
      .gpu2 =
          trofeo::GpuMetrics{
              .connected = true,
              .label = "RTX PRO #2",
              .temp_c = 38.0 + step,
              .usage_pct = 20.0 + step * 2.0,
              .clock_mhz = 2150.0,
              .power_w = 210.0 + step * 7.0,
              .vram_used_gb = 14.0 + step,
              .vram_total_gb = 72.0,
          },
      .gpu3 =
          trofeo::GpuMetrics{
              .connected = true,
              .external = true,
              .label = "RTX PRO 5000",
              .temp_c = 36.0 + step,
              .usage_pct = 18.0 + step * 2.0,
              .clock_mhz = 2150.0,
              .power_w = 190.0 + step * 7.0,
              .vram_used_gb = 12.0 + step,
              .vram_total_gb = 72.0,
          },
      .nvme0 =
          trofeo::StorageMetrics{
              .label = "T705",
              .temp_c = 47.0,
              .free_gb = 1900.0 - step * 12.0,
              .total_gb = 3725.0,
              .used_pct = 49.0 + step * 0.3,
          },
      .nvme1 =
          trofeo::StorageMetrics{
              .label = "T710",
              .temp_c = 43.0,
              .free_gb = 2450.0 - step * 10.0,
              .total_gb = 3725.0,
              .used_pct = 34.0 + step * 0.3,
          },
      .nvme2 = {.label = "9100 PRO", .temp_c = 32, .free_gb = 1536, .total_gb = 1966},
      .ups =
          trofeo::UpsMetrics{
              .status = "DISPLAY TEST",
              .load_pct = 42.0,
              .watts = 650.0 + step * 15.0,
              .runtime_min = 18.0,
              .battery_pct = 96.0,
          },
      .memory = {.total_gb = 128, .used_gb = 74, .available_gb = 54},
      .ddr5 =
          trofeo::Ddr5Metrics{
              .dimm0_c = 36.0 + step * 0.5,
              .dimm1_c = 38.0 + step * 0.7,
          },
  };
}

}  // namespace

int main(int argc, char* argv[]) {
  try {
    const auto config = parse_args(argc, argv);
    trofeo::Logger::instance().set_level(config.log_level);

    // This constructor initializes libusb. connect() then opens VID/PID
    // 0416:5408, claims the interface, and performs the LY handshake.
    trofeo::log_info("opening Trofeo display");
    auto display = trofeo::TrofeoLyDevice{};
    if (!display.connect()) {
      std::cerr << "error: failed to connect to Trofeo display\n";
      return 2;
    }

    if (config.handshake_only) {
      // Useful first hardware test: if this succeeds, permissions, endpoint
      // selection, interface claiming, and handshake response validation worked.
      trofeo::log_info("handshake-only probe completed successfully");
      return 0;
    }

    for (int frame = 0; frame < config.frames; ++frame) {
      // This is the same pipeline as the daemon after sensor collection:
      // metrics -> Cairo RGBA frame -> TurboJPEG payload -> LY USB chunks.
      const auto image = trofeo::render_dashboard(make_test_metrics(frame));
      const auto jpeg = trofeo::encode_jpeg(image, config.jpeg_quality);
      trofeo::log_info(std::format("sending display test frame {} of {}: {} bytes",
                                   frame + 1,
                                   config.frames,
                                   jpeg.size()));

      if (!display.send_frame(jpeg)) {
        std::cerr << "error: failed to send frame to Trofeo display\n";
        return 3;
      }

      if (frame + 1 < config.frames) {
        std::this_thread::sleep_for(config.interval);
      }
    }

    trofeo::log_info("display probe completed successfully");
    return 0;
  } catch (const std::exception& error) {
    trofeo::log_error(error.what());
    std::cerr << "error: " << error.what() << '\n';
    return 1;
  }
}
