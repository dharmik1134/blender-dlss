# SPDX-FileCopyrightText: 2026 Blender Authors
#
# SPDX-License-Identifier: GPL-2.0-or-later

set(INC
  PUBLIC .
)

set(INC_SYS
)

set(SRC
  intern/http_client.cc

  NET_http_client.hh
)

set(LIB
  PUBLIC bf::blenlib
  PRIVATE bf::intern::clog
  PRIVATE bf::intern::guardedalloc
  PRIVATE bf::dependencies::optional::curl
)

if(WITH_PUGIXML)
  list(APPEND SRC
    intern/webdav_client.cc
    NET_webdav_client.hh
  )
  list(APPEND LIB
    PRIVATE bf::dependencies::optional::pugixml
  )
endif()

blender_add_lib(bf_net "${SRC}" "${INC}" "${INC_SYS}" "${LIB}")
add_library(bf::net ALIAS bf_net)

if(WITH_GTESTS)
  set(TEST_SRC
    tests/NET_http_client_test.cc
  )
  if(WITH_PUGIXML)
    list(APPEND TEST_SRC
      tests/NET_webdav_client_test.cc
    )
  endif()
  set(TEST_COMMON_SRC
    tests/net_test_common.hh
    tests/stub_transport.hh
  )
  set(TEST_LIB
    bf_net
  )
  blender_add_test_suite_lib(net
    "${TEST_SRC}" "${INC}" "${INC_SYS}" "${LIB};${TEST_LIB}" "${TEST_COMMON_SRC}"
  )
endif()
