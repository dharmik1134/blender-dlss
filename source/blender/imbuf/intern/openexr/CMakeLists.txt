# SPDX-FileCopyrightText: 2006 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

set(INC
  .
  ..
  ../..
  ../../../../../intern/utfconv
)

set(INC_SYS
)

set(SRC
  openexr_api.cpp
  openexr_api.h
)

set(LIB
  PRIVATE bf::blenkernel
  PRIVATE bf::blenlib
  PRIVATE bf::dna
  PRIVATE bf::intern::guardedalloc
  PRIVATE bf::intern::clog
  PRIVATE bf::dependencies::openexr
)

if(WIN32 AND WITH_TBB AND EXISTS ${LIBDIR}/tbb/lib/tbbmalloc.lib)
  add_definitions(-DWITH_EXR_TBB_MALLOC)
  list(APPEND INC_SYS ${TBB_INCLUDE_DIRS})
  list(APPEND LIB
    PRIVATE
      optimized ${LIBDIR}/tbb/lib/tbbmalloc.lib
      debug ${LIBDIR}/tbb/lib/tbbmalloc_debug.lib
  )
endif()

blender_add_lib(bf_imbuf_openexr "${SRC}" "${INC}" "${INC_SYS}" "${LIB}")
