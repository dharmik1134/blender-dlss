# SPDX-FileCopyrightText: 2025 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later
#
# CMake scaffolding for USD Direct Viewport module.

if(NOT WITH_USD_DIRECT_VIEWPORT)
  return()
endif()

set(INC
  ../../..                         # source/blender
  ../../../blenkernel              # for BKE_main.hh, BKE_context.hh and related headers
  ../../../blenlib                 # for BLI_threads.h, BLI_task.h
  ../../../makesdna                # for DNA types
  ../../../makesrna                # for RNA_types.hh
  ../../../depsgraph               # for DEG_depsgraph_query.hh via draw intern
  ../../../imbuf                   # for IMB_imbuf.hh
  ../../../io/usd                  # for usd_stage_eval.hh
  ../../../nodes                   # for NOD_shader.h
  ../../../windowmanager           # for WM_api.hh
  ../../../editors/include         # for ED_screen.hh
  ../../../gpu/intern
  ../../intern
  ../eevee
  ../overlay
  ../workbench
  ../../../../../intern/clog
  ../../../../../intern/guardedalloc
)

set(INC_SYS
  ${USD_INCLUDE_DIRS}
  ${BOOST_INCLUDE_DIR}
  ${TBB_INCLUDE_DIRS}
  ${PYTHON_INCLUDE_DIR}
)

set(LIB
  PRIVATE bf::gpu
  PRIVATE bf::intern::guardedalloc
  PRIVATE bf::blenlib
  PRIVATE bf::blenkernel
  PRIVATE bf::depsgraph
  PRIVATE bf::imbuf
  PRIVATE bf::nodes
  PRIVATE ${PYTHON_LIBRARIES}
)

if(WITH_USD)
  list(APPEND LIB
    PRIVATE bf_io_usd
    ${USD_LIBRARIES}
  )
  add_definitions(-DWITH_USD)
endif()

# usd_geometry_processor
set(SRC_USD_GEOMETRY_PROCESSOR
  usd_geometry_processor.cc
  usd_geometry_processor.hh
)
blender_add_lib(bf_draw_usd_geometry_processor "${SRC_USD_GEOMETRY_PROCESSOR}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_resource_cache (includes the co-located per-stage static-analysis cache, which is
# invalidated/cleared in lockstep with the stage cache and shares its filepath normalization).
set(SRC_USD_RESOURCE_CACHE
  usd_resource_cache.cc
  usd_resource_cache.hh
  usd_stage_static_cache.cc
  usd_stage_static_cache.hh
)
blender_add_lib(bf_draw_usd_resource_cache "${SRC_USD_RESOURCE_CACHE}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_direct_source
set(SRC_USD_DIRECT_SOURCE
  usd_direct_source.cc
  usd_direct_source.hh
)
blender_add_lib(bf_draw_usd_direct_source "${SRC_USD_DIRECT_SOURCE}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_direct_draw
set(SRC_USD_DIRECT_DRAW
  usd_direct_draw.cc
  usd_direct_draw.hh
  usd_time_mapping.hh
)
blender_add_lib(bf_draw_usd_direct_draw "${SRC_USD_DIRECT_DRAW}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_mesh_convert
set(SRC_USD_MESH_CONVERT
  usd_mesh_convert.cc
  usd_mesh_convert.hh
)
blender_add_lib(bf_draw_usd_mesh_convert "${SRC_USD_MESH_CONVERT}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_stage_reader
set(SRC_USD_STAGE_READER
  usd_stage_reader.cc
  usd_stage_reader.hh
)
blender_add_lib(bf_draw_usd_stage_reader "${SRC_USD_STAGE_READER}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_material_converter
set(SRC_USD_MATERIAL_CONVERTER
  usd_material_converter.cc
  usd_material_converter.hh
)
blender_add_lib(bf_draw_usd_material_converter "${SRC_USD_MATERIAL_CONVERTER}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_direct_system
set(SRC_USD_DIRECT_SYSTEM
  usd_direct_system.cc
  usd_direct_system.hh
  usd_time_mapping.hh
)
blender_add_lib(bf_draw_usd_direct_system "${SRC_USD_DIRECT_SYSTEM}" "${INC}" "${INC_SYS}" "${LIB}")

# usd_direct_job
set(SRC_USD_DIRECT_JOB
  usd_direct_job.cc
  usd_direct_job.hh
)
set(LIB_USD_DIRECT_JOB
  ${LIB}
  bf_draw_usd_stage_reader
)
blender_add_lib(
  bf_draw_usd_direct_job
  "${SRC_USD_DIRECT_JOB}"
  "${INC}"
  "${INC_SYS}"
  "${LIB_USD_DIRECT_JOB}"
)

# Tests are registered in the parent draw test suite.
