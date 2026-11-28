/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup depsgraph
 */

#pragma once

#include <cstdint>

namespace blender {

/**
 * Returns the unique monotonic evaluation epoch while a single top-level depsgraph evaluation is
 * active, or 0 outside depsgraph evaluation (or when evaluations are nested/concurrent).
 */
uint64_t DEG_active_eval_epoch();

}  // namespace blender
