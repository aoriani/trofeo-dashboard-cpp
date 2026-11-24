#include "trofeo/config.hpp"
#include "trofeo/linux_sensors.hpp"
#include "trofeo/log.hpp"

#include <cstdlib>
#include <iostream>
#include <stdexcept>
#include <string>

void require(bool condition, const char* message) {
  if (!condition) throw std::runtime_error(message);
}
void state(const char* value) { setenv("TROFEO_TEST_NVML_STATE", value, 1); }
void internal_cards(const trofeo::MetricsSnapshot& m) {
  require(m.gpu0.connected && m.gpu0.uuid == "GPU-top", "top internal GPU moved");
  require(m.gpu1.connected && m.gpu1.uuid == "GPU-middle", "middle internal GPU moved");
  require(m.gpu2.connected && m.gpu2.uuid == "GPU-bottom", "bottom internal GPU moved");
}
void disconnected(const trofeo::MetricsSnapshot& m) {
  internal_cards(m);
  require(m.gpu3.external && !m.gpu3.connected, "external slot must be disconnected");
  require(m.gpu3.uuid.empty() && m.gpu3.vram_used_gb == 0, "stale external metrics retained");
}

int main() {
  try {
    trofeo::Logger::instance().set_level(trofeo::LogLevel::off);
    trofeo::Config config;
    config.gpu0_id = "e1:00.0";
    config.gpu1_id = "0000:01:00.0";
    config.gpu2_id = "00000000:11:00.0";
    config.gpu3_id = "GPU-external";
    trofeo::LinuxSensors sensors(config);

    state("init-failure");
    const auto unavailable = sensors.read();
    require(!unavailable.gpu0.connected && !unavailable.gpu3.connected,
            "unavailable NVML should produce disconnected cards");
    state("missing");
    disconnected(sensors.read());
    state("connected");
    auto m = sensors.read();
    internal_cards(m);
    require(m.gpu3.connected && m.gpu3.uuid == "GPU-external", "external GPU did not reconnect");
    require(m.gpu3.usage_pct == 0, "idle GPU metrics changed");

    state("lost-during-read");
    disconnected(sensors.read());
    state("connected");
    require(sensors.read().gpu3.connected, "lost GPU did not recover");
    state("missing");
    disconnected(sensors.read());
    disconnected(sensors.read());  // Cached handles and reindexed devices.
    state("replacement");
    disconnected(sensors.read());  // Another fourth card must not impersonate the pin.
    state("connected");
    require(sensors.read().gpu3.connected, "replacement recovery failed");

    state("count-failure");
    require(!sensors.read().gpu3.connected, "failed enumeration left stale GPU connected");
    state("connected");
    require(sensors.read().gpu3.connected, "enumeration failure was permanent");

    config.gpu3_id = "0001:c5:00.0";
    disconnected(trofeo::LinuxSensors(config).read());  // Do not ignore the PCI domain.
    config.gpu3_id = "c5:00.0";
    require(trofeo::LinuxSensors(config).read().gpu3.connected, "short PCI pin failed");
    config.gpu0_id = "GPU-missing-internal";
    require(!trofeo::LinuxSensors(config).read().gpu0.connected,
            "missing pinned internal GPU fell back to another card");

    std::cout << "GPU presence, identity, unplug, recovery, and PCI matching passed\n";
    return 0;
  } catch (const std::exception& e) {
    std::cerr << e.what() << '\n';
    return 1;
  }
}
