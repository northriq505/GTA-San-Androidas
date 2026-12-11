# shaderc for the native Vulkan backend (docs/modern/02-vulkan-backend.md).
#
# Provides: imported target ma_shaderc (libshaderc + libshaderc_util +
# glslang + SPIRV-Tools, Apache-2.0, same license as the rest of the NDK
# third_party tree).
#
# - Android: builds the NDK's third_party/shaderc sources with ndk-build at
#   build time (the NDK ships Android.mk files, no CMakeLists). Produces
#   static libs for the target ABI under <build>/ma-shaderc-ndk.
# - Desktop (Linux tests): the system shaderc (libshaderc_shared or
#   libshaderc_combined + headers). Fails configure when absent.
#
# Usage (from host/src/gfx/vk/vk_backend.cmake, ANDROID branch):
#   include(${CMAKE_CURRENT_SOURCE_DIR}/src/gfx/vk/shaderc.cmake)
# Result variable: MA_SHADERC_INCLUDE (append to your include dirs).
if(TARGET ma_shaderc)
  return()
endif()

if(ANDROID)
  if(NOT DEFINED ANDROID_NDK)
    if(DEFINED ENV{ANDROID_NDK_ROOT})
      set(ANDROID_NDK "$ENV{ANDROID_NDK_ROOT}")
    elseif(DEFINED ENV{ANDROID_HOME})
      file(GLOB _ndk_dirs "$ENV{ANDROID_HOME}/ndk/*")
      list(SORT _ndk_dirs)
      list(GET _ndk_dirs -1 ANDROID_NDK)
    endif()
  endif()
  if(NOT ANDROID_NDK)
    message(FATAL_ERROR "ma_shaderc: ANDROID_NDK unknown; set ANDROID_NDK_ROOT")
  endif()
  set(MA_SHADERC_NDK_ROOT "${ANDROID_NDK}/sources/third_party/shaderc" CACHE PATH "NDK shaderc sources")
  if(NOT EXISTS "${MA_SHADERC_NDK_ROOT}/Android.mk")
    message(FATAL_ERROR "ma_shaderc: no Android.mk under ${MA_SHADERC_NDK_ROOT}")
  endif()
  find_program(MA_NDK_BUILD_PROGRAM ndk-build PATHS "${ANDROID_NDK}" NO_DEFAULT_PATH REQUIRED)

  # Minimal wrapper project: ndk-build needs an Application.mk + a root
  # Android.mk that pulls in the NDK's shaderc tree.
  set(_ma_shaderc_dir "${CMAKE_CURRENT_BINARY_DIR}/ma-shaderc-ndk")
  file(MAKE_DIRECTORY "${_ma_shaderc_dir}/jni")
  file(WRITE "${_ma_shaderc_dir}/jni/Application.mk"
    "APP_ABI := ${ANDROID_ABI}\nAPP_PLATFORM := android-${ANDROID_PLATFORM_LEVEL}\nAPP_STL := c++_static\n"
    "APP_OPTIM := release\nNDK_TOOLCHAIN_VERSION := clang\n")
  file(WRITE "${_ma_shaderc_dir}/jni/Android.mk"
    "ROOT_SHADERC_PATH := ${MA_SHADERC_NDK_ROOT}\n"
    "include ${MA_SHADERC_NDK_ROOT}/Android.mk\n")

  set(_ma_shaderc_libs
    libshaderc.a libshaderc_util.a libglslang.a libOGLCompiler.a libOSDependent.a
    libSPIRV.a libHLSL.a libSPIRV-Tools.a libSPIRV-Tools-opt.a)
  set(_ma_shaderc_outputs "")
  foreach(_lib IN LISTS _ma_shaderc_libs)
    list(APPEND _ma_shaderc_outputs "${_ma_shaderc_dir}/obj/local/${ANDROID_ABI}/${_lib}")
  endforeach()
  add_custom_command(
    OUTPUT ${_ma_shaderc_outputs}
    COMMAND "${MA_NDK_BUILD_PROGRAM}" NDK_PROJECT_PATH=${_ma_shaderc_dir}
            NDK_APPLICATION_MK=${_ma_shaderc_dir}/jni/Application.mk
            APP_BUILD_SCRIPT=${_ma_shaderc_dir}/jni/Android.mk -j2
    WORKING_DIRECTORY "${_ma_shaderc_dir}"
    COMMENT "ndk-build shaderc (${ANDROID_ABI})"
    VERBATIM)
  add_custom_target(ma_shaderc_build ALL DEPENDS ${_ma_shaderc_outputs})
  add_library(ma_shaderc INTERFACE)
  foreach(_lib IN LISTS _ma_shaderc_libs)
    string(REPLACE ".a" "" _name "${_lib}")
    string(REPLACE "lib" "" _short "${_name}")
    add_library(ma_shaderc_${_short} STATIC IMPORTED GLOBAL)
    set_target_properties(ma_shaderc_${_short} PROPERTIES
      IMPORTED_LOCATION "${_ma_shaderc_dir}/obj/local/${ANDROID_ABI}/${_lib}")
    add_dependencies(ma_shaderc_${_short} ma_shaderc_build)
    target_link_libraries(ma_shaderc INTERFACE ma_shaderc_${_short})
  endforeach()
  set(MA_SHADERC_INCLUDE "${MA_SHADERC_NDK_ROOT}/libshaderc/include")
  target_include_directories(ma_shaderc INTERFACE "${MA_SHADERC_INCLUDE}")
  target_link_libraries(ma_shaderc INTERFACE atomic)
else()
  find_path(MA_SHADERC_INCLUDE shaderc/shaderc.hpp REQUIRED)
  find_library(_ma_shaderc_lib NAMES shaderc_shared shaderc shaderc_combined REQUIRED)
  add_library(ma_shaderc UNKNOWN IMPORTED GLOBAL)
  set_target_properties(ma_shaderc PROPERTIES
    IMPORTED_LOCATION "${_ma_shaderc_lib}"
    INTERFACE_INCLUDE_DIRECTORIES "${MA_SHADERC_INCLUDE}")
endif()
