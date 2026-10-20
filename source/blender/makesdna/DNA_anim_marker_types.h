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
  /**
   * Creates a shallow copy of another TimeMarkers.
   *
   * In addition to the struct's own members being duplicated, the memory of each TimeMarker in the
   * list is duplicated. Note that this does NOT mean that the resulting list can be used in
   * parallel to the original, since some references (such as system properties) end up being
   * shared. Its main purpose is to allow creating a sorted or filtered copy of the list.
   *
   * See BKE_copy_time_markers for a version that allows independent use.
   */
  TimeMarkers(const TimeMarkers &src);
  /**
   * Performs a shallow copy of the given TimeMarkers.
   *
   * In addition to the struct's own members being duplicated, the memory of each TimeMarker in the
   * list is duplicated. Note that this does NOT mean that the resulting list can be used in
   * parallel to the original, since some references (such as system properties) end up being
   * shared. Its main purpose is to allow creating a sorted or filtered copy of the list.
   *
   * See BKE_copy_time_markers for a version that allows independent use.
   */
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

  void add(TimeMarker *marker);
  /* Removes a marker from the list without deallocating it. See BKE_free_time_marker. */
  bool remove(int index);
  /* Removes a marker from the list without deallocating it. See BKE_free_time_marker. */
  bool remove(TimeMarker *marker);

  /* Returns the marker with the given index. */
  TimeMarker *get_at_index(int index);
  /* Returns the marker with the given index. */
  const TimeMarker *get_at_index(const int index) const
  {
    return const_cast<TimeMarkers *>(this)->get_at_index(index);
  }

  /* Returns the marker at the given frame. */
  TimeMarker *get_at_frame(int frame);
  /* Returns the marker at the given frame. */
  const TimeMarker *get_at_frame(const int frame) const
  {
    return const_cast<TimeMarkers *>(this)->get_at_frame(frame);
  }

  /* Find the given marker and return its index, or -1 if not found. */
  int find_index(const TimeMarker *marker) const;

  /* Returns the marker at the given frame. If the frame has no marker, traverses the timeline
   * backwards to find the first marker before the given frame. */
  TimeMarker *find_latest(int frame);
  /* Returns the marker at the given frame. If the frame has no marker, traverses the timeline
   * backwards to find the first marker before the given frame. */
  const TimeMarker *find_latest(const int frame) const
  {
    return const_cast<TimeMarkers *>(this)->find_latest(frame);
  }

  /* Returns the marker closest to the given frame. */
  TimeMarker *find_nearest(float frame);
  /* Returns the marker closest to the given frame. */
  const TimeMarker *find_nearest(const float frame) const
  {
    return const_cast<TimeMarkers *>(this)->find_nearest(frame);
  }
#endif  // __cplusplus
};

}  // namespace blender
