/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#pragma once

namespace blender {

/* gpu_backend.cc */

void gpu_backend_init_resources();
void gpu_backend_delete_resources();

/* gpu_thread_context.cc */

/** Free the contexts of #gpu::ThreadContextScope. No scope may be active or started meanwhile. */
void gpu_thread_contexts_free();

}  // namespace blender
