#include "trofeo/dashboard.hpp"
#include <cairo.h>
#include <algorithm>
#include <cmath>
#include <iostream>
#include <stdexcept>
#include <string>
#include <vector>

struct Ink { double left, top, right, bottom, font_size; std::string text; };
std::vector<Ink> drawn;
extern "C" void __real_cairo_show_text(cairo_t*, const char*);
extern "C" void __wrap_cairo_show_text(cairo_t* cr, const char* value) {
  double x, y;
  cairo_get_current_point(cr, &x, &y);
  cairo_text_extents_t ext{};
  cairo_text_extents(cr, value, &ext);
  cairo_matrix_t font{};
  cairo_get_font_matrix(cr, &font);
  drawn.push_back({x + ext.x_bearing, y + ext.y_bearing,
                   x + ext.x_bearing + ext.width, y + ext.y_bearing + ext.height,
                   font.yy, value});
  __real_cairo_show_text(cr, value);
}
void check_frame(const trofeo::MetricsSnapshot& metrics, int missing) {
  drawn.clear();
  const auto image = trofeo::render_dashboard(metrics);
  if (image.width != 1920 || image.height != 462 || image.pixels.size() != 1920 * 462 * 4)
    throw std::runtime_error("invalid native frame dimensions");
  int disconnected = 0;
  for (std::size_t i = 0; i < drawn.size(); ++i) {
    const auto& a = drawn[i];
    if (a.text == "No connection") ++disconnected;
    if (a.left < 18 || a.right > 444.01 || a.top < 0 || a.bottom > 1898)
      throw std::runtime_error("text outside content bounds: " + a.text);
    if (a.font_size < 18)
      throw std::runtime_error("text shrunk below legible size: " + a.text);
    for (std::size_t j = 0; j < i; ++j) {
      const auto& b = drawn[j];
      if (a.left < b.right + 2 && a.right + 2 > b.left &&
          a.top < b.bottom + 2 && a.bottom + 2 > b.top)
        throw std::runtime_error("overlapping text: " + a.text + " / " + b.text);
    }
  }
  if (disconnected != missing) throw std::runtime_error("missing No connection message");
}
int main() {
  try {
    trofeo::MetricsSnapshot m;
    m.cpu = {.temp_c = 100, .usage_pct = 100, .clock_mhz = 5999, .power_w = 1000};
    m.memory = {.total_gb = 1024, .used_gb = 1, .available_gb = 1023};
    m.ddr5 = {.dimm0_c = 100, .dimm1_c = 100};
    m.nvme0 = {.label = "T705", .temp_c = 100, .free_gb = 12345, .total_gb = 16000};
    m.nvme1 = {.label = "T710", .temp_c = 100, .free_gb = 12345, .total_gb = 16000};
    m.nvme2 = {.label = "9100 PRO", .temp_c = 100, .free_gb = 12345, .total_gb = 16000};
    m.ups = {.status = "OL RB", .load_pct = 100, .watts = 1500, .runtime_min = 999, .battery_pct = 100};
    for (auto* gpu : {&m.gpu0, &m.gpu1, &m.gpu2, &m.gpu3}) {
      *gpu = {.connected = true, .label = "NVIDIA RTX PRO 5000 72GB Blackwell",
              .temp_c = 100, .usage_pct = 100, .clock_mhz = 3999, .power_w = 1000,
              .vram_used_gb = 191.9, .vram_total_gb = 192};
    }
    m.gpu3.external = true;
    check_frame(m, 0);
    m.gpu3.label = "An unusually long accelerator model";
    check_frame(m, 0);
    m.ups.status = "Unknown vendor status longer than the entire display width";
    m.nvme0.label = "A long storage device name";
    check_frame(m, 0);
    m.gpu3 = {.external = true, .label = "External GPU"};
    check_frame(m, 1);
    m.gpu0 = {}; m.gpu1 = {}; m.gpu2 = {};
    check_frame(m, 4);
    m.memory = {}; m.ddr5 = {}; m.nvme0 = {}; m.nvme1 = {}; m.nvme2 = {}; m.ups = {};
    check_frame(m, 5);  // Four GPUs and the UPS are unavailable.
    std::cout << "All connected, disconnected, long-label, and wide-value layouts fit without overlap\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
