#pragma once

#include <cstdint>
#include <memory>
#include <vector>

namespace trofeo {

// Minimal libusb wrapper for the Thermalright Trofeo Vision 9.16 LY protocol.
// The public API is intentionally tiny:
//   connect() performs open/claim/handshake
//   send_frame() transfers one complete JPEG
//   close() releases the USB handle
//
// This class does not render and does not read sensors. It only moves JPEG bytes
// to the display using the protocol implemented in src/trofeo_ly.cpp.
class TrofeoLyDevice {
 public:
  // Constructor initializes the libusb context. It may throw if libusb cannot
  // initialize on the target machine.
  TrofeoLyDevice();
  // Destructor releases the interface/handle and exits libusb.
  ~TrofeoLyDevice();

  // The object owns a libusb context and handle, so copying/moving is disabled
  // to avoid double-close or dangling handle problems.
  TrofeoLyDevice(const TrofeoLyDevice&) = delete;
  TrofeoLyDevice& operator=(const TrofeoLyDevice&) = delete;
  TrofeoLyDevice(TrofeoLyDevice&&) = delete;
  TrofeoLyDevice& operator=(TrofeoLyDevice&&) = delete;

  // Returns false if the device is missing, permissions are wrong, or the LY
  // handshake response does not match the expected 0416:5408 profile.
  bool connect();
  // Sends one full JPEG frame. The caller is responsible for producing a
  // native-size 1920x462 JPEG; this function only chunks and transfers it.
  bool send_frame(const std::vector<std::uint8_t>& jpeg);
  // Safe to call more than once. Used by reconnect logic after failed sends.
  void close();

 private:
  struct Impl;
  // Owning PIMPL pointer. C++26 style: no raw owning pointer, no manual delete.
  std::unique_ptr<Impl> impl_;
};

}  // namespace trofeo
