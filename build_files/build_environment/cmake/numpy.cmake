# SPDX-FileCopyrightText: 2017-2022 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

if(WIN32)
  file(WRITE ${CMAKE_BINARY_DIR}/fix_path.bat
    "set PATH=${LIBDIR}/python;${LIBDIR}/python/scripts;%PATH%\n"
  )
  set(NUMPY_CONF ${CMAKE_BINARY_DIR}/fix_path.bat)
else()
  set(NUMPY_CONF
    export CYTHON=${HOST_LIBDIR}/python/bin/cython &&
    export PATH=${HOST_LIBDIR}/python/bin:$ENV{PATH}
  )

  if(CMAKE_CROSSCOMPILING)
    # Constrain pkg-config to avoid picking up host libs.
    set(NUMPY_CONF
      ${NUMPY_CONF} &&
      export PKG_CONFIG_LIBDIR=${LIBDIR}/python/lib/pkgconfig
    )
  endif()
endif()

# MESON_CROSSFILE_ARG (set in options.cmake per-platform) is `--cross-file <path>` for plain
# meson invocations; pip's meson-python backend instead needs it as a single config-setting.
set(NUMPY_CROSSFILE_ARG "")
if(MESON_CROSSFILE_ARG)
  list(GET MESON_CROSSFILE_ARG 1 _numpy_crossfile_path)
  set(NUMPY_CROSSFILE_ARG "-Csetup-args=--cross-file=${_numpy_crossfile_path}")
  unset(_numpy_crossfile_path)
endif()

ExternalProject_Add(external_numpy
  URL file://${PACKAGE_DIR}/${NUMPY_FILE}
  DOWNLOAD_DIR ${DOWNLOAD_DIR}
  URL_HASH ${NUMPY_HASH_TYPE}=${NUMPY_HASH}
  PREFIX ${BUILD_DIR}/numpy
  PATCH_COMMAND ${NUMPY_PATCH}
  CONFIGURE_COMMAND ""
  BUILD_IN_SOURCE 1

  # Use an explicit --prefix for cross-compilation builds, without which the library will get installed in
  # the python_crossenv site-package instead of the proper $LIBIDR.
  BUILD_COMMAND ${NUMPY_CONF} && ${PYTHON_CROSSENV_BINARY} -m pip install
      --no-build-isolation
      --prefix=${LIBDIR}/python
      ${NUMPY_CROSSFILE_ARG}
      .

  INSTALL_COMMAND ""
)

add_dependencies(
  external_numpy
  external_python
  external_python_site_packages
)

if(NOT CMAKE_CROSSCOMPILING)
  # Cython is a host build tool. Cross-compilation fetches it from HOST_LIBDIR, do not build while cross-compiling.
  add_dependencies(
    external_numpy
    external_cython
  )
endif()

if(CMAKE_CROSSCOMPILING)
  add_dependencies(
    external_numpy
    external_python_crossenv
  )
endif()
