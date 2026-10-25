# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# CMake toolchain file wrapper around the HarmonyOS CMake toolchain
# ----------------------------------------------------------------------------

#cmake_minimum_required(VERSION 3.4.1...3.28)

# ----------------------------------------------------------------------------
# Lazy toolchain check
if(NOT DEFINED OHOS_SDK_ROOT)
  if(DEFINED ENV{OHOS_SDK_ROOT})
    set(OHOS_SDK_ROOT $ENV{OHOS_SDK_ROOT})
  else()
    message(FATAL_ERROR
      "Failed to infer the HarmonyOS SDK location: OHOS_SDK_ROOT is empty."
    )
  endif()
endif()

set(OHOS_TOOLCHAIN_FILE "${OHOS_SDK_ROOT}/sdk/default/openharmony/native/build/cmake/ohos.toolchain.cmake")

if(NOT EXISTS ${OHOS_TOOLCHAIN_FILE})
  message(FATAL_ERROR
    "Could not find HarmonyOS toolchain-file at ${OHOS_TOOLCHAIN_FILE}."
  )
else()
  message(STATUS "Using HarmonyOS SDK: ${OHOS_SDK_ROOT}")
endif()

# ----------------------------------------------------------------------------

include(${OHOS_TOOLCHAIN_FILE})

# ----------------------------------------------------------------------------

set(OHOS_STRIP "${TOOLCHAIN_BIN_PATH}/llvm-strip${HOST_SYSTEM_EXE_SUFFIX}")
set(OHOS_OBJCOPY "${TOOLCHAIN_BIN_PATH}/llvm-objcopy${HOST_SYSTEM_EXE_SUFFIX}")
set(CMAKE_STRIP "${OHOS_STRIP}" CACHE FILEPATH "")
set(CMAKE_OBJCOPY "${OHOS_OBJCOPY}" CACHE FILEPATH "")
