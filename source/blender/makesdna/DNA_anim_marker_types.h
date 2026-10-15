/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup DNA
 */

#pragma once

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
  /* Temporarily tags the active marker within draw functions. Flag is cleared afterwards. */
  TIME_MARKER_ACTIVE_TEMP = (1 << 2),
} TimeMarkerFlag;

struct TimeMarkerList {

  /** List of markers. */
  ListBaseT<struct TimeMarker> data = {nullptr, nullptr};

  /** Index of the active marker. -1 if no marker is active. */
  int active_index = -1;

  char _pad[4] = {};

#ifdef __cplusplus
  TimeMarkerList() = default;
  /** Creates a shallow copy of the list. */
  TimeMarkerList(const TimeMarkerList &src);
  /** Performs a shallow copy of the list. */
  void copy_from(const TimeMarkerList &src);

  TimeMarker *get_active() const;
  void set_active(const TimeMarker *marker);
  void validate_active();

  bool remove(const int index);
  bool remove(TimeMarker *marker);
#endif  // __cplusplus
};

}  // namespace blender
