# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# CMAKE_PROJECT_INCLUDE hook for device dependency builds. Apple ld otherwise
# deletes its temporary LTO objects before a later dsymutil invocation can read
# their debug information. Keep a separate path for every linked target.
if(CMAKE_SYSTEM_NAME STREQUAL "iOS")
  add_link_options(
    "LINKER:-object_path_lto,${CMAKE_BINARY_DIR}/CMakeFiles/$<TARGET_PROPERTY:NAME>.lto.o"
  )
endif()
