#include "trofeo/config.hpp"
#include "trofeo/dashboard.hpp"
#include "trofeo/jpeg_encoder.hpp"
#include "trofeo/linux_sensors.hpp"
#include "trofeo/log.hpp"
#include "trofeo/trofeo_ly.hpp"

#include <atomic>
#include <chrono>
#include <csignal>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <thread>

namespace {

// The signal handler only flips an atomic flag. That is deliberate: doing I/O,
// allocating memory, or touching libusb inside a POSIX signal handler is unsafe.
// The main loop sees this flag and exits normally.
std::atomic_bool g_running{true};

void on_signal(int) {
  g_running = false;
}

// Dry-run mode writes exactly the JPEG that would have been sent to the LCD.
// This is the fastest way to inspect layout and rotation before touching USB.
void write_file(const std::filesystem::path& path,
                const std::vector<std::uint8_t>& bytes) {
  std::ofstream out(path, std::ios::binary);
  out.write(reinterpret_cast<const char*>(bytes.data()),
            static_cast<std::streamsize>(bytes.size()));
}

}  // namespace

int main(int argc, char** argv) {
  try {
    // Install process-level stop hooks before doing any hardware work. The
    // signal handler itself stays tiny; cleanup happens after the loop exits.
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);

    // Parse runtime settings first so logging can be configured before the
    // sensor and USB objects start doing useful work.
    trofeo::Config config = trofeo::parse_args(argc, argv);
    trofeo::Logger::instance().set_level(config.log_level);
    if (!config.log_file.empty()) {
      trofeo::Logger::instance().set_file(config.log_file);
    }
    trofeo::log_info("starting trofeo-dashboard");

    // LinuxSensors owns all host telemetry, including optional external GPUs.
    // It returns a MetricsSnapshot, which is the only data shape the renderer
    // understands. Keeping this boundary narrow prevents sensor quirks from
    // leaking into drawing or USB code.
    trofeo::LinuxSensors sensors(config);

    // TrofeoLyDevice owns libusb and the 0416:5408 LY protocol. It receives a
    // complete JPEG frame and handles the chunking/ACK details internally.
    trofeo::TrofeoLyDevice device;

    // In dry-run mode we never open the USB device. This lets you build and
    // render on any machine, including a laptop without the Trofeo attached.
    if (!config.dry_run && !device.connect()) {
      trofeo::log_error("initial Trofeo connection failed");
      return 2;
    }

    while (g_running) {
      // One loop iteration equals one displayed frame:
      //   1. read current machine state
      //   2. render text dashboard to pixels
      //   3. JPEG encode the 1920x462 native frame
      //   4. send that JPEG over the LY USB protocol
      const auto metrics = sensors.read();
      const auto image = trofeo::render_dashboard(metrics);
      const auto jpeg = trofeo::encode_jpeg(image);
      trofeo::log_debug(std::format(
          "rendered frame {}x{} -> {} JPEG bytes",
          image.width, image.height, jpeg.size()));

      if (config.dry_run) {
        // Dry-run intentionally stops after one frame. Repeated preview output
        // is handled by trofeo-render-preview, which uses fake changing data.
        write_file(config.preview_path, jpeg);
        trofeo::log_info(std::format(
            "wrote preview {} ({} bytes)", config.preview_path.string(), jpeg.size()));
        break;
      }

      // Any failed frame send is treated as a stale USB handle / unplug /
      // permission problem. The simple recovery policy is close, wait briefly,
      // reconnect, and continue. This mirrors the practical behavior needed
      // after sleep/resume or a USB replug.
      if (!device.send_frame(jpeg)) {
        trofeo::log_warn("frame send failed; reconnecting");
        device.close();
        std::this_thread::sleep_for(std::chrono::seconds(1));
        if (!device.connect()) {
          // Keep the daemon alive after a failed reconnect. A later loop can
          // recover if the USB device appears again.
          trofeo::log_error("reconnect attempt failed");
        }
      }

      // The Trofeo/Bulk-style firmware can fall back to its built-in logo if it
      // stops receiving frames for a few seconds. Keeping the interval modest
      // makes the last frame act as a keepalive even when metric values barely
      // change.
      std::this_thread::sleep_for(config.refresh_interval);
    }

    trofeo::log_info("stopping trofeo-dashboard");
    return 0;
  } catch (const std::exception& e) {
    // Catch all expected runtime failures at the top level so systemd receives
    // a clear log line instead of a process abort with no context.
    trofeo::log_error(std::format("fatal: {}", e.what()));
    return 1;
  }
}
