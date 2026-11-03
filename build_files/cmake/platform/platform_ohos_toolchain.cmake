# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# CMake toolchain file wrapper around the HarmonyOS CMake toolchain
# ----------------------------------------------------------------------------

#cmake_minimum_required(VERSION 3.4.1...3.28)

# ----------------------------------------------------------------------------
# Lazy toolchain check
if(NOT DEFINED OHOS_TOOLCHAIN_FILE)
  if(DEFINED ENV{OHOS_TOOLCHAIN_FILE})
    set(OHOS_TOOLCHAIN_FILE $ENV{OHOS_TOOLCHAIN_FILE})
  endif()
endif()

if(NOT DEFINED OHOS_TOOLCHAIN_FILE)
  if(NOT DEFINED OHOS_SDK_ROOT)
    if(DEFINED ENV{OHOS_SDK_ROOT})
      set(OHOS_SDK_ROOT $ENV{OHOS_SDK_ROOT})
    else()
      message(FATAL_ERROR
        "Unable to find HarmonyOS toolchain file: OHOS_SDK_ROOT or OHOS_TOOLCHAIN_FILE not set"
      )
    endif()
  endif()

  set(OHOS_TOOLCHAIN_FILE "${OHOS_SDK_ROOT}/sdk/default/openharmony/native/build/cmake/ohos.toolchain.cmake")
endif()

if(NOT EXISTS ${OHOS_TOOLCHAIN_FILE})
  message(FATAL_ERROR
    "Unable to find HarmonyOS toolchain file at ${OHOS_TOOLCHAIN_FILE}."
  )
else()
  message(STATUS "Using HarmonyOS toolchain file: ${OHOS_TOOLCHAIN_FILE}")
endif()

# ----------------------------------------------------------------------------

if(NOT DEFINED OHOS_ARCH)
message(FATAL_ERROR
  "No HarmonyOS architecture is set (OHOS_ARCH). NOTE: `make` does this automatically."
)
endif()

# ----------------------------------------------------------------------------

add_compile_options(-Wno-unused-command-line-argument)
add_link_options(-Wno-unused-command-line-argument)

add_definitions(-DVK_USE_PLATFORM_OHOS=1)

# ----------------------------------------------------------------------------

include(${OHOS_TOOLCHAIN_FILE})

# ----------------------------------------------------------------------------

set(OHOS_STRIP "${TOOLCHAIN_BIN_PATH}/llvm-strip${HOST_SYSTEM_EXE_SUFFIX}")
set(OHOS_OBJCOPY "${TOOLCHAIN_BIN_PATH}/llvm-objcopy${HOST_SYSTEM_EXE_SUFFIX}")
set(CMAKE_STRIP "${OHOS_STRIP}" CACHE FILEPATH "")
set(CMAKE_OBJCOPY "${OHOS_OBJCOPY}" CACHE FILEPATH "")
