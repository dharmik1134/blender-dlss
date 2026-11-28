/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 *
 * Defines shared between the geometry nodes GPU field evaluator (`geometry_nodes_gpu_field.cc`)
 * and the compute shader that evaluates the fields (`gpu_shader_geometry_field_eval.bsl.hh`).
 */

#pragma once

#define GEOMETRY_FIELD_GROUP_SIZE 64

/** Number of attribute buffers that a field can read, see #geometry_field::Inputs. */
[[maybe_unused]] static constexpr int GEOMETRY_FIELD_INPUT_LEN = 15;

/** Maximum number of field outputs evaluated in a single GPU dispatch. */
[[maybe_unused]] static constexpr int GEOMETRY_FIELD_OUTPUT_LEN = 4;

/* Type of the values in an output buffer, set as compilation constant. Vectors and colors are
 * stored as consecutive floats. */
[[maybe_unused]] static constexpr int GEOMETRY_FIELD_TYPE_NONE = 0;
[[maybe_unused]] static constexpr int GEOMETRY_FIELD_TYPE_FLOAT = 1;
[[maybe_unused]] static constexpr int GEOMETRY_FIELD_TYPE_INT = 2;
