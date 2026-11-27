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
  /** #TimeMarkerFlag */
  unsigned int flag = 0;
  struct Object *camera = nullptr;
  struct IDProperty *prop = nullptr;
};

typedef enum TimeMarkerFlag : unsigned int {
  TIME_MARKER_SELECTED = (1 << 0),

  /** Temporarily tag markers as elevated within draw functions. */
  TIME_MARKER_ELEVATED_TEMP = (1 << 1),
} TimeMarkerFlag;

typedef enum TimeMarkersFlag : unsigned int {
  /** New TimeMarkers instances usually own their contained markers. However, a shallow copy does
   * not own data behind pointers (such as system properties). This flag avoids over-zealous
   * freeing of data for shallow copies. */
  TIME_MARKERS_SHALLOW_COPY = (1 << 0),
} TimeMarkersFlag;

/**
 * A collection of TimeMarker.
 *
 * Iteration order over this list is not well defined (it roughly follows insertion order, but this
 * is not a guarantee). Use `sorted()` to return a copy of the list sorted by frame number.
 *
 * This struct owns the TimeMarker instances added to it. They are automatically freed when removed
 * or the list goes out of scope. When creating a shallow copy (`shallow_copy_from`), the
 * TimeMarker memory is duplicated and owned by the copy, but any data referenced inside of this
 * data (such as system properties) is shared.
 * Shallow copies only free the TimeMarker memory, but not the shared data behind the copy. As
 * such, a shallow copy may not outlive its source list, and should always have a short and
 * predictable lifetime.
 */
struct TimeMarkers {
  /** List of markers. */
  ListBaseT<struct TimeMarker> list = {nullptr, nullptr};

  /** #TimeMarkersFlag */
  unsigned int flag = 0;

  char _pad[4] = {};

#ifdef __cplusplus
  /**
   * Performs a shallow copy of the given TimeMarkers.
   *
   * Its main purpose is to allow creating a sorted or filtered copy of the list.
   *
   * See the docs comment on the TimeMarkers struct for details on what is shared, owned, and
   * freed. Use BKE_time_markers_copy for a version of this method that allows fully independent
   * use between the two copies.
   */
  void shallow_copy_from(const TimeMarkers &src);

  ListBaseTIterator<TimeMarker> begin() const
  {
    return list.begin();
  }
  ListBaseTIterator<TimeMarker> end() const
  {
    return list.end();
  }
  /** Iterator that supports removing the item we're looping over. */
  ListBaseMutableWrapper<TimeMarker> items_mutable()
  {
    return list.items_mutable();
  }

  /**
   * Returns a shallow copy of this TimeMarkers, sorted by frame number (ascending).
   *
   * See the docs comment on the TimeMarkers struct for details on shallow copies, what is shared,
   * owned and freed.
   */
  TimeMarkers sorted() const;

  /** Number of items in the list. Note that this requires iterating over the whole list. */
  int count() const
  {
    return list.count();
  }
  bool is_empty() const
  {
    return list.is_empty();
  }

  /** Adds the given marker to the list, passing ownership to this TimeMarkers instance. */
  void add(TimeMarker *marker);
  /** Removes a marker from the list, then frees it. Asserts that the marker is in this list. */
  void remove(TimeMarker *marker);
  /** Clears and frees the list of markers. */
  void clear(bool do_id_user);

  /** \return the marker with the given index. */
  TimeMarker *get_at_index(int index);
  /** \return the marker with the given index. */
  const TimeMarker *get_at_index(const int index) const
  {
    return const_cast<TimeMarkers *>(this)->get_at_index(index);
  }

  /** \return the marker at the given frame. Although we can have more than 1 marker per frame,
   * this only returns the first found in the list. */
  TimeMarker *get_at_frame(int frame);
  /** \return the marker at the given frame. Although we can have more than 1 marker per frame,
   * this only returns the first found in the list. */
  const TimeMarker *get_at_frame(const int frame) const
  {
    return const_cast<TimeMarkers *>(this)->get_at_frame(frame);
  }

  /** Find the given marker and return its index, or -1 if not found. */
  int find_index(const TimeMarker *marker) const;

  /** \return the marker at the given frame. If the frame has no marker, traverses the timeline
   *  backwards to find the first marker before the given frame. */
  TimeMarker *find_latest(int frame);
  /** \return the marker at the given frame. If the frame has no marker, traverses the timeline
   *  backwards to find the first marker before the given frame. */
  const TimeMarker *find_latest(const int frame) const
  {
    return const_cast<TimeMarkers *>(this)->find_latest(frame);
  }

  /** \return the marker closest to the given frame. Guaranteed to return a value if the list is
   * not empty. */
  TimeMarker *find_nearest(float frame);
  /** \return the marker closest to the given frame. Guaranteed to return a value if the list is
   * not empty. */
  const TimeMarker *find_nearest(const float frame) const
  {
    return const_cast<TimeMarkers *>(this)->find_nearest(frame);
  }

  /** Removes the specified marker from this list, and adds it to the specified
   * destination list. */
  void move_to(TimeMarker *marker, TimeMarkers &destination);
#endif  // __cplusplus

#if defined(__cplusplus) && !defined(DNA_NO_EXTERNAL_CONSTRUCTORS)
  /** Frees the memory allocated by the marker list. */
  ~TimeMarkers();
#endif
};

}  // namespace blender
