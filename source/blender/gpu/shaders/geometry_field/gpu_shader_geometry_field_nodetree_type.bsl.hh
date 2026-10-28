/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * The layout of the uniform buffer depends on the uniforms of the GPU material of the field. It is
 * generated at runtime. This file is just a placeholder for the include system.
 */

#pragma once

/* This file must replaced at runtime. The following content is only a possible implementation. */
#pragma runtime_generated

#include "gpu_shader_compat.hh"

struct [[host_shared]] NodeTree {
  float crypto_hash;
  bool32_t thickness_mode;
  float _pad1;
  float _pad2;
};
