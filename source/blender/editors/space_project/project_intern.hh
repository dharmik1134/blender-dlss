/* SPDX-FileCopyrightText: 2008 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spuserpref
 */

#pragma once

#include "DNA_userdef_types.h"
#include "WM_types.hh"

namespace blender {

struct ARegionType;
struct bContext;
struct Panel;

/* internal exports only */

void PROJECT_OT_new(wmOperatorType *ot);
void PROJECT_OT_open(wmOperatorType *ot);
void PROJECT_OT_close(wmOperatorType *ot);

void PROJECT_OT_splash_image_create(wmOperatorType *ot);
void PROJECT_OT_splash_image_clear(wmOperatorType *ot);

}  // namespace blender
