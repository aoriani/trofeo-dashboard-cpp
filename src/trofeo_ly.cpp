#include "trofeo/trofeo_ly.hpp"

#include "trofeo/log.hpp"

#include <libusb-1.0/libusb.h>

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <iostream>
#include <memory>
#include <stdexcept>

namespace trofeo {
namespace {

// Fixed hardware target. This program is intentionally not a general
// Thermalright controller; it only knows your Trofeo Vision 9.16.
constexpr std::uint16_t kVid = 0x0416;
constexpr std::uint16_t kPid = 0x5408;

// Endpoints for the 0416:5408 LY protocol. Discovered via lsusb -v:
//   IN (read):  0x81 (EP 1)
//   OUT (write):0x09  (EP 9)
constexpr unsigned char kEpWrite = 0x09;
constexpr unsigned char kEpRead = 0x81;
constexpr int kInterface = 0;
constexpr int kTimeoutMs = 5000;

// LY sends a complete JPEG split into fixed 512-byte packets:
//   16-byte packet header
//   496 bytes of JPEG payload
// The 0416:5408 variant pads packet count to a multiple of four and sends in
// 4096-byte bursts.
constexpr int kChunkSize = 512;
constexpr int kChunkHeaderSize = 16;
constexpr int kChunkPayloadSize = 496;
constexpr int kUsbBurstSize = 4096;

void require_libusb(int rc, const char* context) {
  // libusb uses negative return codes instead of exceptions. Convert failures
  // into exceptions for setup/handshake paths where continuing would be invalid.
  if (rc < 0) {
    throw std::runtime_error(std::string(context) + ": " + libusb_error_name(rc));
  }
}

}  // namespace

// PIMPL keeps libusb types out of the public header and gives this class clear
// ownership over the libusb context and device handle.
struct TrofeoLyDevice::Impl {
  // libusb_context owns libusb process state. libusb_device_handle owns the
  // opened Trofeo device after connect() succeeds.
  libusb_context* ctx = nullptr;
  libusb_device_handle* handle = nullptr;
};

TrofeoLyDevice::TrofeoLyDevice() : impl_(std::make_unique<Impl>()) {
  // One libusb context for this process. If the app ever grows multiple USB
  // devices, keep a shared context instead of one context per device object.
  require_libusb(libusb_init(&impl_->ctx), "libusb_init");
}

TrofeoLyDevice::~TrofeoLyDevice() {
  // close() handles the device/interface. libusb_exit handles the process
  // context. Keeping the two steps separate makes explicit reconnect possible.
  close();
  if (impl_ != nullptr && impl_->ctx != nullptr) {
    libusb_exit(impl_->ctx);
  }
}

bool TrofeoLyDevice::connect() {
  if (impl_ == nullptr) {
    return false;
  }
  // connect() is idempotent from the caller's perspective: calling it on an
  // already-open device first releases the old handle and starts fresh.
  close();

  // Open the first device matching VID/PID. For your one-device setup this is
  // enough. If you later attach multiple identical Trofeo panels, replace this
  // with libusb_get_device_list and match by bus/address or serial-like data.
  impl_->handle = libusb_open_device_with_vid_pid(impl_->ctx, kVid, kPid);
  if (impl_->handle == nullptr) {
    log_error("Trofeo 0416:5408 not found or permission denied");
    return false;
  }
  log_info("opened Trofeo 0416:5408 USB device");

  // Some kernels may bind a generic driver. libusb must claim the interface
  // before bulk transfers are allowed.
  if (libusb_kernel_driver_active(impl_->handle, kInterface) == 1) {
    log_debug("detaching active kernel driver from Trofeo interface");
    // Ignore detach failure here; claim_interface below gives the authoritative
    // result and produces a clearer libusb error if detaching did not work.
    libusb_detach_kernel_driver(impl_->handle, kInterface);
  }
  require_libusb(libusb_claim_interface(impl_->handle, kInterface),
                 "libusb_claim_interface");
  log_debug("claimed Trofeo USB interface");

  // LY handshake:
  //   send 2048 bytes: 16-byte command header + zero padding
  //   read 512-byte response
  //   validate response magic
  //
  // This does not draw anything. It wakes/identifies the controller and gives
  // us PM/SUB bytes that describe the panel variant.
  std::vector<unsigned char> handshake(2048, 0);
  // The first 16 bytes are the command. The remaining bytes are zero padding so
  // the transfer size matches the device protocol.
  constexpr std::array<unsigned char, 16> header = {
      0x02, 0xFF, 0, 0, 0, 0, 0, 0,
      0x01, 0, 0, 0, 0, 0, 0, 0};
  std::ranges::copy(header, handshake.begin());

  int transferred = 0;
  require_libusb(libusb_bulk_transfer(impl_->handle, kEpWrite, handshake.data(),
                                      static_cast<int>(handshake.size()),
                                      &transferred, 1000),
                 "LY handshake write");
  log_debug(std::format("LY handshake wrote {} bytes", transferred));

  std::vector<unsigned char> response(512, 0);
  require_libusb(libusb_bulk_transfer(impl_->handle, kEpRead, response.data(),
                                      static_cast<int>(response.size()),
                                      &transferred, 1000),
                 "LY handshake read");
  log_debug(std::format("LY handshake read {} bytes", transferred));
  // The response magic is the minimum proof that we are talking to the expected
  // LY controller and not just any device with the same endpoints.
  if (transferred < 37 || response[0] != 0x03 || response[1] != 0xFF ||
      response[8] != 0x01) {
    log_error(std::format(
        "LY handshake validation failed: transferred={} b0={:#04x} b1={:#04x} b8={:#04x}",
        transferred, response[0], response[1], response[8]));
    return false;
  }

  // Product mode extraction for 0416:5408:
  //   raw response[20] values 0..3 all mean 1
  //   PM = 64 + raw
  //   SUB = response[22] + 1
  //
  // PM/SUB are logged because they are the quickest way to confirm your unit's
  // exact firmware/profile behavior against the Python reference.
  int raw = response[20];
  if (raw <= 3) {
    raw = 1;
  }
  const int pm = 64 + raw;
  const int sub = response[22] + 1;
  log_info(std::format("Trofeo connected: PM={} SUB={}", pm, sub));
  return true;
}

bool TrofeoLyDevice::send_frame(const std::vector<std::uint8_t>& jpeg) {
  if (impl_ == nullptr) {
    return false;
  }
  if (impl_->handle == nullptr) {
    // Caller forgot connect() or reconnect failed. Return false rather than
    // throwing so the daemon can run its normal reconnect path.
    return false;
  }

  // The device wants one full frame at a time. We do not send drawing commands;
  // we send the complete JPEG produced by the renderer.
  const std::size_t total_size = jpeg.size();
  log_debug(std::format("sending JPEG frame: {} bytes", total_size));

  // Match the Python reference exactly: integer division plus one chunk. When
  // the JPEG size is an exact multiple of 496 this creates a final zero-length
  // payload chunk, which is what the current implementation expects.
  std::size_t num_chunks = total_size / kChunkPayloadSize + 1;
  const std::size_t last_chunk_data = total_size % kChunkPayloadSize;

  std::vector<unsigned char> chunks(num_chunks * kChunkSize, 0);
  // Build the entire chunk buffer before writing. This makes packet contents
  // easy to inspect in a debugger and matches the simple Python reference.
  for (std::size_t i = 0; i < num_chunks; ++i) {
    const std::size_t offset = i * kChunkSize;
    const bool is_last = i == num_chunks - 1;
    const std::size_t data_len = is_last ? last_chunk_data : kChunkPayloadSize;

    // 16-byte LY chunk header. Multi-byte fields are little-endian on normal
    // Linux/x86_64. If this ever runs on big-endian hardware, replace memcpy
    // with explicit little-endian writes.
    chunks[offset] = 0x01;
    chunks[offset + 1] = 0xFF;
    const std::uint32_t total_le = static_cast<std::uint32_t>(total_size);
    const std::uint16_t data_le = static_cast<std::uint16_t>(data_len);
    const std::uint16_t count_le = static_cast<std::uint16_t>(num_chunks);
    const std::uint16_t index_le = static_cast<std::uint16_t>(i);
    std::memcpy(chunks.data() + offset + 2, &total_le, sizeof(total_le));
    std::memcpy(chunks.data() + offset + 6, &data_le, sizeof(data_le));
    chunks[offset + 8] = 0x01;
    std::memcpy(chunks.data() + offset + 9, &count_le, sizeof(count_le));
    std::memcpy(chunks.data() + offset + 11, &index_le, sizeof(index_le));

    // Copy this slice of JPEG bytes after the 16-byte header.
    const std::size_t src_offset = i * kChunkPayloadSize;
    // The final chunk may contain fewer than 496 bytes. Padding remains zero.
    const std::size_t copy_len = std::min(data_len, total_size - src_offset);
    std::copy_n(jpeg.data() + src_offset, copy_len,
                chunks.data() + offset + kChunkHeaderSize);
  }

  // 0416:5408 requires total chunk count padded to a multiple of four.
  // Padding bytes are zero and still written to USB.
  const std::size_t remainder = num_chunks % 4;
  if (remainder != 0) {
    num_chunks += 4 - remainder;
  }
  const std::size_t total_bytes = num_chunks * kChunkSize;
  chunks.resize(total_bytes, 0);
  log_trace(std::format(
      "LY frame chunking: jpeg={} chunks={} padded_bytes={}",
      total_size, num_chunks, total_bytes));

  // Send in 4096-byte bursts. The Python reference increments by the burst size
  // even for a final 2048-byte write; keep the same behavior here for parity.
  std::size_t pos = 0;
  while (pos < total_bytes) {
    const std::size_t remaining = total_bytes - pos;
    // Full bursts are 4096 bytes. The final transfer is capped at 2048 bytes to
    // match the observed/reference LY write behavior.
    const int write_size = static_cast<int>(
        remaining >= kUsbBurstSize ? kUsbBurstSize : std::min<std::size_t>(2048, remaining));
    int transferred = 0;
    const int rc = libusb_bulk_transfer(
        impl_->handle, kEpWrite, chunks.data() + pos, write_size,
        &transferred, kTimeoutMs);
    if (rc < 0) {
      log_error(std::format(
          "LY frame write failed at pos={} size={}: {}",
          pos, write_size, libusb_error_name(rc)));
      return false;
    }
    log_trace(std::format(
        "LY frame write pos={} requested={} transferred={}",
        pos, write_size, transferred));
    pos += kUsbBurstSize;
  }

  // After the frame bytes are written, the controller returns an ACK packet.
  // The current app only checks that the read succeeded.
  unsigned char ack[512] = {};
  int transferred = 0;
  const int rc = libusb_bulk_transfer(impl_->handle, kEpRead, ack, sizeof(ack),
                                     &transferred, 1000);
  if (rc < 0) {
    log_error(std::format("LY ACK read failed: {}", libusb_error_name(rc)));
    return false;
  }
  log_debug(std::format("LY ACK read {} bytes", transferred));
  return true;
}

void TrofeoLyDevice::close() {
  if (impl_ == nullptr) {
    return;
  }
  if (impl_->handle != nullptr) {
    log_debug("closing Trofeo USB handle");
    // Release before close so the kernel can rebind or another process can
    // claim the interface after this app exits.
    libusb_release_interface(impl_->handle, kInterface);
    libusb_close(impl_->handle);
    impl_->handle = nullptr;
  }
}

}  // namespace trofeo
