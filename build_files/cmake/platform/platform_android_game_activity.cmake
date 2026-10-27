# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

# download the GameActivity AAR into the build dir
set(_game_activity_version 4.4.2)
set(_game_activity_hash 16069bb61a34e9cc7a4f6b4cef0ddb9e2f3f61fe781b282787f574f8880ba38e)
set(_game_activity_uri
  https://dl.google.com/android/maven2/androidx/games/games-activity/${_game_activity_version}/games-activity-${_game_activity_version}.aar
)

# the AAR only contains prebuilt static libs and headers
set(_game_activity_aar ${CMAKE_BINARY_DIR}/game_activity/games-activity.aar)
set(_game_activity_prefab ${CMAKE_BINARY_DIR}/game_activity/prefab/modules/game-activity_static)
set(_game_activity_library ${_game_activity_prefab}/libs/android.${ANDROID_ABI}/libgame-activity_static.a)

if(NOT EXISTS ${_game_activity_library})
  message(STATUS "Downloading GameActivity ${_game_activity_version}")
  file(DOWNLOAD ${_game_activity_uri} ${_game_activity_aar} EXPECTED_HASH SHA256=${_game_activity_hash})
  file(ARCHIVE_EXTRACT
    INPUT ${_game_activity_aar}
    DESTINATION ${CMAKE_BINARY_DIR}/game_activity
    PATTERNS "prefab/modules/game-activity_static/*"
  )
  file(REMOVE ${_game_activity_aar})
endif()

if(EXISTS ${_game_activity_library})
  set(GAME_ACTIVITY_FOUND ON)
  set(GAME_ACTIVITY_INCLUDE_DIRS ${_game_activity_prefab}/include)
  set(GAME_ACTIVITY_LIBRARIES ${_game_activity_library})
  message(STATUS "Using GameActivity from ${_game_activity_library}")
endif()
