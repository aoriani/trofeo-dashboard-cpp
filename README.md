# Trofeo Dashboard

A high-performance C++26 hardware monitoring daemon that displays real-time workstation telemetry on a Thermalright Trofeo Vision 9.16 LCD panel. The software collects metrics from CPU, GPUs, storage devices, memory modules, and UPS systems, then renders them into a continuously-refreshing dashboard directly to the display via USB.

## Features

- **Real-time Telemetry**: Live updates for all major workstation components
- **Multi-GPU Support**: Displays metrics for four GPUs: three internal cards plus an optional external card, with stable UUID/PCI pinning
- **Production-Ready Packaging**: Distributed as Ubuntu `.deb` package with systemd service and udev rules
- **Hotplug Detection**: Automatically reconnects on USB disconnect/reconnect events
- **External GPU Presence**: Shows “No connection” when the pinned external GPU is absent or lost; retries discovery without substituting another card
- **Diagnostic Tools**: Includes sensor probe, display probe, and render preview utilities for troubleshooting

## Architecture Overview

The system follows a clean pipeline architecture that separates concerns between hardware abstraction, data collection, rendering, and transport.

### Data Flow Diagram

```text
┌─────────────────────────────────────────────────────────────────────┐
│                          WORKSTATION HARDWARE                        │
│  ┌──────────┬──────────┬──────────┬──────────┬──────────┬────────┐ │
│  │   CPU    │  GPU(s)  │ Storage  │  RAM/    │   UPS    │        │ │
│  │  sensors │ (NVML)   │  (sysfs) │ DDR5     │  (NUT)   │        │ │
│  └────┬─────┴────┬─────┴────┬─────┴───┬──────┴────┬─────┴────────┘ │
│       │          │           │         │           │                 │
└───────┼──────────┼───────────┼─────────┼───────────┼────────────────┘
        │          │           │         │           │
        ▼          ▼           ▼         ▼           ▼
┌──────────────────────────────────────────────────────────────────┐
│                    METRICS AGGREGATOR                             │
│                     LinuxSensors class                            │
│  ─────────────────────────────────────────────────────────────    │
│  • Discovers and reads from heterogeneous sources                 │
│  • Produces normalized MetricsSnapshot DTO                        │
│  • Handles missing hardware gracefully (defaults to zero)         │
└───────────────────────────┬───────────────────────────────────────┘
                            │
                    MetricsSnapshot
                            ▼
┌──────────────────────────────────────────────────────────────────┐
│                       RENDERER                                    │
│                   render_dashboard() function                     │
│  ─────────────────────────────────────────────────────────────    │
│  • Cairo-based 2D graphics engine                                 │
│  • Logical portrait space: 462 × 1920 pixels                      │
│  • Content-driven panel layout with consistent spacing            │
│  • Panel rotation to native landscape buffer                      │
└───────────────────────────┬───────────────────────────────────────┘
                            │
                Portrait RGBA frame (rotated)
                            ▼
┌──────────────────────────────────────────────────────────────────┐
│                      JPEG ENCODER                                 │
│                   TurboJPEG compression layer                     │
│  ─────────────────────────────────────────────────────────────    │
│  • Fast RGB → JPEG encoding                                       │
│  • Configurable quality (default: 88%)                            │
└───────────────────────────┬───────────────────────────────────────┘
                            │
                      Compressed JPEG
                            ▼
┌──────────────────────────────────────────────────────────────────┐
│                    USB TRANSPORT                                  │
│                   TrofeoLyDevice class (libusb)                   │
│  ─────────────────────────────────────────────────────────────    │
│  • LY protocol implementation                                     │
│  • Frame chunking and ACK handling                                │
│  • Auto-detach kernel driver for reliable interface claiming      │
└───────────────────────────┬───────────────────────────────────────┘
                            │
                    USB bulk transfer (0416:5408)
                            ▼
┌──────────────────────────────────────────────────────────────────┐
│              TROFEO VISION 9.16 LCD PANEL                         │
│                    Physical display                               │
└───────────────────────────────────────────────────────────────────┘
```

### Component Description

#### Core Runtime (`trofeo-dashboard`)

The main daemon loop operates in fixed cycles:

1. **Sensor Read**: Collect current hardware metrics from all subsystems
2. **Render**: Convert MetricsSnapshot into Cairo RGBA frame
3. **Encode**: Compress RGBA to JPEG
4. **Transmit**: Send JPEG over USB to display controller
5. **Sleep**: Wait for configured refresh interval (default: 1500ms)

This loop continues until SIGINT or SIGTERM, with automatic reconnection on USB errors.

#### LinuxSensors (`src/linux_sensors.cpp`)

Responsible for hardware metric collection from heterogeneous sources:

| Source | Path/Method | Metrics |
|--------|-------------|---------|
| CPU Temperature | sysfs hwmon (k10temp/zenpower) | Die/package temperature |
| CPU Utilization | /proc/stat parsing | Aggregate load percentage |
| CPU Clock | sysfs cpufreq | Average core frequency |
| CPU Power | sysfs hwmon (amd_hsmp_hwmon) | Package power draw |
| GPU Metrics | NVML runtime library | Temp, load, clock, power, VRAM |
| Storage | /proc/mounts + /sys/block | Temperature, free/total space |
| Memory | /proc/meminfo | Total, available, used RAM |
| DDR5 | SPD5118 hwmon sensors | DIMM temperatures |
| UPS | NUT (upsc command) | Status, battery %, load, runtime |

**Key Design Decisions:**

- **Fail-Soft Behavior**: Missing hardware returns zeros rather than crashing
- **GPU Ordering Stability**: Supports both UUID and PCI bus address pinning to prevent GPU reordering across driver/kernel updates
- **Dynamic Loading**: NVML loaded via dlopen to avoid hard dependency on NVIDIA drivers

#### Dashboard Renderer (`src/dashboard.cpp`)

The Cairo-based rendering engine produces dashboard frames in a two-stage process:

1. **Logical Portrait Drawing (462 × 1920px)**
   - Each panel drawn upright using Cairo toy text API
   - Fixed card heights keep all four GPUs, CPU, memory, storage, and UPS inside the 1920px portrait frame
   - Consistent 14px gaps, measured text widths, and aligned value columns

2. **Native Rotation**
   - Single-pass pixel rotation converts portrait frame to landscape buffer
   - Native format: 1920 × 462 JPEG (rotated clockwise)
   - Hardware displays this correctly when mounted vertically

Panel Layout (portrait top-to-bottom):
- Header ("WORKSTATION")
- CPU (temperature, load, clock, power)
- Memory (RAM usage, DDR5 temperatures)
- GPU panels × 4 (the fourth is labeled EXTERNAL when pinned) (temp, load, clock, power, VRAM)
- Storage (temperature and free/total capacity for up to three NVMe drives)
- UPS (status, battery, load, watts, runtime)

#### USB Transport (`src/trofeo_ly.cpp`)

Implements the custom LY protocol for frame transmission:

```c++
struct FrameHeader {
    uint8_t  cmd;         // 0x01 for data transfer
    uint8_t  flags;       // always 0xFF
    uint32_t total_size;  // JPEG payload bytes
    uint16_t chunk_data;  // bytes in this chunk (max 496)
    uint8_t  reserved;    // always 0x01
    uint16_t chunk_count; // total chunks (padded to multiple of 4)
    uint16_t chunk_index; // 0-based chunk number
};
```

Features:
- Automatic kernel driver detach/claim cycle
- Chunked transfer with ACK verification
- Builtin reconnect on error recovery

### Diagnostic Tools

Three auxiliary executables help diagnose problems at each layer:

#### Sensor Probe (`trofeo-sensor-probe`)

Reads raw sensor values without rendering or USB access:

```bash
# Basic usage - single sample
./build/trofeo-sensor-probe --samples 1

# Monitor with delay between samples
./build/trofeo-sensor-probe --samples 10 --interval-ms 1000

# Pin GPUs by PCI bus address (most reliable)
./build/trofeo-sensor-probe \
    --gpu0 "E1:00.0" \
    --gpu1 "01:00.0" \
    --gpu2 "11:00.0" \
    --gpu3 "GPU-20f0d79f-9c7f-8e7e-15c2-b8d2c0c02048"

# Enable debug logging
./build/trofeo-sensor-probe --log-level trace
```

Output formats all metrics in human-readable table for quick validation.

#### Display Probe (`trofeo-display-probe`)

Tests USB communication without involving sensors or JPEG rendering:

```bash
# Handshake test only (no frame transmission)
./build/trofeo-display-probe --handshake-only

# Send configurable number of synthetic test frames
./build/trofeo-display-probe --frames 5 --interval-ms 1000

# Adjust JPEG quality for testing compression artifacts
./build/trofeo-display-probe --quality 80
```

Useful for isolating USB driver issues from sensor/rendering bugs.

#### Render Preview (`trofeo-render-preview`)

Generates preview JPEGs using deterministic fake data:

```bash
# Generate single preview image
./build/trofeo-render-preview --output /tmp/test.jpg

# Reproducible output with specific seed for layout testing
./build/trofeo-render-preview --seed 9970

# Generate sequence showing changes over time
./build/trofeo-render-preview --frames 10 --quality 85
```

Output is a native-format JPEG ready to view on any image viewer—useful for validating dashboard layout without hardware.

### External GPU identity and disconnection

The supplied service keeps the three internal cards at `E1:00.0`, `01:00.0`,
and `11:00.0` in dashboard slots 0–2. Slot 3 is the external card, pinned to
`GPU-20f0d79f-9c7f-8e7e-15c2-b8d2c0c02048`. Its current NVIDIA index is 2;
dashboard slot numbers and NVIDIA indices are separate. UUID pinning survives
PCI bus renumbering. Adjust these machine-specific pins for another workstation.

Every snapshot records whether each GPU is connected. A missing configured GPU
**never falls back to another device**. An absent external card, stale handle,
or GPU-lost error produces **No connection**, clears its old metrics, and keeps
the other cards running. Discovery is retried so telemetry resumes when Linux
and the NVIDIA driver expose the card again. This does not change the hardware
or driver's physical hotplug capabilities. Without pins, the four slots use
NVIDIA indices 0–3; use the supplied service pins for this workstation.

### Render review and regression checks

Generate upright previews of the actual renderer before installing a layout change:

```bash
./build/trofeo-render-preview --portrait --output build/connected.jpg
./build/trofeo-render-preview --portrait --external-disconnected --output build/disconnected.jpg
./build/trofeo-render-preview --portrait --stress --output build/stress.jpg
ctest --test-dir build --output-on-failure
```

`--stress` exercises long labels, full VRAM, four-digit power values, and large
storage/memory capacities. Inspect the JPEGs as well as running the tests.
The display still receives the native clockwise-rotated **1920×462** frame;
`--portrait` is a preview convenience only.

The GPU regression test loads a fake NVML library into the actual sensor path.
It covers missing-at-startup, driver initialization failure, unplug during a
sample, cached device enumeration, reconnection, replacement cards, and GPU
identity stability. The rendering test checks actual Cairo text bounds for
overlap, clipping, and minimum font size, including disconnected states.

## Building From Source

### Dependencies

**Required:**
- CMake ≥ 3.30
- C++26-capable compiler (GCC 14+ or Clang 19+)
- pkg-config
- libusb-1.0-dev
- libcairo2-dev
- libturbojpeg0-dev

**Optional (runtime only, no build-time headers needed):**
- NVIDIA GPU drivers + NVML (for GPU metrics)
- NUT (Network UPS Tools) client (for UPS metrics)

### Build Instructions

Standard Release build:
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j$(nproc)
```

Debug build with verbose output:
```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Debug
cmake --build build -j$(nproc) VERBOSE=1
```

### Verification Before Installation

Test each component independently:

```bash
# Verify sensor discovery
./build/trofeo-sensor-probe --samples 2

# Verify display USB connection
./build/trofeo-display-probe --handshake-only

# Verify dashboard layout
./build/trofeo-render-preview --output /tmp/layout-test.jpg
xdg-open /tmp/layout-test.jpg
```

## Installation Options

### Option A: Package Manager (.deb) — Recommended for Production

Generate distributable package:
```bash
cd build && cpack -G DEB
# Creates: trofeo-dashboard-0.1.1-Linux.deb
```

Install with full systemd service and udev rules:
```bash
sudo dpkg -i trofeo-dashboard-0.1.1-Linux.deb
sudo systemctl daemon-reload
sudo systemctl enable --now trofeo-dashboard
```

This approach provides:
- Automatic installation of dependencies (libturbojpeg, libcairo2)
- Systemd service with restart-on-failure behavior
- udev rules for non-root USB access
- Proper uninstallation via `apt remove` or `dpkg -r`

### Option B: Manual Installation — Custom Deployment

Copy binary and service file manually:
```bash
sudo install build/trofeo-dashboard /usr/local/bin/
sudo cp systemd/trofeo-dashboard.service /lib/systemd/system/
sudo chmod 644 /lib/systemd/system/trofeo-dashboard.service

# Apply udev rules for USB permissions
sudo mkdir -p /etc/udev/rules.d
echo 'SUBSYSTEM=="usb", ATTRS{idVendor}=="0416", ATTRS{idProduct}=="5408", MODE="0666"' | \
  sudo tee /etc/udev/rules.d/99-trofeo.rules
sudo udevadm control --reload-rules && sudo udevadm trigger

# Start service
sudo systemctl daemon-reload
sudo systemctl enable --now trofeo-dashboard
```

### Configuration

Edit `/lib/systemd/system/trofeo-dashboard.service` or create an override:
```bash
sudo systemctl edit trofeo-dashboard
```

Typical overrides to customize refresh interval and GPU ordering:
```ini
[Service]
ExecStart=
ExecStart=/usr/bin/trofeo-dashboard \
    --interval-ms 1500 \
    --gpu0 "E1:00.0" \
    --gpu1 "01:00.0" \
    --gpu2 "11:00.0" \
    --gpu3 "GPU-20f0d79f-9c7f-8e7e-15c2-b8d2c0c02048"
RestartSec=2
```

Apply changes:
```bash
sudo systemctl daemon-reload
sudo systemctl restart trofeo-dashboard
```

### Monitoring Runtime Status

View current service state and recent logs:
```bash
systemctl status trofeo-dashboard
journalctl -u trofeo-dashboard -n 30 --no-pager
```

Enable live log monitoring during debugging:
```bash
journalctl -f -u trofeo-dashboard
```

## CLI Reference

### Main Daemon (`trofeo-dashboard`)

| Option | Description | Default |
|--------|-------------|---------|
| `--dry-run` | Render single JPEG, never open USB | Off |
| `--preview PATH` | Dry-run output path | `trofeo-frame.jpg` |
| `--interval-ms N` | Refresh interval in milliseconds | 1500 |
| `--gpu0 ID` | GPU 0 pinning: UUID or PCI bus address | None (index-based) |
| `--gpu1 ID` | GPU 1 pinning: UUID or PCI bus address | None (index-based) |
| `--gpu2 ID` | GPU 2 pinning: UUID or PCI bus address | None (index-based) |
| `--gpu3 ID` | Fourth/external GPU pinning; UUID recommended | None (index-based) |
| `--log-level LEVEL` | trace, debug, info, warn, error, off | info |
| `--log-file PATH` | Append logs to file | Off |

### Service Management

```bash
# Start/stop/restart
sudo systemctl start trofeo-dashboard
sudo systemctl stop trofeo-dashboard
sudo systemctl restart trofeo-dashboard

# Check status (last 50 log lines)
systemctl status trofeo-dashboard -l --no-pager

# Real-time logs with automatic follow
journalctl -f -u trofeo-dashboard

# Disable auto-start at boot
sudo systemctl disable trofeo-dashboard

# Re-enable auto-start
sudo systemctl enable trofeo-dashboard

# Uninstall completely
sudo apt remove trofeo-dashboard
sudo rm /lib/systemd/system/trofeo-dashboard.service  # if not removed by package
```

## Troubleshooting

### Common Issues

**"USB permission denied" on startup:**
- Verify udev rules are loaded: `udevadm info /dev/bus/usb/\$(lsusb | grep '0416:5408' | cut -d' ' -f1)`
- Reload rules: `sudo udevadm control --reload-rules && sudo udevadm trigger`

**"libusb_claim_interface: LIBUSB_ERROR_BUSY":**
- Another process has the USB handle; kill existing instances
- Check for conflicting kernel drivers: `lsmod | grep usb`

**All GPU panels show identical values:**
- Verify GPU pins in the service file. Short, four-digit-domain, and eight-digit-domain PCI addresses are accepted, case-insensitively. UUIDs are also supported.
- Confirm ordering matches `lspci | grep VGA`:

```bash
# Discover actual PCI addresses
lspci -nn | grep -i vga
# Output example: 01:00.0 ... NVIDIA Corporation ... [10de:2337] (rev a1)
# Use "01:00.0" in --gpu1, not "E1:00.0"
```

**Service starts but shows no display:**
- Check handshake logs: `journalctl -u trofeo-dashboard | grep -i "Trofeo connected"`
- Try manual probe with full trace logging:
  ```bash
  sudo systemctl stop trofeo-dashboard
  ./build/trofeo-display-probe --frames 1 --log-level trace
  ```

### Performance Tuning

Reduce refresh rate to lower CPU load or USB traffic:
```ini
# /etc/systemd/system/trofeo-dashboard.service override
ExecStart=
ExecStart=/usr/bin/trofeo-dashboard --interval-ms 2000  # slower updates (every 2s)
```

Preview higher JPEG quality:
```bash
./build/trofeo-render-preview --quality 95 --output build/quality-95.jpg
```
The daemon currently uses the encoder default quality of 88.

### Log Levels

| Level | Use Case |
|-------|----------|
| `info` | Normal operation, connection events only |
| `debug` | Frame sizes, sensor reading summaries |
| `trace` | Full USB chunk dumps (for protocol debugging) |

## Project Structure

```
include/trofeo/          # Public headers
├── config.hpp           # Runtime configuration struct
├── dashboard.hpp        # Metric DTOs + render API
├── jpeg_encoder.hpp     # TurboJPEG wrapper
├── linux_sensors.hpp    # Hardware abstraction layer
└── trofeo_ly.hpp        # USB transport interface

src/                     # Implementation files
├── config.cpp           # CLI argument parsing
├── dashboard.cpp        # Cairo rendering engine
├── display_probe.cpp    # Display-only diagnostic tool
├── jpeg_encoder.cpp     # JPEG compression wrapper
├── linux_sensors.cpp    # Hardware metric collectors
├── log.hpp              # Internal logging utilities
├── main.cpp             # Daemon entry point + event loop
├── render_preview.cpp   # Render-only synthetic test tool
├── sensor_probe.cpp     # Sensor-only diagnostic tool
└── trofeo_ly.cpp        # USB protocol implementation

systemd/                 # Production deployment files
└── trofeo-dashboard.service

deploy/                  # Package generation assets
├── 99-trofeo.rules      # udev permissions
├── trofeo-dashboard.service
└── control/             # .deb maintainer scripts
    ├── postinst         # Install-time configuration
    ├── prerm            # Pre-uninstall hooks
    └── postrm           # Post-uninstall cleanup

build/                   # CMake build output (generated)
```

## License

Proprietary software. See repository for license terms.
