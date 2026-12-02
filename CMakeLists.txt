cmake_minimum_required(VERSION 3.30)

project(trofeo_dashboard
  VERSION 0.1.1
  LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 26)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Keep all external dependencies discovered through pkg-config because the
# project targets Linux packages such as libcairo2-dev and libusb-1.0-0-dev.
# These checks are intentionally optional except for pkg-config itself: each
# probe executable should build when only the dependencies it actually needs are
# installed.
find_package(PkgConfig REQUIRED)
pkg_check_modules(CAIRO cairo)
pkg_check_modules(TURBOJPEG libturbojpeg)
pkg_check_modules(LIBUSB libusb-1.0)

set(TROFEO_INSTALL_TARGETS)

# Shared code that has no Linux sensor, render, JPEG, or USB dependency. This
# lets tiny diagnostic tools reuse logging without forcing unrelated packages to
# be installed.
add_library(trofeo-common STATIC
  src/log.cpp
)

target_compile_features(trofeo-common PUBLIC cxx_std_26)

target_include_directories(trofeo-common PUBLIC
  include
)

target_compile_options(trofeo-common PRIVATE
  -Wall -Wextra -Wpedantic
)

# Sensor probe dependency profile:
#   needs LinuxSensors + logging
#   does not need Cairo/TurboJPEG
#   does not need libusb or the Trofeo display
#
# Build this first on the target machine to verify CPU/GPU/NVMe/UPS discovery
# before worrying about rendering or USB transfer.
add_executable(trofeo-sensor-probe
  src/linux_sensors.cpp
  src/sensor_probe.cpp
)

target_compile_features(trofeo-sensor-probe PRIVATE cxx_std_26)

target_compile_options(trofeo-sensor-probe PRIVATE
  -Wall -Wextra -Wpedantic
)

target_link_libraries(trofeo-sensor-probe PRIVATE
  trofeo-common
  ${CMAKE_DL_LIBS}
)

list(APPEND TROFEO_INSTALL_TARGETS trofeo-sensor-probe)

if(CAIRO_FOUND AND TURBOJPEG_FOUND)
  # Render core dependency profile:
  #   Cairo turns metric structs into an RGBA image.
  #   TurboJPEG compresses that image into the exact payload sent to the LCD.
  #
  # This is kept separate from USB so layout can be tested by writing a JPEG to
  # disk even when the display is not attached.
  add_library(trofeo-render-core STATIC
    src/dashboard.cpp
    src/jpeg_encoder.cpp
  )

  target_compile_features(trofeo-render-core PUBLIC cxx_std_26)

  target_include_directories(trofeo-render-core PUBLIC
    include
    ${CAIRO_INCLUDE_DIRS}
    ${TURBOJPEG_INCLUDE_DIRS}
  )

  target_compile_options(trofeo-render-core PRIVATE
    -Wall -Wextra -Wpedantic
    ${CAIRO_CFLAGS_OTHER}
    ${TURBOJPEG_CFLAGS_OTHER}
  )

  target_link_directories(trofeo-render-core PUBLIC
    ${CAIRO_LIBRARY_DIRS}
    ${TURBOJPEG_LIBRARY_DIRS}
  )

  target_link_libraries(trofeo-render-core PUBLIC
    trofeo-common
    ${CAIRO_LIBRARIES}
    ${TURBOJPEG_LIBRARIES}
  )
else()
  message(WARNING "cairo or libturbojpeg was not found; render targets will not be built.")
endif()

if(LIBUSB_FOUND AND TARGET trofeo-render-core)
  # Display probe dependency profile:
  #   render core creates a real dashboard JPEG
  #   trofeo_ly.cpp sends it over the same LY/libusb transport as the daemon
  #
  # This executable deliberately avoids LinuxSensors so display communication can
  # be debugged without depending on NVML, hwmon, NUT, or mounted filesystems.
  add_executable(trofeo-display-probe
    src/display_probe.cpp
    src/trofeo_ly.cpp
  )

  target_compile_features(trofeo-display-probe PRIVATE cxx_std_26)

  target_include_directories(trofeo-display-probe PRIVATE
    include
    ${LIBUSB_INCLUDE_DIRS}
  )

  target_compile_options(trofeo-display-probe PRIVATE
    -Wall -Wextra -Wpedantic
    ${LIBUSB_CFLAGS_OTHER}
  )

  target_link_directories(trofeo-display-probe PRIVATE
    ${LIBUSB_LIBRARY_DIRS}
  )

  target_link_libraries(trofeo-display-probe PRIVATE
    trofeo-render-core
    ${LIBUSB_LIBRARIES}
  )

  # Final daemon: combines all pieces. By the time this is run, the expected
  # bring-up sequence is:
  #   1. trofeo-sensor-probe proves metric discovery.
  #   2. trofeo-render-preview proves layout/JPEG generation.
  #   3. trofeo-display-probe proves USB display communication.
  add_executable(trofeo-dashboard
    src/config.cpp
    src/linux_sensors.cpp
    src/main.cpp
    src/trofeo_ly.cpp
  )

  target_compile_features(trofeo-dashboard PRIVATE cxx_std_26)

  target_include_directories(trofeo-dashboard PRIVATE
    include
    ${LIBUSB_INCLUDE_DIRS}
  )

  target_compile_options(trofeo-dashboard PRIVATE
    -Wall -Wextra -Wpedantic
    ${LIBUSB_CFLAGS_OTHER}
  )

  target_link_directories(trofeo-dashboard PRIVATE
    ${LIBUSB_LIBRARY_DIRS}
  )

  target_link_libraries(trofeo-dashboard PRIVATE
    trofeo-render-core
    ${LIBUSB_LIBRARIES}
    ${CMAKE_DL_LIBS}
  )

  list(APPEND TROFEO_INSTALL_TARGETS trofeo-display-probe)
  list(APPEND TROFEO_INSTALL_TARGETS trofeo-dashboard)
else()
  message(WARNING "libusb-1.0 or render dependencies were not found; display USB targets will not be built.")
endif()

if(TARGET trofeo-render-core)
  # Pure render preview. It uses deterministic fake values and writes JPEGs to
  # disk, making visual layout changes testable on any machine with Cairo and
  # TurboJPEG.
  add_executable(trofeo-render-preview
    src/render_preview.cpp
  )

  target_compile_features(trofeo-render-preview PRIVATE cxx_std_26)

  target_compile_options(trofeo-render-preview PRIVATE
    -Wall -Wextra -Wpedantic
  )

  target_link_libraries(trofeo-render-preview PRIVATE
    trofeo-render-core
  )

  list(APPEND TROFEO_INSTALL_TARGETS trofeo-render-preview)
endif()

install(TARGETS ${TROFEO_INSTALL_TARGETS} RUNTIME DESTINATION bin)

# Install auxiliary production files explicitly from the source tree
install(FILES systemd/trofeo-dashboard.service DESTINATION lib/systemd/system)
install(FILES deploy/99-trofeo.rules DESTINATION lib/udev/rules.d)

# --- CPack Configuration for Ubuntu (.deb) ---
set(CPACK_PACKAGE_NAME "trofeo-dashboard")
set(CPACK_PACKAGE_VERSION ${PROJECT_VERSION})
set(CPACK_PACKAGE_CONTACT "André Oriani <aoriani@gmail.com>")
set(CPACK_PACKAGE_DESCRIPTION "Hardware monitoring dashboard for Trofeo Vision LCD")

# Maintainer scripts for automatic service management and udev reload
set(CPACK_DEBIAN_PACKAGE_CONTROL_EXTRA
  "${CMAKE_CURRENT_SOURCE_DIR}/deploy/control/postinst"
  "${CMAKE_CURRENT_SOURCE_DIR}/deploy/control/prerm"
  "${CMAKE_CURRENT_SOURCE_DIR}/deploy/control/postrm")
set(CPACK_DEBIAN_PACKAGE_CONTROL_STRICT_PERMISSION ON)

# Specify the package generator (DEB for Ubuntu/Debian)
set(CPACK_GENERATOR "DEB")
set(CPACK_INSTALL_DEFAULT_DIRECTORY_PERMISSIONS
  OWNER_READ OWNER_WRITE OWNER_EXECUTE GROUP_READ GROUP_EXECUTE WORLD_READ WORLD_EXECUTE)

# Define dependencies required by the binary
set(CPACK_DEBIAN_PACKAGE_DEPENDS "libcairo2, libusb-1.0-0, libturbojpeg0")

# Set package priority and section
set(CPACK_DEBIAN_PACKAGE_SECTION "utils")
set(CPACK_DEBIAN_PACKAGE_PRIORITY "optional")

include(CPack)

include(CTest)
if(BUILD_TESTING AND CMAKE_SYSTEM_NAME STREQUAL "Linux")
  # Exercise the actual dlopen/sampling path without unplugging real hardware.
  add_library(trofeo-fake-nvml SHARED tests/fake_nvml.cpp)
  set_target_properties(trofeo-fake-nvml PROPERTIES
    OUTPUT_NAME nvidia-ml SOVERSION 1
    LIBRARY_OUTPUT_DIRECTORY "${CMAKE_CURRENT_BINARY_DIR}/test-libs")
  add_executable(trofeo-gpu-hotplug-test tests/gpu_hotplug_test.cpp src/linux_sensors.cpp)
  target_link_libraries(trofeo-gpu-hotplug-test PRIVATE trofeo-common ${CMAKE_DL_LIBS})
  target_compile_options(trofeo-gpu-hotplug-test PRIVATE -Wall -Wextra -Wpedantic)
  add_dependencies(trofeo-gpu-hotplug-test trofeo-fake-nvml)
  add_test(NAME gpu-hotplug COMMAND ${CMAKE_COMMAND} -E env
    "LD_LIBRARY_PATH=$<TARGET_FILE_DIR:trofeo-fake-nvml>"
    $<TARGET_FILE:trofeo-gpu-hotplug-test>)
  set_tests_properties(gpu-hotplug PROPERTIES TIMEOUT 30)

  if(TARGET trofeo-render-core)
    add_executable(trofeo-render-layout-test tests/render_layout_test.cpp)
    target_link_libraries(trofeo-render-layout-test PRIVATE trofeo-render-core)
    target_link_options(trofeo-render-layout-test PRIVATE -Wl,--wrap=cairo_show_text)
    target_compile_options(trofeo-render-layout-test PRIVATE -Wall -Wextra -Wpedantic)
    add_test(NAME render-layout COMMAND trofeo-render-layout-test)
  endif()
endif()
