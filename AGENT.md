# Agent Handoff Notes

This project is a Linux-only C++26 daemon for one workstation and one
Thermalright Trofeo Vision 9.16 LCD (`0416:5408`). Build and sensor verification can run on the Linux workstation. Physical GPU
hotplug still depends on the enclosure, firmware, and NVIDIA driver.

## Four-GPU display update

- Four fixed GPU cards fit within the 462×1920 portrait layout; the fourth is
  labeled EXTERNAL when `--gpu3` is configured.
- Keep internal slots 0–2 at E1:00.0, 01:00.0, 11:00.0. Pin the external slot by
  UUID `GPU-20f0d79f-9c7f-8e7e-15c2-b8d2c0c02048` (currently NVIDIA index 2).
- Missing pinned cards do not fall back to another GPU. Explicit connection
  state renders “No connection”; NVML initialization/enumeration is retried.
- NVML PCI-info uses the real v3 ABI, including the 16-byte legacy bus ID and
  32-byte modern ID. Do not restore the old fabricated length/string layout.
- Run `ctest --test-dir build --output-on-failure`. GPU tests use fake NVML;
  layout tests inspect actual Cairo text extents for overlap and clipping.
- ALWAYS render and visually inspect upright connected/disconnected/stress
  previews after layout changes. Use `trofeo-render-preview --portrait` with
  `--external-disconnected` and `--stress` as appropriate. Maintain readable
  font sizes, 14px gutters, and stable card positions on disconnect.

## Current State

Implemented:

- CMake C++26 project.
- Cairo portrait renderer (`462x1920`) rotated into native Trofeo frame
  (`1920x462`).
- TurboJPEG encoding.
- Render-only preview app that writes JPEGs from synthetic metrics without
  reading sensors or opening USB.
- libusb LY transport for `0416:5408`.
- Runtime logging with `--log-level` and `--log-file`.
- Sensor-only probe app for validating metric discovery without rendering or
  USB.
- Display-only probe app for validating USB open, LY handshake, and JPEG frame
  transfer without reading sensors.
- Best-effort Linux sensor readers in `src/linux_sensors.cpp`:
  - CPU usage from `/proc/stat` deltas.
  - CPU average clock from `cpufreq`.
  - CPU temp from `k10temp` / `zenpower` hwmon.
  - CPU power from hwmon `power*_input` if exposed.
  - NVIDIA GPU metrics through runtime `dlopen("libnvidia-ml.so.1")`.
  - NVMe temps from `/sys/class/nvme/<controller>/hwmon`.
  - Mounted NVMe filesystem free/total capacity from mountinfo and statvfs.
  - UPS metrics from first `upsc -l` result.

Still needs target-machine calibration:

- Confirm actual Trofeo USB endpoint/interface behavior.
- Confirm physical portrait rotation direction; if upside down, adjust
  `rotate_portrait_to_native()` in `src/dashboard.cpp`.
- Verify all four service GPU pins against `nvidia-smi` if hardware changes.
- Map `NVME0` / `NVME1` labels to `T705` / `T710` deterministically.
- Confirm whether Threadripper package power is exposed anywhere useful.
- Confirm which NUT fields the CyberPower UPS exposes.

## Build On Target

Install dependencies on Ubuntu:

```bash
sudo apt install build-essential cmake pkg-config \
  libusb-1.0-0-dev libcairo2-dev libturbojpeg0-dev
```

`libusb-1.0-0-dev` is only required for the hardware daemon. The render preview
target still configures and builds without libusb so layout work can happen
before the display is attached.

If the distro compiler does not support `-std=c++26`, install a newer GCC or
Clang and point CMake to it, for example:

```bash
cmake -S . -B build -DCMAKE_BUILD_TYPE=Release \
  -DCMAKE_CXX_COMPILER=/usr/bin/g++-15
cmake --build build -j
```

## First Run

Start with the sensor probe. This validates CPU, GPU, NVMe, and UPS discovery
without requiring the Trofeo display:

```bash
./build/trofeo-sensor-probe --samples 3 --interval-ms 1000 --log-level debug
```

Then run render-only preview. This validates the Cairo layout, the portrait
rotation, and TurboJPEG output without requiring Linux sensors or Trofeo USB
hardware:

```bash
./build/trofeo-render-preview --output /tmp/trofeo-preview.jpg --seed 9970 --log-level debug
```

Generate multiple changing preview frames if text overlap only appears with
larger values:

```bash
./build/trofeo-render-preview --output /tmp/trofeo-preview.jpg --frames 8 --seed 9970
```

Then validate the display communication by itself:

```bash
./build/trofeo-display-probe --handshake-only --log-level debug
./build/trofeo-display-probe --frames 1 --log-level trace
```

Then run the daemon in dry-run mode with real sensors but no USB:

```bash
./build/trofeo-dashboard --dry-run --log-level trace --preview /tmp/trofeo.jpg
```

Then hardware mode:

```bash
./build/trofeo-dashboard --log-level trace --log-file ~/trofeo.log
```

Expected useful log lines:

- Trofeo USB open/claim.
- LY handshake wrote/read byte counts.
- PM/SUB detected.
- JPEG byte size.
- LY chunk count/padded byte count.
- ACK read size.
- Sensor trace summary.

## Discovery Commands To Run

GPU identity:

```bash
nvidia-smi --query-gpu=index,uuid,name,pci.bus_id --format=csv
```

Use the UUIDs like:

```bash
./build/trofeo-dashboard --gpu0 GPU-... --gpu1 GPU-...
```

hwmon names and files:

```bash
find /sys/class/hwmon -maxdepth 2 -type f -name name -print -exec cat {} \;
find /sys/class/hwmon -maxdepth 2 -type f \( -name 'temp*_input' -o -name 'power*_input' \) -print
```

NVMe mapping:

```bash
ls -l /sys/block/nvme*
for d in /sys/class/nvme/nvme*; do echo "$d"; cat "$d/model" 2>/dev/null; done
find /sys/class/nvme -path '*hwmon*' -type f -name 'temp*_input' -print -exec cat {} \;
cat /proc/diskstats | grep nvme
```

UPS/NUT:

```bash
upsc -l
upsc <name-from-upsc-l>
```

Trofeo USB:

```bash
lsusb -d 0416:5408 -v
```

## Likely Code Adjustment Points

`src/linux_sensors.cpp`

- `cpu_temp_c()`: choose the right hwmon temperature label if max temp is not
  the desired package/Tctl value.
- `cpu_power_w()`: likely needs a different source if TRX50 does not expose
  package power in hwmon.
- `read_nvml_gpus()`: validate NVML struct compatibility with installed driver.
- `nvme_block_devices()` / `read_nvme()`: map T705 and T710 by model instead of
  sorted `/sys/block` order.
- `read_ups()`: adapt power/runtime field selection to the exact CyberPower NUT
  output.

`src/dashboard.cpp`

- `rotate_portrait_to_native()`: flip rotation if the physical screen is mounted
  the opposite way.
- Panel y positions and text sizes if the first JPEG preview is cramped.

`src/trofeo_ly.cpp`

- Endpoint constants if `lsusb -v` shows different bulk endpoint addresses.
- Interface number if claim fails.
- LY chunk write stepping if hardware behavior differs from the Python
  reference.

## Notes

The app intentionally sends full JPEG frames. It does not send text commands to
the device. Every refresh builds a complete dashboard image, JPEG-encodes it,
and sends it via LY chunks.
