/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "DNA_anim_marker_types.h"

#include "BLI_listbase.hh"

namespace blender {

TimeMarkers::TimeMarkers(const TimeMarkers &src)
{
  copy_from(src);
}

void TimeMarkers::copy_from(const TimeMarkers &src)
{
  BLI_duplicatelist(&list, &src.list);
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

}  // namespace blender
