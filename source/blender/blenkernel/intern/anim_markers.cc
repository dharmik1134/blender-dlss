/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "DNA_anim_marker_types.h"
#include "DNA_scene_types.h"

#include "BLI_listbase.hh"

namespace blender {

void TimeMarkers::copy_from(const TimeMarkers &src)
{
  BLI_duplicatelist(&list, &src.list);
}

void TimeMarkers::alias_from(const TimeMarkers &src)
{
  list.first_ = src.list.first_;
  list.last_ = src.list.last_;
}

void TimeMarkers::move_from(TimeMarkers &src)
{
  BLI_assert(is_empty());
  BLI_movelisttolist(&list, &src.list);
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
  copy.copy_from(*this);
  BLI_listbase_sort(&copy.list, markers_frame_cmp);
  return copy;
}

void TimeMarkers::add(TimeMarker *marker)
{
  BLI_addtail(&list, marker);
}

bool TimeMarkers::remove(const int index)
{
  TimeMarker *marker = static_cast<TimeMarker *>(BLI_findlink(&list, index));
  if (!marker) {
    return false;
  }
  BLI_remlink(&list, marker);
  return true;
}

bool TimeMarkers::remove(TimeMarker *marker)
{
  return BLI_remlink_safe(&list, marker);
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

}  // namespace blender
