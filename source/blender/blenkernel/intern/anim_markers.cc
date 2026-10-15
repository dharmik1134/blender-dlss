/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "DNA_anim_types.h"

#include "BLI_listbase.hh"

namespace blender {

TimeMarkerList::TimeMarkerList(const TimeMarkerList &src) {
    copy_from(src);
}

void TimeMarkerList::copy_from(const TimeMarkerList &src) {
    BLI_duplicatelist(&data, &src.data);
    active_index = src.active_index;
}

TimeMarker *TimeMarkerList::get_active() const {
    return static_cast<TimeMarker *>(BLI_findlink(&data, active_index));
}

void TimeMarkerList::set_active(const TimeMarker *marker) {
    active_index = BLI_findindex(&data, marker);
}

void TimeMarkerList::validate_active() {
    if (active_index < -1) {
        active_index = -1;
        return;
    }

    const int count = data.count();
    if (active_index >= count) {
        active_index = count - 1;
    }
}

bool TimeMarkerList::remove(const int index) {
    const bool is_active = index == active_index;
    TimeMarker *marker = static_cast<TimeMarker *>(BLI_findlink(&data, index));
    if (!marker) {
        return false;
    }
    BLI_remlink(&data, marker);
    if (is_active) {
        active_index = -1;
    }
}

bool TimeMarkerList::remove(TimeMarker *marker) {
    const bool is_active = marker == get_active();
    const bool removed = BLI_remlink_safe(&data, marker);
    if (removed && is_active) {
        active_index = -1;
    }
    return removed;
}

}  // namespace blender
