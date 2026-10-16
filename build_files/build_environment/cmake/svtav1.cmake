# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

set(SVTAV1_EXTRA_ARGS
  -DBUILD_SHARED_LIBS=OFF
  -DBUILD_APPS=OFF
  -DBUILD_TESTING=OFF
  -DCMAKE_POSITION_INDEPENDENT_CODE=ON
  -DCMAKE_INSTALL_LIBDIR=lib
)

if(WIN32)
  # SVT's SIMD implementations require Clang on Windows ARM64. Use the same
  # compiler on x64 too.
  list(APPEND SVTAV1_EXTRA_ARGS
    -DCMAKE_C_COMPILER=${LIBDIR}/llvm/bin/clang-cl.exe
    -DCMAKE_CXX_COMPILER=${LIBDIR}/llvm/bin/clang-cl.exe
  )
  if(BLENDER_PLATFORM_WINDOWS_ARM)
    list(APPEND SVTAV1_EXTRA_ARGS
      -DCMAKE_C_FLAGS_INIT=--target=arm64-pc-windows-msvc
      -DCMAKE_CXX_FLAGS_INIT=--target=arm64-pc-windows-msvc
    )
  else()
    list(APPEND SVTAV1_EXTRA_ARGS -DCMAKE_ASM_NASM_COMPILER=${NASM_PATH})
  endif()
elseif(NOT BLENDER_PLATFORM_ARM)
  list(APPEND SVTAV1_EXTRA_ARGS
    -DCMAKE_ASM_NASM_COMPILER=${LIBDIR}/nasm/bin/nasm
  )
endif()

ExternalProject_Add(external_svtav1
  URL file://${PACKAGE_DIR}/${SVTAV1_FILE}
  URL_HASH ${SVTAV1_HASH_TYPE}=${SVTAV1_HASH}
  DOWNLOAD_DIR ${DOWNLOAD_DIR}
  PREFIX ${BUILD_DIR}/svtav1
  CMAKE_GENERATOR ${PLATFORM_ALT_GENERATOR}

  # Avoid zero-sized aligned allocations, which can fail with TBB's malloc proxy.
  # Backport of upstream 1fe720cd506.
  PATCH_COMMAND ${PATCH_CMD} --verbose -p 1 -N -d
    ${BUILD_DIR}/svtav1/src/external_svtav1 <
    ${PATCH_DIR}/svt_windows_zero_alloc.diff

  CMAKE_ARGS
    -DCMAKE_INSTALL_PREFIX=${LIBDIR}/svtav1
    ${DEFAULT_CMAKE_FLAGS}
    ${SVTAV1_EXTRA_ARGS}

  INSTALL_DIR ${LIBDIR}/svtav1
)

if(WIN32)
  add_dependencies(external_svtav1 external_llvm)
else()
  if(NOT BLENDER_PLATFORM_ARM)
    add_dependencies(external_svtav1 external_nasm)
  endif()
  harvest(external_svtav1 svtav1/lib ffmpeg/lib "*.a")
endif()
