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

/**
 * A collection of TimeMarker.
 *
 * Iteration order over this list is not well defined (it roughly follows insertion order, but this
 * is not a guarantee). Use `sorted()` to return a copy of the list sorted by frame number.
 */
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
   * Free the copy with `free_no_destruct()`.
   *
   * See BKE_copy_time_markers for a version that allows independent use.
   */
  TimeMarkers(const TimeMarkers &src)
  {
    copy_from(src);
  }
  /**
   * Performs a shallow copy of the given TimeMarkers.
   *
   * In addition to the struct's own members being duplicated, the memory of each TimeMarker in the
   * list is duplicated. Note that this does NOT mean that the resulting list can be used in
   * parallel to the original, since some references (such as system properties) end up being
   * shared. Its main purpose is to allow creating a sorted or filtered copy of the list.
   *
   * Free the copy with `free_no_destruct()`.
   *
   * See BKE_copy_time_markers for a version that allows independent use.
   */
  void copy_from(const TimeMarkers &src);
  /**
   * Performs a shallow copy of the given TimeMarkers, pointing to the same list data.
   *
   * All of the struct's members are duplicated, meaning that this list points to the same data
   * as the source list. This should be used as a cheap alternative to copying the entire list,
   * as long as you can ensure its data is never modified.
   */
  void alias_from(const TimeMarkers &src);
  /**
   * Moves the data of the given TimeMarkers here.
   * This includes both the struct's own members, as well as the list of markers.
   *
   * Asserts that this marker list is empty, so you must decide how to free the existing data, if
   * any.
   */
  void move_from(TimeMarkers &src);

  ListBaseTIterator<TimeMarker> begin() const
  {
    return list.begin();
  }
  ListBaseTIterator<TimeMarker> end() const
  {
    return list.end();
  }
  /* Iterator that supports removing the item we're looping over. */
  ListBaseMutableWrapper<TimeMarker> items_mutable()
  {
    return list.items_mutable();
  }

  /**
   * Returns a shallow copy of this TimeMarkers, sorted by frame number.
   *
   * Note that some references, such as system properties, are shared in this copy and can NOT be
   * used independently of the source list.
   *
   * Free the copy with `free_no_destruct()`.
   */
  TimeMarkers sorted() const;

  /* Number of items in the list. Note that this requires iterating over the whole list. */
  int count() const
  {
    return list.count();
  }
  bool is_empty() const
  {
    return list.is_empty();
  }

  /* Frees the memory allocated by the marker list. See BKE_free_time_markers. */
  void free_no_destruct()
  {
    list.free_no_destruct();
  }
  /* Forgets the data that was in this list, by setting the first and last pointers to null. */
  void clear_no_delete()
  {
    list.clear_no_delete();
  }

  void add(TimeMarker *marker);
  /* Removes a marker from the list without deallocating it. See BKE_free_time_marker. */
  bool remove(int index);
  /* Removes a marker from the list without deallocating it. See BKE_free_time_marker. */
  bool remove(TimeMarker *marker);

  /* \return the marker with the given index. */
  TimeMarker *get_at_index(int index);
  /* \return the marker with the given index. */
  const TimeMarker *get_at_index(const int index) const
  {
    return const_cast<TimeMarkers *>(this)->get_at_index(index);
  }

  /* \return the marker at the given frame. Although we can have more than 1 marker per frame, this
   * only returns the first found in the list. */
  TimeMarker *get_at_frame(int frame);
  /* \return the marker at the given frame. Although we can have more than 1 marker per frame, this
   * only returns the first found in the list. */
  const TimeMarker *get_at_frame(const int frame) const
  {
    return const_cast<TimeMarkers *>(this)->get_at_frame(frame);
  }

  /* Find the given marker and return its index, or -1 if not found. */
  int find_index(const TimeMarker *marker) const;

  /* \return the marker at the given frame. If the frame has no marker, traverses the timeline
   * backwards to find the first marker before the given frame. */
  TimeMarker *find_latest(int frame);
  /* \return the marker at the given frame. If the frame has no marker, traverses the timeline
   * backwards to find the first marker before the given frame. */
  const TimeMarker *find_latest(const int frame) const
  {
    return const_cast<TimeMarkers *>(this)->find_latest(frame);
  }

  /* \return the marker closest to the given frame. Guaranteed to return a value if the list is not
   * empty. */
  TimeMarker *find_nearest(float frame);
  /* \return the marker closest to the given frame. Guaranteed to return a value if the list is not
   * empty. */
  const TimeMarker *find_nearest(const float frame) const
  {
    return const_cast<TimeMarkers *>(this)->find_nearest(frame);
  }
#endif  // __cplusplus
};

}  // namespace blender
