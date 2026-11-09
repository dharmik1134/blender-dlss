/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 *
 * Experimental evaluation of fields with GPU compute shaders. The shader is generated with a GPU
 * material from the GPU functions of the nodes that created the field (#bke::bNodeType::gpu_fn),
 * like the shader operations of the compositor. The evaluated values stay in a GPU buffer that is
 * only read back when the values are accessed on the CPU (see #bke::GList::GPUData).
 *
 * Only some nodes, implicit conversions and field inputs are supported. Fields that use anything
 * else are evaluated on the CPU as usual.
 */

#pragma once

#include "BLI_span.hh"
#include "BLI_string_ref.hh"
#include "BLI_vector.hh"

namespace blender {
namespace bke {
class GeometryComponent;
enum class AttrDomain : int8_t;
}  // namespace bke
namespace fn {
class GField;
template<typename T> class Field;
}  // namespace fn
}  // namespace blender

namespace blender::nodes::gpu_field {

/**
 * GPU evaluation is experimental. Capture Attribute nodes use it when their GPU mode is Custom and
 * Allow GPU is enabled. For testing, it can be forced for all nodes in the automatic mode.
 */
void set_forced(bool forced);
bool is_forced();

/** Free the GPU buffers that are kept between evaluations, before the GPU module is exited. */
void free_gpu_resources();

/**
 * Evaluate the fields on the GPU for all elements of the domain and add the results as attributes
 * with GPU storage. Returns whether each field was captured. The fields that weren't have to be
 * captured on the CPU. Only anonymous attributes on meshes, point clouds and curves are supported,
 * and the selection must be constant true.
 */
Vector<bool> try_capture_fields_on_gpu(bke::GeometryComponent &component,
                                       Span<StringRef> names,
                                       bke::AttrDomain domain,
                                       const fn::Field<bool> &selection,
                                       Span<fn::GField> fields);

}  // namespace blender::nodes::gpu_field
