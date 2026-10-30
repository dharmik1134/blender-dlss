# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: BSD-3-Clause

# - Find CURL (libCurl) library
#
# Finds the native libCurl installation and defines:
#   CURL_INCLUDE_DIRS, CURL_LIBRARIES, CURL_FOUND.
#   CURL_ROOT_DIR (base dir to search; also an environment variable).

# If `CURL_ROOT_DIR` was defined in the environment, use it.
if(DEFINED CURL_ROOT_DIR)
  # Pass.
elseif(DEFINED ENV{CURL_ROOT_DIR})
  set(CURL_ROOT_DIR $ENV{CURL_ROOT_DIR})
else()
  set(CURL_ROOT_DIR "")
endif()

set(_curl_SEARCH_DIRS
  ${CURL_ROOT_DIR}
)

find_path(CURL_INCLUDE_DIR
  NAMES
    curl/curl.h
  HINTS
    ${_curl_SEARCH_DIRS}
  PATH_SUFFIXES
    include
)

find_library(CURL_LIBRARY
  NAMES
    curl
  HINTS
    ${_curl_SEARCH_DIRS}
  PATH_SUFFIXES
    lib64 lib
)

include(FindPackageHandleStandardArgs)
find_package_handle_standard_args(CURL DEFAULT_MSG
  CURL_LIBRARY CURL_INCLUDE_DIR)

if(CURL_FOUND)
  set(CURL_INCLUDE_DIRS ${CURL_INCLUDE_DIR})
  set(CURL_LIBRARIES ${CURL_LIBRARY})
endif()

mark_as_advanced(
  CURL_INCLUDE_DIR
  CURL_LIBRARY
)

unset(_curl_SEARCH_DIRS)
