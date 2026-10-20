# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# Install-time script for the iOS app bundle, included by `install(CODE ...)` once everything has
# been installed into the bundle. iOS apps may only contain code in frameworks, so it:
#
# - Moves Python extension modules into `Frameworks/` as one framework per module, as specified by
#   PEP 730. A `.fwork` file is left in place of each `.so` for Python's `AppleFrameworkLoader` to
#   find the framework, see: https://docs.python.org/3/using/ios.html#adding-python-to-an-ios-project
#   Static libraries and object files only used to build extension modules are removed.
# - Moves the bundled shared libraries into `Frameworks/` as one framework per library, updating
#   their install names and the references to them from the executable and the other frameworks.
# - Signs the frameworks with the identity Xcode signs the app with, as iOS refuses to load unsigned
#   binaries. When the app itself was signed already, it is signed again since replacing its nested
#   code invalidates its signature.
#
# Input variables:
# - IOS_BUNDLE_DIR: Absolute path of the app bundle.
# - IOS_PYTHON_DIR: Python library directory (`.../lib/python3.x`), relative to the bundle.
# - IOS_PYTHON_EXT_SUFFIX: Extension module suffix of the bundled Python, e.g.
#   `.cpython-313-iphoneos.so`.
# - IOS_BUNDLE_IDENTIFIER: App bundle identifier, used when not installing from Xcode.

set(IOS_FRAMEWORKS_DIR "${IOS_BUNDLE_DIR}/Frameworks")
set(IOS_SHARED_LIB_PATH "${IOS_BUNDLE_DIR}/Assets/lib")

# Prefer the bundle identifier set in Xcode.
if(NOT "$ENV{PRODUCT_BUNDLE_IDENTIFIER}" STREQUAL "")
  set(IOS_BUNDLE_IDENTIFIER "$ENV{PRODUCT_BUNDLE_IDENTIFIER}")
endif()

# -----------------------------------------------------------------------------
# Utilities

# Run `install_name_tool` with the arguments following `binary_path` on it. Its output is only shown
# on failure, as it warns about invalidating code signatures (which are signed again afterwards).
function(ios_install_name_tool binary_path)
  execute_process(
    COMMAND install_name_tool ${ARGN} "${binary_path}"
    RESULT_VARIABLE result
    OUTPUT_VARIABLE output
    ERROR_VARIABLE output
  )

  if(NOT result EQUAL 0)
    message(FATAL_ERROR "install_name_tool failed for ${binary_path}:\n${output}")
  endif()
endfunction()

# Rewrite the `@loader_path` relative rpaths of `binary_path`, which moves from `old_dir` to
# `new_dir`. Rpaths to the bundled shared libraries point to `Frameworks/` instead, where the
# libraries are moved to.
function(ios_rpaths_relocate binary_path old_dir new_dir)
  execute_process(
    COMMAND otool -l "${binary_path}"
    OUTPUT_VARIABLE load_commands
    COMMAND_ERROR_IS_FATAL ANY
  )
  string(REGEX MATCHALL "cmd LC_RPATH\n[^\n]*\n +path [^\n]+ \\(offset"
    rpath_commands "${load_commands}"
  )

  set(unchanged_rpaths "")
  set(changed_rpaths "")

  foreach(rpath_command ${rpath_commands})
    string(REGEX REPLACE ".* path (.+) \\(offset$" "\\1" rpath "${rpath_command}")

    if(NOT rpath MATCHES "^@loader_path(/.*)?$")
      list(APPEND unchanged_rpaths "${rpath}")
      continue()
    endif()

    string(REGEX REPLACE "^@loader_path/?" "" rpath_relative "${rpath}")
    cmake_path(ABSOLUTE_PATH rpath_relative BASE_DIRECTORY "${old_dir}" NORMALIZE
      OUTPUT_VARIABLE rpath_target
    )
    string(REGEX REPLACE "/$" "" rpath_target "${rpath_target}")

    if(rpath_target STREQUAL IOS_SHARED_LIB_PATH)
      set(rpath_target "${IOS_FRAMEWORKS_DIR}")
    endif()

    file(RELATIVE_PATH rpath_relative "${new_dir}" "${rpath_target}")
    string(REGEX REPLACE "/$" "" rpath_relative "${rpath_relative}")
    if(rpath_relative STREQUAL "")
      set(new_rpath "@loader_path")
    else()
      set(new_rpath "@loader_path/${rpath_relative}")
    endif()

    if(new_rpath STREQUAL rpath)
      list(APPEND unchanged_rpaths "${rpath}")
    else()
      list(APPEND changed_rpaths "${rpath}|${new_rpath}")
    endif()
  endforeach()

  # Several rpaths may point to the same directory once relocated, keep only one of them.
  set(args "")
  set(new_rpaths ${unchanged_rpaths})

  foreach(change ${changed_rpaths})
    string(REPLACE "|" ";" change "${change}")
    list(GET change 0 rpath)
    list(GET change 1 new_rpath)

    # Not `IN_LIST`, install scripts run without the project's policies (CMP0057 is unset).
    list(FIND new_rpaths "${new_rpath}" new_rpath_index)
    if(NOT new_rpath_index EQUAL -1)
      list(APPEND args -delete_rpath "${rpath}")
    else()
      list(APPEND args -rpath "${rpath}" "${new_rpath}")
      list(APPEND new_rpaths "${new_rpath}")
    endif()
  endforeach()

  if(args)
    ios_install_name_tool("${binary_path}" ${args})
  endif()
endfunction()

# Create the framework `name` in `Frameworks/`, moving the binary `binary_path` into it.
function(ios_framework_create binary_path name)
  set(framework_dir "${IOS_FRAMEWORKS_DIR}/${name}.framework")

  # Bundle identifiers only allow alphanumerics, `-` and `.`.
  string(REPLACE "_" "-" framework_identifier "${IOS_BUNDLE_IDENTIFIER}.${name}")

  file(MAKE_DIRECTORY "${framework_dir}")
  file(WRITE "${framework_dir}/Info.plist" "\
<?xml version=\"1.0\" encoding=\"UTF-8\"?>
<!DOCTYPE plist PUBLIC \"-//Apple//DTD PLIST 1.0//EN\" \"http://www.apple.com/DTDs/PropertyList-1.0.dtd\">
<plist version=\"1.0\">
<dict>
	<key>CFBundleDevelopmentRegion</key>
	<string>en</string>
	<key>CFBundleExecutable</key>
	<string>${name}</string>
	<key>CFBundleIdentifier</key>
	<string>${framework_identifier}</string>
	<key>CFBundleInfoDictionaryVersion</key>
	<string>6.0</string>
	<key>CFBundlePackageType</key>
	<string>FMWK</string>
	<key>CFBundleShortVersionString</key>
	<string>1.0</string>
	<key>CFBundleSupportedPlatforms</key>
	<array>
		<string>${OSX_SDK_PREFIX}</string>
	</array>
	<key>MinimumOSVersion</key>
	<string>${CMAKE_OSX_DEPLOYMENT_TARGET}</string>
	<key>CFBundleVersion</key>
	<string>1</string>
</dict>
</plist>
")

  file(RENAME "${binary_path}" "${framework_dir}/${name}")
endfunction()

# -----------------------------------------------------------------------------
# Python Extension Modules

# Package the extension module `ext_path` as a framework, where `path_entry` is the `sys.path`
# directory the module is imported from.
function(ios_python_extension_to_framework ext_path path_entry)
  get_filename_component(ext_dir "${ext_path}" DIRECTORY)
  get_filename_component(ext_name "${ext_path}" NAME)

  # Everything before the first `.`, e.g. `_multiarray_umath`.
  get_filename_component(module_name "${ext_path}" NAME_WE)

  # Python only imports extension modules with one of its own suffixes (see `EXT_SUFFIX`), modules
  # built against the host Python have a macOS suffix instead.
  if(ext_name MATCHES "\\.cpython-[^.]+\\.so$" AND
     NOT ext_name MATCHES "${IOS_PYTHON_EXT_SUFFIX_REGEX}$")
    message(WARNING "Python extension module has a non-iOS suffix and can't be imported: ${ext_path}")
  endif()

  # Full dotted module name, e.g. `numpy._core._multiarray_umath`.
  file(RELATIVE_PATH package_dir "${path_entry}" "${ext_dir}")
  if(package_dir)
    string(REPLACE "/" "." package_name "${package_dir}")
    set(module_name "${package_name}.${module_name}")
  endif()

  string(REGEX REPLACE "\\.so$" ".fwork" fwork_path "${ext_path}")
  file(RELATIVE_PATH fwork_bundle_path "${IOS_BUNDLE_DIR}" "${fwork_path}")

  set(framework_dir "${IOS_FRAMEWORKS_DIR}/${module_name}.framework")

  ios_rpaths_relocate("${ext_path}" "${ext_dir}" "${framework_dir}")
  ios_framework_create("${ext_path}" "${module_name}")

  # Where the module was, pointing to the framework binary (relative to the bundle).
  file(WRITE "${fwork_path}" "Frameworks/${module_name}.framework/${module_name}\n")

  # Back reference from the framework, used for the module's `__file__`.
  file(WRITE "${framework_dir}/${module_name}.origin" "${fwork_bundle_path}\n")
endfunction()

string(REPLACE "." "\\." IOS_PYTHON_EXT_SUFFIX_REGEX "${IOS_PYTHON_EXT_SUFFIX}")

set(_python_dir "${IOS_BUNDLE_DIR}/${IOS_PYTHON_DIR}")
file(GLOB_RECURSE _python_extensions "${_python_dir}/*.so")

foreach(_ext ${_python_extensions})
  # The `sys.path` entry the module is imported from.
  set(_path_entry "${_python_dir}")
  foreach(_subdir site-packages lib-dynload)
    set(_subdir_path "${_python_dir}/${_subdir}")
    cmake_path(IS_PREFIX _subdir_path "${_ext}" _is_in_subdir)
    if(_is_in_subdir)
      set(_path_entry "${_subdir_path}")
    endif()
  endforeach()

  ios_python_extension_to_framework("${_ext}" "${_path_entry}")
endforeach()

list(LENGTH _python_extensions _python_extensions_num)
message(STATUS "Packaged ${_python_extensions_num} Python extension modules as frameworks")

# Static libraries and object files (of Python and NumPy) are only used to build extension modules,
# which isn't possible on iOS, and apps may not contain them.
file(GLOB_RECURSE _build_files "${_python_dir}/*.a" "${_python_dir}/*.o")
if(_build_files)
  file(REMOVE ${_build_files})
endif()

unset(_build_files)
unset(_is_in_subdir)
unset(_subdir_path)
unset(_subdir)
unset(_ext)
unset(_python_extensions_num)
unset(_python_extensions)
unset(_path_entry)
unset(_python_dir)

# -----------------------------------------------------------------------------
# Shared Libraries

file(GLOB _shared_libs "${IOS_SHARED_LIB_PATH}/*.dylib")

# The framework name of each library by the file names it's referenced with (including versioned
# symbolic links to it), stored in `_framework_name_<file name>`, e.g. `tbb` for `libtbb.dylib`.
set(_shared_lib_names "")

foreach(_lib ${_shared_libs})
  get_filename_component(_lib_name "${_lib}" NAME)
  get_filename_component(_lib_real_name "${_lib}" REALPATH)
  get_filename_component(_lib_real_name "${_lib_real_name}" NAME)

  string(REGEX REPLACE "^lib(.+)\\.dylib$" "\\1" _name "${_lib_real_name}")
  string(REGEX REPLACE "(\\.[0-9]+)+$" "" _name "${_name}")

  set(_framework_name_${_lib_name} "${_name}")
  list(APPEND _shared_lib_names "${_lib_name}")
endforeach()

set(_shared_libs_num 0)

foreach(_lib ${_shared_libs})
  if(IS_SYMLINK "${_lib}")
    # The library it points to is moved, so it's of no use.
    file(REMOVE "${_lib}")
    continue()
  endif()

  get_filename_component(_lib_name "${_lib}" NAME)
  set(_name "${_framework_name_${_lib_name}}")

  # Libraries are also referenced by their install name, e.g. `libz.1.dylib` for `libz.1.3.1.dylib`.
  execute_process(
    COMMAND otool -D "${_lib}"
    OUTPUT_VARIABLE _install_name
    COMMAND_ERROR_IS_FATAL ANY
  )
  string(REGEX REPLACE "^[^\n]*\n" "" _install_name "${_install_name}")
  string(STRIP "${_install_name}" _install_name)
  get_filename_component(_install_name "${_install_name}" NAME)

  set(_framework_name_${_install_name} "${_name}")
  list(APPEND _shared_lib_names "${_install_name}")

  ios_rpaths_relocate("${_lib}" "${IOS_SHARED_LIB_PATH}" "${IOS_FRAMEWORKS_DIR}/${_name}.framework")
  ios_install_name_tool("${_lib}" -id "@rpath/${_name}.framework/${_name}")
  ios_framework_create("${_lib}" "${_name}")

  math(EXPR _shared_libs_num "${_shared_libs_num} + 1")
endforeach()

message(STATUS "Packaged ${_shared_libs_num} shared libraries as frameworks")

# USD finds its plug-ins relative to its library.
set(_usd_framework_dir "${IOS_FRAMEWORKS_DIR}/usd_ms.framework")
if(IS_DIRECTORY "${IOS_SHARED_LIB_PATH}/usd" AND IS_DIRECTORY "${_usd_framework_dir}")
  file(REMOVE_RECURSE "${_usd_framework_dir}/usd")
  file(RENAME "${IOS_SHARED_LIB_PATH}/usd" "${_usd_framework_dir}/usd")
endif()

unset(_usd_framework_dir)
unset(_install_name)
unset(_shared_libs_num)
unset(_lib_real_name)
unset(_lib_name)
unset(_lib)
unset(_shared_libs)

# -----------------------------------------------------------------------------
# References to Shared Libraries

# Update the references to the libraries moved above, from the executable and all frameworks.
execute_process(
  COMMAND plutil -extract CFBundleExecutable raw "${IOS_BUNDLE_DIR}/Info.plist"
  OUTPUT_VARIABLE _executable
  OUTPUT_STRIP_TRAILING_WHITESPACE
  COMMAND_ERROR_IS_FATAL ANY
)
set(_executable "${IOS_BUNDLE_DIR}/${_executable}")

set(_binaries "${_executable}")
file(GLOB _frameworks LIST_DIRECTORIES true "${IOS_FRAMEWORKS_DIR}/*.framework")
foreach(_framework ${_frameworks})
  get_filename_component(_name "${_framework}" NAME_WLE)
  list(APPEND _binaries "${_framework}/${_name}")
endforeach()

foreach(_binary ${_binaries})
  execute_process(
    COMMAND otool -L "${_binary}"
    OUTPUT_VARIABLE _dylibs
    COMMAND_ERROR_IS_FATAL ANY
  )
  string(REGEX MATCHALL "\n\t@rpath/[^ \n]+" _dylibs "${_dylibs}")

  set(_args "")
  foreach(_dylib ${_dylibs})
    string(REGEX REPLACE "^\n\t@rpath/" "" _dylib_name "${_dylib}")

    if(DEFINED "_framework_name_${_dylib_name}")
      set(_name "${_framework_name_${_dylib_name}}")
      list(APPEND _args -change "@rpath/${_dylib_name}" "@rpath/${_name}.framework/${_name}")
    endif()
  endforeach()

  if(_args)
    ios_install_name_tool("${_binary}" ${_args})
  endif()
endforeach()

# The executable finds the libraries in `Frameworks/` (the frameworks were relocated above).
ios_rpaths_relocate("${_executable}" "${IOS_BUNDLE_DIR}" "${IOS_BUNDLE_DIR}")

foreach(_lib_name ${_shared_lib_names})
  unset(_framework_name_${_lib_name})
endforeach()

unset(_dylib_name)
unset(_dylib)
unset(_dylibs)
unset(_args)
unset(_binary)
unset(_binaries)
unset(_name)
unset(_framework)
unset(_frameworks)
unset(_executable)
unset(_lib_name)
unset(_shared_lib_names)

# -----------------------------------------------------------------------------
# Signing

# Certificate the app is already signed with, when Xcode signed it before this install ran (as when
# building the `install` target, which runs after the `blender` target is signed). Ad-hoc signatures
# (as added by the linker) have no certificate.
get_filename_component(_cert_prefix "${IOS_BUNDLE_DIR}" DIRECTORY)
set(_cert_prefix "${_cert_prefix}/.blender_ios_signing_cert")

execute_process(
  COMMAND codesign -d "--extract-certificates=${_cert_prefix}" "${IOS_BUNDLE_DIR}"
  OUTPUT_QUIET
  ERROR_QUIET
)

set(_app_identity "")
if(EXISTS "${_cert_prefix}0")
  # Identities can be given by the SHA-1 hash of their certificate, the first one is the leaf.
  file(SHA1 "${_cert_prefix}0" _app_identity)
  string(TOUPPER "${_app_identity}" _app_identity)
endif()

file(GLOB _cert_files "${_cert_prefix}*")
if(_cert_files)
  file(REMOVE ${_cert_files})
endif()

unset(_cert_files)
unset(_cert_prefix)

if("$ENV{CODE_SIGNING_ALLOWED}" STREQUAL "NO" AND _app_identity STREQUAL "")
  message(STATUS "Code signing disabled, the bundle must be signed later")
else()
  # Use the identity Xcode signs the app with, falling back to the one the app is signed with
  # already, then to the first valid identity.
  set(_identity "$ENV{EXPANDED_CODE_SIGN_IDENTITY}")

  if(_identity STREQUAL "")
    set(_identity "${_app_identity}")
  endif()

  if(_identity STREQUAL "")
    execute_process(
      COMMAND security find-identity -v -p codesigning
      OUTPUT_VARIABLE _identities
    )
    string(REGEX MATCH "[0-9A-F]+ \"[^\"]+\"" _identity "${_identities}")
    string(REGEX REPLACE " .*" "" _identity "${_identity}")
    unset(_identities)
  endif()

  if(_identity STREQUAL "")
    message(WARNING "No code signing identity found, frameworks are not signed")
  else()
    file(GLOB _frameworks LIST_DIRECTORIES true "${IOS_FRAMEWORKS_DIR}/*.framework")

    message(STATUS "Signing frameworks with identity: ${_identity}")
    execute_process(
      COMMAND codesign --force --sign "${_identity}" --options runtime --timestamp=none
              --generate-entitlement-der ${_frameworks}
      COMMAND_ERROR_IS_FATAL ANY
    )

    unset(_frameworks)

    # Replacing the code nested in a signed app invalidates its signature, sign it again keeping
    # the entitlements Xcode signed it with.
    if(NOT _app_identity STREQUAL "")
      message(STATUS "Signing the app again, as it was signed before this install")
      execute_process(
        COMMAND codesign --force --sign "${_identity}" --timestamp=none --generate-entitlement-der
                --preserve-metadata=identifier,entitlements,requirements,flags "${IOS_BUNDLE_DIR}"
        COMMAND_ERROR_IS_FATAL ANY
      )
    endif()
  endif()

  unset(_identity)
endif()

unset(_app_identity)
