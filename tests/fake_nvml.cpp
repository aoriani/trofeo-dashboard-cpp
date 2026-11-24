// Deliberately independent ABI declarations: catch incorrect offsets in the
// runtime loader without requiring NVIDIA hardware or headers in CI.
#include <array>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string_view>

namespace {
struct PciInfo {
  char legacy[16];
  unsigned int domain, bus, device, device_id, subsystem_id;
  char bus_id[32];
};
struct Utilization { unsigned int gpu, memory; };
struct Memory { unsigned long long total, free, used; };
struct Device { const char* uuid; unsigned int bus; };
Device devices[]{{"GPU-middle", 0x01}, {"GPU-bottom", 0x11},
                 {"GPU-external", 0xc5}, {"GPU-top", 0xe1}};
std::array<int, 4> order{};
unsigned int count = 0;

std::string_view state() {
  const auto* value = std::getenv("TROFEO_TEST_NVML_STATE");
  return value ? value : "connected";
}
int status(void* handle) {
  auto* device = static_cast<Device*>(handle);
  if (device == &devices[2] && state() == "missing") return 15;
  return 0;
}
}

extern "C" {
int nvmlInit_v2() {
  if (state() == "init-failure") return 9;
  // Cache the enumeration until reinitialization, as drivers may do.
  order = state() == "missing" ? std::array{0, 1, 3, 2} : std::array{0, 1, 2, 3};
  count = state() == "missing" ? 3 : 4;
  return 0;
}
int nvmlShutdown() { return 0; }
int nvmlDeviceGetCount_v2(unsigned int* out) {
  if (state() == "count-failure") return 999;
  *out = count;
  return 0;
}
int nvmlDeviceGetHandleByIndex_v2(unsigned int index, void** out) {
  if (index >= count) return 6;
  *out = &devices[order[index]];
  return status(*out);
}
int nvmlDeviceGetName(void* handle, char* out, unsigned int size) {
  std::snprintf(out, size, "NVIDIA RTX PRO 5000 72GB Blackwell");
  return status(handle);
}
int nvmlDeviceGetUUID(void* handle, char* out, unsigned int size) {
  auto* device = static_cast<Device*>(handle);
  const char* uuid = device == &devices[2] && state() == "replacement"
      ? "GPU-another-card" : device->uuid;
  std::snprintf(out, size, "%s", uuid);
  return status(handle);
}
int nvmlDeviceGetPciInfo_v3(void* handle, PciInfo* out) {
  const auto bus = static_cast<Device*>(handle)->bus;
  std::memset(out, 0, sizeof(*out));
  std::snprintf(out->legacy, sizeof(out->legacy), "0000:%02X:00.0", bus);
  out->bus = bus;
  std::snprintf(out->bus_id, sizeof(out->bus_id), "00000000:%02X:00.0", bus);
  return status(handle);
}
int nvmlDeviceGetTemperature(void* handle, unsigned int, unsigned int* out) {
  *out = 42;
  return status(handle);
}
int nvmlDeviceGetUtilizationRates(void* handle, Utilization* out) {
  *out = {0, 0};  // An idle connected GPU must not look disconnected.
  return status(handle);
}
int nvmlDeviceGetClockInfo(void* handle, unsigned int, unsigned int* out) {
  *out = 180;
  return status(handle);
}
int nvmlDeviceGetPowerUsage(void* handle, unsigned int* out) {
  *out = 10000;
  return status(handle);
}
int nvmlDeviceGetMemoryInfo(void* handle, Memory* out) {
  *out = {72000000000ULL, 71000000000ULL, 1000000000ULL};
  // Simulate removal in the middle of a sample, after identity succeeded.
  if (handle == &devices[2] && state() == "lost-during-read") return 15;
  return status(handle);
}
}
