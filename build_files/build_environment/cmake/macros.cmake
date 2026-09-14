# SPDX-FileCopyrightText: 2022 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# shorthand to only unpack a certain dependency
function(unpack_only name)
  string(TOUPPER ${name} UPPER_NAME)
  set(TARGET_FILE ${${UPPER_NAME}_FILE})
  set(TARGET_HASH_TYPE ${${UPPER_NAME}_HASH_TYPE})
  set(TARGET_HASH ${${UPPER_NAME}_HASH})
  ExternalProject_Add(external_${name}
    URL file://${PACKAGE_DIR}/${TARGET_FILE}
    URL_HASH ${TARGET_HASH_TYPE}=${TARGET_HASH}
    DOWNLOAD_DIR ${DOWNLOAD_DIR}
    PREFIX ${BUILD_DIR}/${name}
    CONFIGURE_COMMAND echo .
    BUILD_COMMAND echo .
    INSTALL_COMMAND echo .
  )
endfunction()


function(find_android_ndk)
  if(NOT DEFINED ANDROID_NDK_ROOT)
    if(DEFINED ENV{ANDROID_HOME})
      # ANDROID_HOME is commonly set to point to the base SDK root.
      set(_android_sdk_dir "$ENV{ANDROID_HOME}")
    elseif(CMAKE_HOST_SYSTEM_NAME STREQUAL "Darwin")
      set(_android_sdk_dir "$ENV{HOME}/Library/Android/sdk")
    else()
      set(_android_sdk_dir "$ENV{HOME}/Android/Sdk")
    endif()

    file(GLOB _ndk_dirs "${_android_sdk_dir}/ndk/*")
    list(SORT _ndk_dirs COMPARE NATURAL)
    list(POP_BACK _ndk_dirs ANDROID_NDK_ROOT)
    set(ANDROID_NDK_ROOT "${ANDROID_NDK_ROOT}" PARENT_SCOPE)

    unset(_android_sdk_dir)
    unset(_ndk_dirs)
  endif()
endfunction()
