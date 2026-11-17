# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

cmake_minimum_required(VERSION 3.22)
project(GhostIOSMetalTest LANGUAGES C CXX OBJCXX)
if(NOT CMAKE_SYSTEM_NAME STREQUAL "iOS")
  message(FATAL_ERROR "Configure with -DCMAKE_SYSTEM_NAME=iOS and an iOS SDK")
endif()

get_filename_component(BLENDER_ROOT "${CMAKE_CURRENT_SOURCE_DIR}/../../../.." ABSOLUTE)
set(GUARDEDALLOC "${BLENDER_ROOT}/intern/guardedalloc")

add_executable(ghost_ios_pointer_test MACOSX_BUNDLE
  pointer_style_test.mm ../../intern/GHOST_PointerIOS.mm
)
target_compile_features(ghost_ios_pointer_test PRIVATE cxx_std_20)
target_compile_options(ghost_ios_pointer_test PRIVATE -fobjc-arc)
target_include_directories(ghost_ios_pointer_test PRIVATE
  ../.. ../../intern ${GUARDEDALLOC}
  ${BLENDER_ROOT}/intern/atomic ${BLENDER_ROOT}/intern/profile
)
target_link_libraries(ghost_ios_pointer_test PRIVATE
  "-framework UIKit" "-framework Foundation" "-framework QuartzCore"
  "-framework CoreGraphics"
)
set_target_properties(ghost_ios_pointer_test PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/PointerInfo.plist"
  XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY 2
)

add_executable(ghost_ios_metal_test MACOSX_BUNDLE
  metal_context_test.mm
  ../../intern/GHOST_ContextIOS.mm
  ../../intern/GHOST_BackgroundTaskIOS.mm
  ${GUARDEDALLOC}/intern/leak_detector.cc
  ${GUARDEDALLOC}/intern/mallocn.cc
  ${GUARDEDALLOC}/intern/mallocn_guarded_impl.cc
  ${GUARDEDALLOC}/intern/mallocn_lockfree_impl.cc
  ${GUARDEDALLOC}/intern/memory_usage.cc
)
target_compile_features(ghost_ios_metal_test PRIVATE cxx_std_20)
target_compile_options(ghost_ios_metal_test PRIVATE "$<$<COMPILE_LANGUAGE:OBJCXX>:-fobjc-weak>")
target_include_directories(ghost_ios_metal_test PRIVATE
  ../.. ../../intern ${GUARDEDALLOC}
  ${BLENDER_ROOT}/intern/atomic ${BLENDER_ROOT}/intern/profile
)
target_link_libraries(ghost_ios_metal_test PRIVATE
  "-framework UIKit" "-framework Metal" "-framework MetalKit" "-framework QuartzCore"
  "-framework Foundation" "-framework CoreGraphics" objc
  "-framework BackgroundTasks"
)

set_source_files_properties(../../intern/GHOST_BackgroundTaskIOS.mm PROPERTIES
  COMPILE_OPTIONS "-fobjc-arc"
)

add_executable(ghost_ios_background_test MACOSX_BUNDLE
  background_task_test.mm
  ../../intern/GHOST_BackgroundTaskIOS.mm
)
target_compile_features(ghost_ios_background_test PRIVATE cxx_std_20)
target_compile_options(ghost_ios_background_test PRIVATE -fobjc-arc)
target_include_directories(ghost_ios_background_test PRIVATE ../..)
target_link_libraries(ghost_ios_background_test PRIVATE
  "-framework UIKit" "-framework Foundation" "-framework BackgroundTasks"
)
set_target_properties(ghost_ios_background_test PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/BackgroundInfo.plist"
  XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY 2
)
set_target_properties(ghost_ios_metal_test PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/Info.plist"
  XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY 2
)

add_executable(ghost_ios_pencil_test MACOSX_BUNDLE
  pencil_input_test.mm
  ../../intern/GHOST_PencilIOS.mm
)
target_compile_features(ghost_ios_pencil_test PRIVATE cxx_std_20)
target_compile_options(ghost_ios_pencil_test PRIVATE -fobjc-weak)
target_include_directories(ghost_ios_pencil_test PRIVATE
  ../.. ../../intern ${GUARDEDALLOC}
  ${BLENDER_ROOT}/intern/atomic ${BLENDER_ROOT}/intern/profile
)
target_link_libraries(ghost_ios_pencil_test PRIVATE
  "-framework UIKit" "-framework Foundation" "-framework CoreGraphics"
)
set_target_properties(ghost_ios_pencil_test PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/PencilInfo.plist"
  XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY 2
)

add_executable(ghost_ios_document_test MACOSX_BUNDLE
  document_access_test.mm
  ../../intern/GHOST_DocumentIOS.mm
)
target_compile_features(ghost_ios_document_test PRIVATE cxx_std_20)
target_compile_options(ghost_ios_document_test PRIVATE -fobjc-arc)
target_include_directories(ghost_ios_document_test PRIVATE ../..)
target_link_libraries(ghost_ios_document_test PRIVATE
  "-framework UIKit" "-framework Foundation" "-framework UniformTypeIdentifiers"
)
set_target_properties(ghost_ios_document_test PROPERTIES
  MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/DocumentInfo.plist"
  XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO
  XCODE_ATTRIBUTE_TARGETED_DEVICE_FAMILY 2
)

if(CMAKE_OSX_SYSROOT MATCHES "[Ss]imulator")
  add_library(ghost_ios_input_probe SHARED input_window_test.mm)
  target_compile_features(ghost_ios_input_probe PRIVATE cxx_std_20)
  target_compile_options(ghost_ios_input_probe PRIVATE -fobjc-arc)
  target_compile_definitions(ghost_ios_input_probe PRIVATE WITH_APPLE_CROSSPLATFORM)
  target_include_directories(ghost_ios_input_probe PRIVATE
    ../.. ${GUARDEDALLOC} ${BLENDER_ROOT}/intern/atomic ${BLENDER_ROOT}/intern/profile
  )
  target_link_libraries(ghost_ios_input_probe PRIVATE
    "-framework UIKit" "-framework Foundation" "-framework MetalKit" "-framework CoreGraphics"
    "-framework QuartzCore"
  )
  set_target_properties(ghost_ios_input_probe PROPERTIES XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)

  add_library(ghost_ios_document_probe SHARED document_window_test.mm)
  target_compile_options(ghost_ios_document_probe PRIVATE -fobjc-arc)
  target_link_libraries(ghost_ios_document_probe PRIVATE "-framework UIKit" "-framework Foundation")
  set_target_properties(ghost_ios_document_probe PROPERTIES XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)

  add_library(ghost_ios_pencil_probe SHARED pencil_window_test.mm)
  target_compile_features(ghost_ios_pencil_probe PRIVATE cxx_std_20)
  target_include_directories(ghost_ios_pencil_probe PRIVATE
    ../.. ${GUARDEDALLOC} ${BLENDER_ROOT}/intern/atomic ${BLENDER_ROOT}/intern/profile
  )
  target_link_libraries(ghost_ios_pencil_probe PRIVATE
    "-framework UIKit" "-framework Foundation" "-framework MetalKit" "-framework CoreGraphics"
  )
  set_target_properties(ghost_ios_pencil_probe PROPERTIES XCODE_ATTRIBUTE_CODE_SIGNING_ALLOWED NO)
endif()
