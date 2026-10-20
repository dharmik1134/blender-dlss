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
  TIME_MARKER_SELECTED = (1 << 0),

  /* Temporarily tag markers as elevated within draw functions. Flag is cleared afterwards. */
  TIME_MARKER_ELEVATED_TEMP = (1 << 1),
} TimeMarkerFlag;

struct TimeMarkers {

  /** List of markers. */
  ListBaseT<struct TimeMarker> list = {nullptr, nullptr};

#ifdef __cplusplus
  TimeMarkers() = default;
  /** Creates a shallow copy of the list. */
  TimeMarkers(const TimeMarkers &src);
  /** Performs a shallow copy of the list. */
  void copy_from(const TimeMarkers &src);

  ListBaseTIterator<TimeMarker> begin() const
  {
    return list.begin();
  }
  ListBaseTIterator<TimeMarker> end() const
  {
    return list.end();
  }

  int count() const
  {
    return list.count();
  }
  bool is_empty() const
  {
    return list.is_empty();
  }

  bool remove(const int index);
  bool remove(TimeMarker *marker);
#endif  // __cplusplus
};

}  // namespace blender
