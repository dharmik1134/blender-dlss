/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "DNA_anim_marker_types.h"
#include "DNA_scene_types.h"

#include "BLI_listbase.hh"

#include "BKE_animsys.hh"

namespace blender {

void TimeMarkers::shallow_copy_from(const TimeMarkers &src)
{
  BLI_duplicatelist(&list, &src.list);
  flag |= TIME_MARKERS_SHALLOW_COPY;
}

/** Used as a sorting function for markers. Sorts by frame number (ascending). */
static int markers_frame_cmp(const void *a, const void *b)
{
  const TimeMarker *marker_a = static_cast<const TimeMarker *>(a);
  const TimeMarker *marker_b = static_cast<const TimeMarker *>(b);

  return marker_a->frame > marker_b->frame;
}

TimeMarkers TimeMarkers::sorted() const
{
  TimeMarkers copy;
  copy.shallow_copy_from(*this);
  BLI_listbase_sort(&copy.list, markers_frame_cmp);
  return copy;
}

void TimeMarkers::add(TimeMarker *marker)
{
  BLI_addtail(&list, marker);
}

static void remove_without_free(TimeMarkers *markers, TimeMarker *marker)
{
  BLI_remlink(&markers->list, marker);
}

void TimeMarkers::remove(TimeMarker *marker)
{
  BLI_assert_msg(find_index(marker) >= 0, "Removing a marker that is not in this list");

  remove_without_free(this, marker);
  if (flag & TIME_MARKERS_SHALLOW_COPY) {
    MEM_delete(marker);
  }
  else {
    BKE_time_marker_free(*marker, true);
  }
}

void TimeMarkers::clear(const bool do_id_user)
{
  if (flag & TIME_MARKERS_SHALLOW_COPY) {
    list.free_no_destruct();
  }
  else {
    for (TimeMarker &marker : items_mutable()) {
      BKE_time_marker_free(marker, do_id_user);
    }
    list.clear_no_delete();
  }
}

TimeMarker *TimeMarkers::get_at_index(const int index)
{
  return static_cast<TimeMarker *>(BLI_findlink(&list, index));
}

TimeMarker *TimeMarkers::get_at_frame(const int frame)
{
  TimeMarker *m1, *m2;

  for (m1 = list.first(), m2 = list.last(); m1 && m2; m1 = m1->next, m2 = m2->prev) {
    if (m1->frame == frame) {
      return m1;
    }

    if (m1 == m2) {
      break;
    }

    if (m2->frame == frame) {
      return m2;
    }
  }

  return nullptr;
}

int TimeMarkers::find_index(const TimeMarker *marker) const
{
  return BLI_findindex(&list, marker);
}

TimeMarker *TimeMarkers::find_latest(const int frame)
{
  TimeMarker *best_marker = nullptr;
  int best_frame = -MAXFRAME * 2;
  for (TimeMarker &marker : list) {
    if (marker.frame == frame) {
      return &marker;
    }

    if (marker.frame > best_frame && marker.frame < frame) {
      best_marker = &marker;
      best_frame = marker.frame;
    }
  }

  return best_marker;
}

TimeMarker *TimeMarkers::find_nearest(const float frame)
{
  if (list.is_empty()) {
    return nullptr;
  }

  /* Always initialize the first so it's guaranteed to return a marker
   * even if `frame` is NAN or the deltas are not finite. see: #136059. */
  TimeMarker *marker = list.first();
  TimeMarker *nearest = marker;
  float min_dist = fabsf(float(marker->frame) - frame);
  for (marker = marker->next; marker; marker = marker->next) {
    const float dist = fabsf(float(marker->frame) - frame);
    if (dist < min_dist) {
      min_dist = dist;
      nearest = marker;
    }
  }

  return nearest;
}

void TimeMarkers::move_to(TimeMarker *marker, TimeMarkers &destination)
{
  BLI_assert_msg((flag & TIME_MARKERS_SHALLOW_COPY) ==
                     (destination.flag & TIME_MARKERS_SHALLOW_COPY),
                 "TimeMarkers ownership must be equal between source and destination");
  remove_without_free(this, marker);
  destination.add(marker);
}

TimeMarkers::~TimeMarkers()
{
  clear(true);
}

}  // namespace blender
