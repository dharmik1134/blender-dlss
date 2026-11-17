# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Run after installing the runtime and before Xcode signs the enclosing app.
# Use the first valid local signing identity, as in the original iOS branch.

set(_runtime_symbol_args)
if(NOT "$ENV{DWARF_DSYM_FOLDER_PATH}" STREQUAL "")
  list(APPEND _runtime_symbol_args --dsym-dir "$ENV{DWARF_DSYM_FOLDER_PATH}")
  list(APPEND _runtime_symbol_args --symbols-root "$ENV{DWARF_DSYM_FOLDER_PATH}")
  foreach(_symbol_root IN LISTS _apple_runtime_symbol_roots)
    list(APPEND _runtime_symbol_args --symbols-root "${_symbol_root}")
  endforeach()
  if(NOT "$ENV{BUILT_PRODUCTS_DIR}" STREQUAL "")
    list(APPEND _runtime_symbol_args --symbols-root "$ENV{BUILT_PRODUCTS_DIR}")
  endif()
elseif("$ENV{ACTION}" STREQUAL "install")
  message(FATAL_ERROR "Xcode Archive requires DWARF_DSYM_FOLDER_PATH for runtime symbols")
endif()

execute_process(
  COMMAND /usr/bin/xcrun python3 "${CMAKE_CURRENT_LIST_DIR}/apple_package_frameworks.py"
    "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/Blender.app"
    ${_runtime_symbol_args}
  COMMAND_ERROR_IS_FATAL ANY
)
unset(_runtime_symbol_args)
unset(_symbol_root)
unset(_apple_runtime_symbol_roots)

if("$ENV{CODE_SIGNING_ALLOWED}" STREQUAL "NO")
  return()
endif()

execute_process(
  COMMAND /usr/bin/security find-identity -v -p codesigning
  OUTPUT_VARIABLE _signing_identities
  OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY
)
string(REGEX MATCH "^[^\n\"]*\"([^\"\n]+)\"" _signing_identity_match "${_signing_identities}")
set(_signing_identity "${CMAKE_MATCH_1}")
if(NOT _signing_identity)
  message(FATAL_ERROR
    "No valid local code-signing identity was found. "
    "Install a signing certificate, or set CODE_SIGNING_ALLOWED=NO for an unsigned install."
  )
endif()

file(GLOB _signing_libraries LIST_DIRECTORIES TRUE
  "$ENV{DESTDIR}${CMAKE_INSTALL_PREFIX}/Blender.app/Frameworks/*.framework"
)
foreach(_library IN LISTS _signing_libraries)
  # Several versioned dylib names can point to the same file.
  file(REAL_PATH "${_library}" _real_library)
  list(FIND _signed_libraries "${_real_library}" _signed_index)
  if(NOT _signed_index EQUAL -1)
    continue()
  endif()
  execute_process(
    COMMAND /usr/bin/codesign --force --sign "${_signing_identity}" --timestamp=none "${_real_library}"
    COMMAND_ERROR_IS_FATAL ANY
  )
  list(APPEND _signed_libraries "${_real_library}")
endforeach()

unset(_signing_identity)
unset(_signing_identity_match)
unset(_signing_identities)
unset(_signing_libraries)
unset(_signed_libraries)
unset(_signed_index)
unset(_library)
unset(_real_library)
