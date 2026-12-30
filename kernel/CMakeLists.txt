cmake_minimum_required(VERSION 3.20)
project(pocketnt CXX ASM)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()

file(GLOB POCKETNT_SOURCES CONFIGURE_DEPENDS src/*.cpp src/*.S src/nt/*.cpp src/win32k/*.cpp)
add_executable(pocketnt ${POCKETNT_SOURCES})

# x18 holds the Windows TEB while Windows code runs; the kernel must never use it.
target_compile_options(pocketnt PRIVATE -ffixed-x18 -fno-sanitize=shadow-call-stack
  -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fno-rtti)
# Static, so the only host code the seccomp filter lets through is this binary and the vDSO.
# Far from where programs are: those that cannot be moved are for 0x400000, where static programs are too.
target_link_options(pocketnt PRIVATE -static -Wl,-z,noexecstack -Wl,--image-base=0x1F00000000)

# Makes the root filesystem from an image, in the app and on a computer.
file(GLOB PNTSETUP_SOURCES CONFIGURE_DEPENDS ../setup/*.cpp)
add_executable(pntsetup ${PNTSETUP_SOURCES})
target_compile_options(pntsetup PRIVATE -O2 -Wall -Wextra)
if(ANDROID)
  target_link_options(pntsetup PRIVATE -static)
endif()

# Shared Vulkan ICD bridge components (ring dispatcher, daemon control loop, portable ICD client).
add_library(pntvk_bridge STATIC
  ../driver/vulkan/server_dispatch.cpp
  ../driver/vulkan/daemon_loop.cpp
  ../driver/vulkan/icd_client.cpp)
target_compile_options(pntvk_bridge PRIVATE -Wall -Wextra -Wno-unused-parameter -fno-rtti)

# The process with the phone's Vulkan driver: an ordinary Android program, for Android 13 (Vulkan
# 1.3) and later. On older versions it does not start, and there is only the software adapter.
if(ANDROID)
  set(PNT_ADRENOTOOLS_DIR "${CMAKE_CURRENT_SOURCE_DIR}/../driver/third_party/libadrenotools")
  set(PNT_HAVE_ADRENOTOOLS OFF)
  if(EXISTS "${PNT_ADRENOTOOLS_DIR}/CMakeLists.txt")
    add_subdirectory("${PNT_ADRENOTOOLS_DIR}" "${CMAKE_CURRENT_BINARY_DIR}/adrenotools")
    target_compile_options(adrenotools PRIVATE -Wno-missing-designated-field-initializers)
    target_compile_options(linkernsbypass PRIVATE -Wno-missing-designated-field-initializers -Wno-format-truncation)
    target_compile_options(hook_impl PRIVATE -Wno-missing-designated-field-initializers)
    set(PNT_HAVE_ADRENOTOOLS ON)
  endif()
  file(GLOB PNTGPU_SOURCES CONFIGURE_DEPENDS ../driver/gpu/*.cpp)
  add_executable(pntgpu ${PNTGPU_SOURCES} ../driver/common/vk_loader.cpp)
  target_compile_definitions(pntgpu PRIVATE VK_NO_PROTOTYPES)
  target_compile_options(pntgpu PRIVATE --target=aarch64-linux-android33
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers)
  target_link_options(pntgpu PRIVATE --target=aarch64-linux-android33 -static-libstdc++)
  target_link_libraries(pntgpu PRIVATE nativewindow dl log)
  if(PNT_HAVE_ADRENOTOOLS)
    target_compile_definitions(pntgpu PRIVATE POCKETNT_HAVE_ADRENOTOOLS)
    target_link_libraries(pntgpu PRIVATE adrenotools)
  endif()
  # The standalone Vulkan ICD daemon for Windows Vulkan programs (driver/vulkan).
  add_executable(pntvk ../driver/vulkan/main.cpp ../driver/vulkan/triangle.cpp ../driver/common/vk_loader.cpp)
  target_compile_definitions(pntvk PRIVATE VK_NO_PROTOTYPES)
  target_compile_options(pntvk PRIVATE --target=aarch64-linux-android33
    -Wall -Wextra -Wno-unused-parameter -Wno-missing-field-initializers -fno-rtti)
  target_link_options(pntvk PRIVATE --target=aarch64-linux-android33 -static-libstdc++)
  target_link_libraries(pntvk PRIVATE pntvk_bridge dl log)
  if(PNT_HAVE_ADRENOTOOLS)
    target_compile_definitions(pntvk PRIVATE POCKETNT_HAVE_ADRENOTOOLS)
    target_link_libraries(pntvk PRIVATE adrenotools)
  endif()
  # The standalone OpenGL ES 3.x daemon (probe + triangle self-test) for future OpenGL 3+ support.
  add_executable(pntgl ../driver/gl/main.cpp ../driver/gl/glsl_es.cpp)
  target_compile_options(pntgl PRIVATE --target=aarch64-linux-android29
    -Wall -Wextra -Wno-unused-parameter -fno-rtti)
  target_link_options(pntgl PRIVATE --target=aarch64-linux-android29 -static-libstdc++)
  target_link_libraries(pntgl PRIVATE EGL GLESv3)
  # The process with the phone's audio.
  add_executable(pntsound ../driver/sound/main.cpp)
  target_compile_options(pntsound PRIVATE -Wall -Wextra)
  target_link_options(pntsound PRIVATE -static-libstdc++)
  target_link_libraries(pntsound PRIVATE aaudio log)
  # Tiny JNI bridge for zero-copy AHardwareBuffer frames from pntgpu to Android.
  add_library(pntbuf SHARED jni/zc_jni.cpp)
  target_compile_options(pntbuf PRIVATE -Wall -Wextra -Wno-unused-parameter -fno-rtti -fno-exceptions)
  target_link_options(pntbuf PRIVATE -static-libstdc++)
  target_link_libraries(pntbuf PRIVATE nativewindow android log)
endif()
