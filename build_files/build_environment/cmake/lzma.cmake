# SPDX-FileCopyrightText: 2002-2022 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

set(LZMA_PATCH_CMD echo .)
set(LZMA_CONFIGURATION_ARGS
  --disable-shared
)

if(OHOS)
  # Since `configure` doesn't know `ohos`, we give it `musl` instead
  set(CONFIGURE_ARCH ${OHOS_TOOLCHAIN_NAME})
  string(REPLACE "ohos" "musl" CONFIGURE_ARCH ${CONFIGURE_ARCH})
  set(LZMA_CONFIGURATION_ARGS ${LZMA_CONFIGURATION_ARGS} --host=${CONFIGURE_ARCH})
endif()

ExternalProject_Add(external_lzma
  URL file://${PACKAGE_DIR}/${LZMA_FILE}
  DOWNLOAD_DIR ${DOWNLOAD_DIR}
  URL_HASH ${LZMA_HASH_TYPE}=${LZMA_HASH}
  PREFIX ${BUILD_DIR}/lzma
  PATCH_COMMAND ${LZMA_PATCH_CMD}

  CONFIGURE_COMMAND ${CONFIGURE_ENV} &&
    cd ${BUILD_DIR}/lzma/src/external_lzma/ &&
    ${CONFIGURE_COMMAND} --prefix=${LIBDIR}/lzma ${LZMA_CONFIGURATION_ARGS}

  BUILD_COMMAND ${CONFIGURE_ENV} &&
    cd ${BUILD_DIR}/lzma/src/external_lzma/ &&
    make -j${MAKE_THREADS}

  INSTALL_COMMAND ${CONFIGURE_ENV} &&
    cd ${BUILD_DIR}/lzma/src/external_lzma/ &&
    make install

  INSTALL_DIR ${LIBDIR}/lzma
)
