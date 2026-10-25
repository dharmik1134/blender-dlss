/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "DNA_grease_pencil_types.h"

namespace blender {

/** \file
 * \ingroup bke
 * \brief Low-level operations for grease pencil that cannot be defined in the C++ header yet.
 */

enum {
  BKE_GREASEPENCIL_BATCH_DIRTY_ALL = 0,
};

struct Object;

extern void (*BKE_grease_pencil_batch_cache_free_object_cb)(Object *object);

void BKE_grease_pencil_batch_cache_dirty_tag(GreasePencil *grease_pencil, int mode);
void BKE_grease_pencil_batch_cache_free_object(Object *object);

}  // namespace blender
