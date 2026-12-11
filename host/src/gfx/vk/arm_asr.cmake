# Arm Accuracy Super Resolution (Arm ASR, MIT): FSR 2.2.2 fork with
# fragment-shader passes, used as upscale.mode=armasr on the Vulkan backend.
# See host/src/gfx/THIRD_PARTY_ARM_ASR.md.
#
# Provides ma_arm_asr (static, built-in Vulkan backend + prebuilt SPIR-V
# blobs, no volk) and defines MA_ARM_ASR=1 for its users. The source is
# fetched at a pinned commit; offline builds can point
# FETCHCONTENT_SOURCE_DIR_MA_ARM_ASR_SRC at a local checkout of that commit.
# Include once per project; guarded so the test fragments can share it.
if(TARGET ma_arm_asr)
  return()
endif()

include(FetchContent)
FetchContent_Declare(ma_arm_asr_src
  URL https://github.com/arm/accuracy-super-resolution-generic-library/archive/0501f490bd9946a2e1806b5363d7ab8a9a6a5e0a.tar.gz
  URL_HASH SHA256=4be2c6387eaab43213be919c49b8b40a0af237311172632ca9420064cd2e2e08
  # Desktop-only fix (Android skips the filter it relaxes): unified-memory
  # devices such as lavapipe in CI have no host-invisible device-local type.
  PATCH_COMMAND ${CMAKE_COMMAND} -P ${CMAKE_CURRENT_LIST_DIR}/arm_asr_patch.cmake
  # Sources only: the upstream CMakeLists drives a Windows shader compiler,
  # so point SOURCE_SUBDIR at a directory without one.
  SOURCE_SUBDIR ma-sources-only)
FetchContent_MakeAvailable(ma_arm_asr_src)
set(_asr ${ma_arm_asr_src_SOURCE_DIR})

add_library(ma_arm_asr STATIC
  ${_asr}/src/shared/ffxm_assert.cpp
  ${_asr}/src/shared/ffxm_object_management.cpp
  ${_asr}/src/components/fsr2/ffxm_fsr2.cpp
  ${_asr}/src/backends/vk/ffxm_vk.cpp
  ${_asr}/src/backends/vk/ffxm_hash.cpp
  ${_asr}/src/backends/shared/ffxm_shader_blobs.cpp
  ${_asr}/src/backends/shared/blob_accessors/ffxm_fsr2_shaderblobs.cpp)
target_include_directories(ma_arm_asr SYSTEM PUBLIC
  ${_asr}/include
  ${_asr}/include/host
  ${_asr}/include/host/backends/vk)
target_include_directories(ma_arm_asr SYSTEM PRIVATE
  ${_asr}
  ${_asr}/include/gpu
  ${_asr}/src/components
  ${_asr}/src/backends/shared
  ${_asr}/src/backends/shared/blob_accessors/prebuilt_shaders
  ${_asr}/src/backends/vk)
set_target_properties(ma_arm_asr PROPERTIES CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON POSITION_INDEPENDENT_CODE ON)
# Huge prebuilt-shader blob TU: optimizing it OOMs small build machines.
set_source_files_properties(${_asr}/src/backends/shared/blob_accessors/ffxm_fsr2_shaderblobs.cpp
  PROPERTIES COMPILE_OPTIONS -O0)
# Upstream relies on MSVC's transitive headers (size_t, wcscpy, ...).
target_compile_options(ma_arm_asr PRIVATE -w "SHELL:-include cstddef" "SHELL:-include cstdlib"
  "SHELL:-include cstring" "SHELL:-include cwchar")
target_compile_definitions(ma_arm_asr PUBLIC MA_ARM_ASR=1)
# Registers the FSR2 shader blobs in ffxm_shader_blobs.cpp (empty otherwise).
target_compile_definitions(ma_arm_asr PRIVATE FFXM_FSR=1)
if(ANDROID)
  target_compile_definitions(ma_arm_asr PRIVATE VK_USE_PLATFORM_ANDROID_KHR=1)
else()
  find_path(_ma_asr_vk_include vulkan/vulkan.h REQUIRED)
  target_include_directories(ma_arm_asr SYSTEM PUBLIC ${_ma_asr_vk_include})
endif()
