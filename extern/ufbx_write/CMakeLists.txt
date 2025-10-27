# SPDX-FileCopyrightText: 2025 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

set(INC
  PUBLIC .
)

set(INC_SYS
)

set(SRC
  ufbx_write.c
  ufbx_write.h
  ufbxw_fmtlib.h
  ufbxw_zlib.h
)

set(LIB
)

add_definitions(
)

blender_add_lib(extern_ufbx_write "${SRC}" "${INC}" "${INC_SYS}" "${LIB}")
add_library(bf::extern::ufbx_write ALIAS extern_ufbx_write)
