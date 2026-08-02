#include "trofeo/dashboard.hpp"

#include <cairo.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <stdexcept>
#include <string>

namespace trofeo {
namespace {

// This renderer is intentionally immediate-mode: every frame is redrawn from
// scratch into a Cairo image surface. That is simpler than keeping widget state
// and is fast enough for a small LCD refreshed every second or two.
using SurfacePtr = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using CairoPtr = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;

// Cairo reports many failures lazily through a status code rather than by
// throwing. Check after creating key objects so failures are explicit.
void check_status(cairo_status_t status, const char* context) {
  // Cairo functions often return an object even if creation failed. The status
  // check turns those lazy errors into normal C++ exceptions with context.
  if (status != CAIRO_STATUS_SUCCESS) {
    throw std::runtime_error(std::string(context) + ": " + cairo_status_to_string(status));
  }
}

// Small printf-style helper for dashboard values. This keeps the drawing code
// readable without pulling in a formatting dependency.
std::string fmt(const char* pattern, double value) {
  // std::format is great for general formatting, but printf-style "%.0f" is
  // compact for display values and keeps the layout code easy to scan.
  char buf[128];
  std::snprintf(buf, sizeof(buf), pattern, value);
  return std::string(buf);
}

// The rest of the renderer thinks in 0-255 RGB values because that is easier to
// tune by hand. Cairo expects normalized 0.0-1.0 values.
void set_rgb(cairo_t* cr, double r, double g, double b) {
  // Use RGB, not RGBA, for most text. The final image is JPEG, so transparency
  // gives no real benefit for foreground glyphs.
  cairo_set_source_rgb(cr, r / 255.0, g / 255.0, b / 255.0);
}

// Draw a single text run. This deliberately uses Cairo's toy text API for now:
// simple, dependency-light, and enough for a fixed dashboard. If you later want
// better font fallback/shaping, replace this with PangoCairo.
void text(cairo_t* cr, double x, double y, const std::string& value,
          double size, bool bold = false) {
  // Cairo positions text at the baseline, not the top-left corner. All y values
  // in this file were chosen with that baseline behavior in mind.
  cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                         bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
  cairo_set_font_size(cr, size);
  cairo_move_to(cr, x, y);
  cairo_show_text(cr, value.c_str());
}

// A panel is just a translucent rectangle plus a heading. No gradients or
// effects: the goal is readable machine status, not a fancy theme engine.
void panel(cairo_t* cr, double y, double height, const char* title, double r, double g, double b) {
  // Panel geometry is fixed-width because the LCD has a fixed physical size.
  // The 18 px margin gives a little breathing room after rotation/JPEG scaling.
  cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, 0.18);
  cairo_rectangle(cr, 18, y, kLogicalWidth - 36, height);
  cairo_fill(cr);
  set_rgb(cr, r, g, b);
  text(cr, 34, y + 48, title, 34, true);
}


// Draw a label/value pair using standard font sizes.
void metric(cairo_t* cr, double x, double y, const char* label,
            const std::string& value) {
  // Values start at x + 142. That spacing is the key layout constraint: labels
  // should stay short enough that they never collide with the value column.
  set_rgb(cr, 156, 168, 184);
  text(cr, x, y, label, 24, false);
  set_rgb(cr, 242, 246, 252);
  text(cr, x + 142, y, value.c_str(), 26, true);
}

// Convert NUT UPS status codes to human-readable strings.
std::string ups_status_human(const std::string& raw) {
  // Common NUT status values: https://networkupstools.org/docs/developer-guide.chunked/ar01s04.html
  if (raw == "OL") return "On Line";
  if (raw == "OB") return "On Battery";
  if (raw == "OVER") return "Overload";
  if (raw == "LB") return "Low Battery";
  if (raw == "HB") return "High Battery";
  if (raw == "RB") return "Replace Battery";
  if (raw == "CHRG") return "Charging";
  if (raw == "BYPASS") return "On Bypass";
  if (raw == "CAL") return "Calibration";
  if (raw == "OFF") return "Off Line";
  if (raw == "UNKNOWN" || raw.empty()) return "Unknown";
  // Fallback: show as-is for unrecognized codes.
  return raw;
}

// Simplify GPU name like "NVIDIA RTX PRO 5000 72GB Blackwell" → "RTX 5000".
std::string simplify_gpu_name(const std::string& full) {
  // Look for RTX <series> pattern and extract it.
  if (auto pos = full.find("RTX"); pos != std::string::npos) {
    auto end = full.find(" ", pos + 3);
    if (end == std::string::npos) {
      return "RTX";  // No series found after RTX, just show RTX.
    }
    std::string series = full.substr(pos + 4, end - pos - 4);
    // Remove non-numeric suffixes like PRO.
    if (series.find("PRO") != std::string::npos) {
      series.erase(series.find("PRO"), 3);
      while (!series.empty() && !std::isdigit(static_cast<unsigned char>(series.back()))) {
        series.pop_back();
      }
    }
    // Now find the model number (digits after RTX).
    auto num_start = end;
    while (num_start < full.size() && !std::isdigit(static_cast<unsigned char>(full[num_start]))) {
      ++num_start;
    }
    if (num_start >= full.size()) {
      return "RTX";  // No number found.
    }
    auto num_end = num_start + 1;
    while (num_end < full.size() && std::isdigit(static_cast<unsigned char>(full[num_end]))) {
      ++num_end;
    }
    std::string model_num = full.substr(num_start, num_end - num_start);
    return "RTX " + model_num;
  }
  // Fallback: truncate if too long.
  if (full.size() > 16) {
    return full.substr(0, 14) + "...";
  }
  return full;
}

// Shared GPU panel renderer with larger fonts for better readability.
void gpu_panel(cairo_t* cr, double y, const GpuMetrics& gpu,
               const char* fallback, double r, double g, double b) {
  // Show simplified GPU name like "RTX 5000" instead of full model string.
  std::string short_title = gpu.label.empty() ? fallback : simplify_gpu_name(gpu.label);

  cairo_set_source_rgba(cr, r / 255.0, g / 255.0, b / 255.0, 0.18);
  cairo_rectangle(cr, 18, y, kLogicalWidth - 36, 240);
  cairo_fill(cr);
  set_rgb(cr, r, g, b);
  text(cr, 34, y + 42, short_title.c_str(), 30, true);

  // GPU metrics with larger fonts (label=22px, value=26px). Value column at x+142.
  auto gpu_metric = [&](double by, const char* label, const std::string& val) {
    set_rgb(cr, 156, 168, 184);
    text(cr, 34, y + by, label, 22, false);
    set_rgb(cr, 242, 246, 252);
    text(cr, 176, y + by, val.c_str(), 26, true);
  };

  gpu_metric(82, "TEMP", fmt("%.0f C", gpu.temp_c));
  gpu_metric(118, "LOAD", fmt("%.0f %%", gpu.usage_pct));
  gpu_metric(154, "CLOCK", fmt("%.0f MHz", gpu.clock_mhz));
  gpu_metric(190, "POWER", fmt("%.0f W", gpu.power_w));
  gpu_metric(226, "VRAM", fmt("%.1f", gpu.vram_used_gb) + "/" + fmt("%.0f GB", gpu.vram_total_gb));

}

// The most important transform in the program:
//
//   1. Draw the dashboard upright in portrait coordinates: 462x1920.
//   2. Rotate that complete image into the Trofeo's required landscape buffer:
//      1920x462.
//   3. JPEG-encode and send that landscape buffer.
//
// This avoids per-text rotation. Every label is drawn normally, which makes
// layout math easy. If the text appears upside down on the physical screen,
// change the dst_x/dst_y mapping here to rotate the opposite direction.
RgbaImage rotate_portrait_to_native(cairo_surface_t* portrait) {
  // Make Cairo commit pending drawing commands before raw byte access. Without
  // this flush, the surface memory may not contain the latest text/rectangles.
  cairo_surface_flush(portrait);
  auto* src = cairo_image_surface_get_data(portrait);
  const int stride = cairo_image_surface_get_stride(portrait);

  RgbaImage out;
  out.width = kNativeWidth;
  out.height = kNativeHeight;
  // The output vector is exactly what the JPEG encoder consumes: width * height
  // pixels, four bytes per pixel, in row-major order.
  out.pixels.resize(static_cast<std::size_t>(out.width * out.height * 4));

  // Cairo ARGB32 is native-endian premultiplied BGRA on little-endian Linux.
  // Convert to plain RGBA while rotating clockwise into the native 1920x462
  // buffer. If the physical mount is opposite, change the coordinate mapping
  // here or add a command-line flag.
  for (int y = 0; y < kLogicalHeight; ++y) {
    for (int x = 0; x < kLogicalWidth; ++x) {
      const auto* p = src + y * stride + x * 4;

      // Clockwise rotation:
      //   source portrait coordinate (x, y)
      //   becomes landscape coordinate (logical_height - 1 - y, x)
      const int dst_x = kLogicalHeight - 1 - y;
      const int dst_y = x;
      // Convert 2D coordinates to a byte offset into the destination row. This
      // is the only low-level pixel math in the renderer.
      auto* q = out.pixels.data() + (dst_y * out.width + dst_x) * 4;

      // Cairo stores bytes as B,G,R,A on little-endian machines for ARGB32.
      // TurboJPEG wants normal RGBA below, so swap red and blue.
      q[0] = p[2];
      q[1] = p[1];
      q[2] = p[0];
      q[3] = p[3];
    }
  }
  return out;
}

}  // namespace

RgbaImage render_dashboard(const MetricsSnapshot& m) {
  // MetricsSnapshot is already normalized by the sensor layer. The renderer
  // should never inspect /proc, NVML, sysfs, or USB. It only turns numbers into
  // pixels.
  // Create the portrait drawing surface. Everything below this point uses
  // logical portrait coordinates: x is 0..461, y is 0..1919.
  SurfacePtr surface(
      cairo_image_surface_create(CAIRO_FORMAT_ARGB32, kLogicalWidth, kLogicalHeight),
      cairo_surface_destroy);
  check_status(cairo_surface_status(surface.get()), "create cairo surface");
  CairoPtr cr(cairo_create(surface.get()), cairo_destroy);
  check_status(cairo_status(cr.get()), "create cairo context");

  // Solid dark background. The LCD receives a JPEG, so avoid alpha-heavy
  // effects and tiny contrast details that would compress poorly.
  set_rgb(cr.get(), 8, 12, 20);
  cairo_paint(cr.get());

  // Header at the top of the physical portrait screen.
  set_rgb(cr.get(), 234, 242, 255);
  text(cr.get(), 28, 70, "WORKSTATION", 42, true);

  // Each section is placed by absolute y coordinate. Since this is a personal
  // dashboard for one fixed LCD, hardcoded positions are simpler than a layout
  // engine and easier to adjust by eye.

  // CPU panel (y=108) - height: 260px
  panel(cr.get(), 108, 260, "CPU", 50, 197, 255);
  metric(cr.get(), 34, 216, "TEMP", fmt("%.0f C", m.cpu.temp_c));
  metric(cr.get(), 34, 258, "LOAD", fmt("%.0f %%", m.cpu.usage_pct));
  metric(cr.get(), 34, 300, "CLOCK", fmt("%.0f MHz", m.cpu.clock_mhz));
  metric(cr.get(), 34, 342, "POWER", fmt("%.0f W", m.cpu.power_w));

  // Memory panel (y=390) - height: 162px (fits RAM + DDR5 with proper spacing), ~30px gap from CPU
  if (m.memory.total_gb > 0 || m.ddr5.dimm0_c > 0 || m.ddr5.dimm1_c > 0) {
    panel(cr.get(), 390, 162, "MEMORY", 120, 200, 220);
    if (m.memory.total_gb > 0) {
      metric(cr.get(), 34, 504, "RAM",
             fmt("%.0f", m.memory.available_gb) + "/" + fmt("%.0fGB", m.memory.total_gb));
    }
    if (m.ddr5.dimm0_c > 0 && m.ddr5.dimm1_c > 0) {
      metric(cr.get(), 34, 546, "DDR5",
             fmt("%.0f", m.ddr5.dimm0_c) + "/" + fmt("%.0fC", m.ddr5.dimm1_c));
    } else if (m.ddr5.dimm0_c > 0) {
      metric(cr.get(), 34, 546, "DDR5", fmt("%.0fC", m.ddr5.dimm0_c));
    }
  }

  // GPUs: y=580, y=850, y=1120 (after memory panel + gap)
  gpu_panel(cr.get(), 580, m.gpu0, "GPU 0", 68, 215, 182);
  gpu_panel(cr.get(), 850, m.gpu1, "GPU 1", 179, 136, 255);
  gpu_panel(cr.get(), 1120, m.gpu2, "GPU 2", 200, 100, 220);

  // Storage panel (y=1380) - height: 240px
  panel(cr.get(), 1380, 240, "STORAGE", 247, 181, 1);
  metric(cr.get(), 34, 1488, m.nvme0.label.c_str(),
         fmt("%.0f C", m.nvme0.temp_c));
  metric(cr.get(), 34, 1530, "FREE", fmt("%.0f", m.nvme0.free_gb) + "/" +
         fmt("%.0f GB", m.nvme0.total_gb));
  metric(cr.get(), 34, 1572, m.nvme1.label.c_str(),
         fmt("%.0f C", m.nvme1.temp_c));
  metric(cr.get(), 34, 1614, "FREE", fmt("%.0f", m.nvme1.free_gb) + "/" +
         fmt("%.0f GB", m.nvme1.total_gb));

  // UPS panel (y=1652) - height: 240px
  if (m.ups.status != "unknown" && !m.ups.status.empty()) {
    panel(cr.get(), 1652, 240, "UPS", 110, 130, 150);
    // Compressed spacing: metrics start at y+108 with 32px gap instead of 42px
    metric(cr.get(), 34, 1760, "STATUS", ups_status_human(m.ups.status));
    metric(cr.get(), 34, 1792, "BATT", fmt("%.0f%%", m.ups.battery_pct));
    metric(cr.get(), 34, 1824, "LOAD", fmt("%.0f%%", m.ups.load_pct));
    metric(cr.get(), 34, 1856, "WATTS", fmt("%.0f W", m.ups.watts));
    metric(cr.get(), 34, 1888, "RUNTIME", fmt("%.0f min", m.ups.runtime_min));
  }
  // Flush makes sure Cairo has written all pending drawing operations into the
  // image buffer before we read and rotate its raw bytes.
  cairo_surface_flush(surface.get());
  return rotate_portrait_to_native(surface.get());
}

}  // namespace trofeo
