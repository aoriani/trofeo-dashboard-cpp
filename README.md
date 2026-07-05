# Trofeo Dashboard

Small Linux-only C++ daemon for a Thermalright Trofeo Vision 9.16 LCD
(`0416:5408`). It is intentionally scoped to one workstation:

- fixed Trofeo LY USB transport
- fixed native frame size: `1920x462`
- portrait logical dashboard: `462x1920`, rotated onto the native frame
- CPU, two NVIDIA GPUs, storage, and UPS metrics
- no GUI and no theme engine
- render-only preview executable for JPEG layout testing without hardware
- sensor-only probe executable for validating Linux metric discovery
- display-only probe executable for validating Trofeo USB communication

## Dependencies

This project targets **C++26** (`CMAKE_CXX_STANDARD 26`). Use a recent compiler
and CMake with C++26 feature support. On Ubuntu, that likely means a newer GCC
or Clang than the distribution default if your installed toolchain cannot
accept `-std=c++26`.

Ubuntu package names:

```bash
sudo apt install build-essential cmake pkg-config libusb-1.0-0-dev \
  libcairo2-dev libturbojpeg0-dev
```

The render-only preview app needs only Cairo and TurboJPEG. If `libusb-1.0` is
missing, CMake still builds `trofeo-render-preview` and skips the hardware
daemon.

NVIDIA metrics are read through NVML at runtime with `dlopen`, so the project
does not need NVML headers at build time. Use `--gpu0` and `--gpu1` with NVML
UUIDs to pin the two cards once you run on the target workstation.

## Build

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release
cmake --build build -j
```

## Run

Read real sensor values without rendering or touching USB:

```bash
./build/trofeo-sensor-probe --samples 3 --interval-ms 1000 --log-level debug
```

Verify Trofeo USB open and LY handshake without sending a frame:

```bash
./build/trofeo-display-probe --handshake-only --log-level debug
```

Send one deterministic display test frame:

```bash
./build/trofeo-display-probe --frames 1 --log-level trace
```

Render a synthetic JPEG preview without touching sensors or USB:

```bash
./build/trofeo-render-preview --output /tmp/trofeo-preview.jpg --seed 9970
```

Generate a small sequence of changing fake samples:

```bash
./build/trofeo-render-preview --output /tmp/trofeo-preview.jpg --frames 5
```

Those files are native Trofeo frames: `1920x462` JPEGs containing the portrait
dashboard already rotated for the physical display mounting.

Dry-run render without touching USB:

```bash
./build/trofeo-dashboard --dry-run --log-level debug
```

Attempt hardware output:

```bash
./build/trofeo-dashboard --log-level info
```

Useful debugging flags:

```bash
--log-level trace              # most verbose: USB chunk writes and ACKs
--log-level debug              # frame sizes, handshake transfer sizes
--log-file ~/trofeo.log        # also append logs to a file
--preview /tmp/trofeo.jpg      # dry-run JPEG output path
```

## Layout

```text
include/trofeo/
  config.hpp        runtime config
  dashboard.hpp     metric DTOs and renderer API
  jpeg_encoder.hpp  TurboJPEG wrapper
  linux_sensors.hpp Linux sensor provider seam
  trofeo_ly.hpp     libusb LY transport

src/
  config.cpp
  dashboard.cpp
  display_probe.cpp  display-only USB/JPEG transfer test
  jpeg_encoder.cpp
  linux_sensors.cpp
  main.cpp
  render_preview.cpp synthetic render-only JPEG generator
  sensor_probe.cpp   sensor-only metric dump tool
  trofeo_ly.cpp
```
