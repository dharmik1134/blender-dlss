/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup DNA
 */

#pragma once

#include "BLI_listbase_iterator.hh"

#include "DNA_listBase.h"

namespace blender {

struct TimeMarker {
  struct TimeMarker *next = nullptr, *prev = nullptr;
  int frame = 0;
  char name[64] = "";
  /* TimeMarkerFlag */
  unsigned int flag = 0;
  struct Object *camera = nullptr;
  struct IDProperty *prop = nullptr;
};

typedef enum TimeMarkerFlag : unsigned int {
  /* SELECT = 1 */

  /* Temporarily tag markers as elevated within draw functions. Flag is cleared afterwards. */
  TIME_MARKER_ELEVATED_TEMP = (1 << 1),
} TimeMarkerFlag;

struct TimeMarkerList {

  /** List of markers. */
  ListBaseT<struct TimeMarker> data = {nullptr, nullptr};

#ifdef __cplusplus
  TimeMarkerList() = default;
  /** Creates a shallow copy of the list. */
  TimeMarkerList(const TimeMarkerList &src);
  /** Performs a shallow copy of the list. */
  void copy_from(const TimeMarkerList &src);

  ListBaseTIterator<TimeMarker> begin() const
  {
    return data.begin();
  }
  ListBaseTIterator<TimeMarker> end() const
  {
    return data.end();
  }

  int count() const
  {
    return data.count();
  }
  bool is_empty() const
  {
    return data.is_empty();
  }

  bool remove(const int index);
  bool remove(TimeMarker *marker);
#endif  // __cplusplus
};

}  // namespace blender
