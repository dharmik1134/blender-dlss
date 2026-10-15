/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "DNA_anim_marker_types.h"

#include "BLI_listbase.hh"

namespace blender {

TimeMarkerList::TimeMarkerList(const TimeMarkerList &src) {
    copy_from(src);
}

void TimeMarkerList::copy_from(const TimeMarkerList &src) {
    BLI_duplicatelist(&data, &src.data);
}

bool TimeMarkerList::remove(const int index) {
    TimeMarker *marker = static_cast<TimeMarker *>(BLI_findlink(&data, index));
    if (!marker) {
        return false;
    }
    BLI_remlink(&data, marker);
    return true;
}

bool TimeMarkerList::remove(TimeMarker *marker) {
    return BLI_remlink_safe(&data, marker);
}

}  // namespace blender
