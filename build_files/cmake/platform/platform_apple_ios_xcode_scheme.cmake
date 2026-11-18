# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Make the Xcode `install` scheme run `Blender.app`.
#
# On iOS the install step completes and signs the `blender` target product in place, so the
# `install` scheme is what should be run. CMake cannot set an executable on its built-in
# `install` target, so copy the `blender` scheme runnable into the generated `install` scheme.
#
# Usage: cmake -DBUILD_DIR=<build dir> -P platform_apple_ios_xcode_scheme.cmake
#
# NOTE: CMake rewrites the schemes when it re-runs (e.g. ZERO_CHECK after a CMake file change),
# run `make project_ios` again to restore it.

set(_schemes_dir "${BUILD_DIR}/Blender.xcodeproj/xcshareddata/xcschemes")
set(_blender_scheme "${_schemes_dir}/blender.xcscheme")
set(_install_scheme "${_schemes_dir}/install.xcscheme")

if(NOT EXISTS "${_blender_scheme}" OR NOT EXISTS "${_install_scheme}")
  message(WARNING "Xcode schemes not found in \"${_schemes_dir}\", "
    "the install scheme executable is not set (needs CMAKE_XCODE_GENERATE_SCHEME=ON).")
  return()
endif()

file(READ "${_install_scheme}" _install)
if(_install MATCHES "<BuildableProductRunnable")
  return()
endif()

# First runnable in the `blender` scheme (CMake regex has no non-greedy match).
file(READ "${_blender_scheme}" _blender)
string(FIND "${_blender}" "<BuildableProductRunnable" _begin)
string(FIND "${_blender}" "</BuildableProductRunnable>" _end)
if(_begin EQUAL -1 OR _end EQUAL -1)
  message(WARNING "No runnable found in \"${_blender_scheme}\".")
  return()
endif()
math(EXPR _length "${_end} - ${_begin} + 27") # 27 = length of `</BuildableProductRunnable>`.
string(SUBSTRING "${_blender}" ${_begin} ${_length} _runnable)

# Insert the runnable right after the opening tag of the Run and Profile actions.
foreach(_action LaunchAction ProfileAction)
  string(FIND "${_install}" "<${_action}" _action_begin)
  if(_action_begin EQUAL -1)
    continue()
  endif()
  string(SUBSTRING "${_install}" ${_action_begin} -1 _tail)
  string(FIND "${_tail}" ">" _tag_end)
  math(EXPR _slash "${_tag_end} - 1")
  string(SUBSTRING "${_tail}" ${_slash} 1 _before_end)
  if(_before_end STREQUAL "/")
    # Self-closing `<ProfileAction ... />`, open it to hold the runnable.
    math(EXPR _split "${_action_begin} + ${_slash}")
    math(EXPR _after "${_split} + 2")
    string(SUBSTRING "${_install}" 0 ${_split} _head)
    string(SUBSTRING "${_install}" ${_after} -1 _rest)
    set(_install "${_head}>\n      ${_runnable}\n   </${_action}>${_rest}")
  else()
    math(EXPR _split "${_action_begin} + ${_tag_end} + 1")
    string(SUBSTRING "${_install}" 0 ${_split} _head)
    string(SUBSTRING "${_install}" ${_split} -1 _rest)
    set(_install "${_head}\n      ${_runnable}${_rest}")
  endif()
endforeach()

file(WRITE "${_install_scheme}" "${_install}")
message(STATUS "Xcode install scheme now runs Blender.app")
