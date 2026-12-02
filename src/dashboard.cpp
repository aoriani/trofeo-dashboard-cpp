#include "trofeo/dashboard.hpp"

#include <cairo.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <memory>
#include <sstream>
#include <stdexcept>
#include <string>

namespace trofeo {
namespace {

using SurfacePtr = std::unique_ptr<cairo_surface_t, decltype(&cairo_surface_destroy)>;
using CairoPtr = std::unique_ptr<cairo_t, decltype(&cairo_destroy)>;
struct Color { double r, g, b; };
constexpr Color kWhite{242, 246, 252};
constexpr Color kMuted{157, 172, 191};
constexpr Color kBlue{70, 194, 246};
constexpr Color kAmber{244, 184, 84};
constexpr double kLeft = 18, kRight = 444, kTextLeft = 36, kTextRight = 426;
constexpr double kGap = 14;
constexpr double kGpuHeight = 232;
// 96px header + all cards + seven 14px gutters + 22px bottom margin.
static_assert(96 + 184 + 128 + 4 * 232 + 224 + 240 + 7 * 14 + 22 == kLogicalHeight);

void check_status(cairo_status_t status, const char* context) {
  if (status != CAIRO_STATUS_SUCCESS) {
    throw std::runtime_error(std::string(context) + ": " + cairo_status_to_string(status));
  }
}

std::string fmt(const char* pattern, double value) {
  if (!std::isfinite(value)) return "--";
  char buf[128];
  std::snprintf(buf, sizeof(buf), pattern, value);
  return buf;
}

void color(cairo_t* cr, Color c, double alpha = 1.0) {
  cairo_set_source_rgba(cr, c.r / 255, c.g / 255, c.b / 255, alpha);
}

// Measure actual ink, then fit within a reserved column. Right-aligned values
// cannot collide with labels, including long model names and four-digit values.
void text(cairo_t* cr, double left, double right, double baseline,
          const std::string& value, double size, Color ink = kWhite,
          bool bold = false, bool align_right = false) {
  cairo_select_font_face(cr, "Sans", CAIRO_FONT_SLANT_NORMAL,
                         bold ? CAIRO_FONT_WEIGHT_BOLD : CAIRO_FONT_WEIGHT_NORMAL);
  std::string shown = value;
  cairo_set_font_size(cr, size);
  cairo_text_extents_t ext{};
  cairo_text_extents(cr, shown.c_str(), &ext);
  if (ext.width > right - left) {
    size = std::max(18.0, size * (right - left) / ext.width);
    cairo_set_font_size(cr, size);
    cairo_text_extents(cr, shown.c_str(), &ext);
    auto prefix = shown;
    while (ext.width > right - left && !prefix.empty()) {
      // Trim whole UTF-8 codepoints, not individual continuation bytes.
      auto last = prefix.size() - 1;
      while (last > 0 && (static_cast<unsigned char>(prefix[last]) & 0xc0) == 0x80) --last;
      prefix.resize(last);
      shown = prefix + "...";
      cairo_text_extents(cr, shown.c_str(), &ext);
    }
  }
  color(cr, ink);
  const double x = align_right ? right - ext.width - ext.x_bearing : left - ext.x_bearing;
  cairo_move_to(cr, x, baseline);
  cairo_show_text(cr, shown.c_str());
}

void panel(cairo_t* cr, double y, double height, const std::string& title, Color accent) {
  constexpr double radius = 10;
  constexpr double pi = 3.14159265358979323846;
  cairo_new_sub_path(cr);
  cairo_arc(cr, kRight - radius, y + radius, radius, -pi / 2, 0);
  cairo_arc(cr, kRight - radius, y + height - radius, radius, 0, pi / 2);
  cairo_arc(cr, kLeft + radius, y + height - radius, radius, pi / 2, pi);
  cairo_arc(cr, kLeft + radius, y + radius, radius, pi, 3 * pi / 2);
  cairo_close_path(cr);
  color(cr, accent, 0.11);
  cairo_fill_preserve(cr);
  color(cr, accent, 0.25);
  cairo_set_line_width(cr, 1);
  cairo_stroke(cr);
  color(cr, accent);
  cairo_rectangle(cr, kLeft, y + 20, 3, 22);
  cairo_fill(cr);
  text(cr, kTextLeft, kTextRight, y + 40, title, 27, accent, true);
}

void metric(cairo_t* cr, double baseline, const std::string& label,
            const std::string& value, double size = 27) {
  text(cr, kTextLeft, 164, baseline, label, 21, kMuted);
  text(cr, 180, kTextRight, baseline, value, size, kWhite, true, true);
}

std::string gpu_name(const std::string& full) {
  if (const auto rtx = full.find("RTX"); rtx != std::string::npos) {
    const auto start = full.find_first_of("0123456789", rtx);
    if (start != std::string::npos) {
      const auto end = full.find_first_not_of("0123456789", start);
      return "RTX " + full.substr(start, end == std::string::npos ? end : end - start);
    }
  }
  return full.size() > 18 ? full.substr(0, 15) + "..." : full;
}

std::string ups_status(const std::string& raw) {
  std::istringstream stream(raw);
  std::string token;
  bool online = false, battery = false, charging = false;
  while (stream >> token) {
    if (token == "LB") return "Low battery";
    if (token == "OVER") return "Overload";
    if (token == "RB") return "Replace battery";
    if (token == "OB") battery = true;
    if (token == "OL" || token == "ONLINE") online = true;
    if (token == "CHRG") charging = true;
  }
  if (battery) return "On battery";
  if (charging) return "Charging";
  if (online) return "On line";
  return raw.empty() || raw == "unknown" ? "No connection" : raw;
}

void gpu_panel(cairo_t* cr, double y, const GpuMetrics& gpu, int slot, Color accent) {
  const auto title = gpu.external ? "EXTERNAL" : "GPU " + std::to_string(slot);
  panel(cr, y, kGpuHeight, title, gpu.connected ? accent : kMuted);
  if (!gpu.connected) {
    // Keep the slot's footprint stable when hotplugging: the storage/UPS cards
    // never jump, and no stale or misleading zero-valued GPU metrics appear.
    text(cr, kTextLeft + 20, kTextRight - 20, y + 126, "No connection", 30, kAmber, true);
    text(cr, kTextLeft + 20, kTextRight - 20, y + 163, "Telemetry unavailable", 20, kMuted);
    return;
  }
  text(cr, 208, kTextRight, y + 40, gpu_name(gpu.label), 23, accent, false, true);
  metric(cr, y + 80, "TEMP", fmt("%.0f C", gpu.temp_c));
  metric(cr, y + 112, "LOAD", fmt("%.0f %%", gpu.usage_pct));
  metric(cr, y + 144, "CLOCK", fmt("%.0f MHz", gpu.clock_mhz));
  metric(cr, y + 176, "POWER", fmt("%.0f W", gpu.power_w));
  metric(cr, y + 208, "VRAM", fmt("%.1f", gpu.vram_used_gb) + " / " + fmt("%.0f GB", gpu.vram_total_gb));
}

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
  SurfacePtr surface(cairo_image_surface_create(CAIRO_FORMAT_ARGB32,
                                               kLogicalWidth, kLogicalHeight),
                     cairo_surface_destroy);
  check_status(cairo_surface_status(surface.get()), "create cairo surface");
  CairoPtr context(cairo_create(surface.get()), cairo_destroy);
  auto* cr = context.get();
  check_status(cairo_status(cr), "create cairo context");
  color(cr, {8, 12, 20});
  cairo_paint(cr);

  text(cr, kTextLeft, kTextRight, 48, "WORKSTATION", 36, kWhite, true);
  const int connected = m.gpu0.connected + m.gpu1.connected + m.gpu2.connected + m.gpu3.connected;
  text(cr, kTextLeft, kTextRight, 77,
       std::to_string(connected) + " / 4 GPUs connected", 18, kMuted);

  double y = 96;
  panel(cr, y, 184, "CPU", kBlue);
  metric(cr, y + 76, "TEMP", fmt("%.0f C", m.cpu.temp_c));
  metric(cr, y + 106, "LOAD", fmt("%.0f %%", m.cpu.usage_pct));
  metric(cr, y + 136, "CLOCK", fmt("%.0f MHz", m.cpu.clock_mhz));
  metric(cr, y + 166, "POWER", fmt("%.0f W", m.cpu.power_w));

  y += 184 + kGap;
  panel(cr, y, 128, "MEMORY", {120, 200, 220});
  metric(cr, y + 78, "AVAILABLE", m.memory.total_gb > 0
      ? fmt("%.0f", m.memory.available_gb) + " / " + fmt("%.0f GiB", m.memory.total_gb)
      : "--");
  std::string dimms = "--";
  if (m.ddr5.dimm0_c > 0 || m.ddr5.dimm1_c > 0) {
    dimms = (m.ddr5.dimm0_c > 0 ? fmt("%.0f", m.ddr5.dimm0_c) : "--") +
        " / " + (m.ddr5.dimm1_c > 0 ? fmt("%.0f C", m.ddr5.dimm1_c) : "-- C");
  }
  metric(cr, y + 110, "DDR5", dimms);

  y += 128 + kGap;
  const std::array<const GpuMetrics*, 4> gpus{&m.gpu0, &m.gpu1, &m.gpu2, &m.gpu3};
  const std::array<Color, 4> accents{{{68, 215, 182}, {179, 151, 255}, {222, 140, 210}, {255, 182, 103}}};
  for (int slot = 0; slot < 4; ++slot) {
    gpu_panel(cr, y, *gpus[slot], slot, accents[slot]);
    y += kGpuHeight + kGap;
  }

  panel(cr, y, 224, "STORAGE", {237, 192, 85});
  text(cr, kTextLeft, 132, y + 73, "DRIVE", 18, kMuted);
  text(cr, 140, 208, y + 73, "TEMP", 18, kMuted, false, true);
  text(cr, 222, kTextRight, y + 73, "FREE / TOTAL", 18, kMuted, false, true);
  double row = y + 111;
  for (const auto* drive : {&m.nvme0, &m.nvme1, &m.nvme2}) {
    if (drive->label.empty()) continue;
    color(cr, kMuted, 0.15);
    cairo_rectangle(cr, kTextLeft, row - 25, kTextRight - kTextLeft, 1);
    cairo_fill(cr);
    text(cr, kTextLeft, 132, row, drive->label, 20, kWhite, true);
    text(cr, 140, 208, row, drive->temp_c > 0 ? fmt("%.0f C", drive->temp_c) : "--",
         21, kWhite, true, true);
    const auto capacity = drive->total_gb > 0
        ? fmt("%.0f", drive->free_gb) + " / " + fmt("%.0f GB", drive->total_gb) : "--";
    text(cr, 222, kTextRight, row, capacity, 22, kWhite, true, true);
    row += 40;
  }
  if (m.nvme0.label.empty() && m.nvme1.label.empty() && m.nvme2.label.empty()) {
    text(cr, kTextLeft, kTextRight, y + 117, "No NVMe drives detected", 21, kMuted);
  }

  y += 224 + kGap;
  panel(cr, y, 240, "UPS", {137, 166, 201});
  metric(cr, y + 80, "STATUS", ups_status(m.ups.status), 25);
  const bool has_ups = !m.ups.status.empty() && m.ups.status != "unknown";
  metric(cr, y + 112, "BATTERY", has_ups ? fmt("%.0f %%", m.ups.battery_pct) : "--");
  metric(cr, y + 144, "LOAD", has_ups ? fmt("%.0f %%", m.ups.load_pct) : "--");
  metric(cr, y + 176, "POWER", has_ups ? fmt("%.0f W", m.ups.watts) : "--");
  metric(cr, y + 208, "RUNTIME", has_ups ? fmt("%.0f min", m.ups.runtime_min) : "--");

  check_status(cairo_status(cr), "draw dashboard");
  return rotate_portrait_to_native(surface.get());
}

}  // namespace trofeo
