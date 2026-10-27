/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include <optional>

#include "BKE_list.hh"

#include "FN_field.hh"

#include "NOD_geometry_nodes_list_fwd.hh"

namespace blender::nodes {

using bke::is_ListPtr_v;

/**
 * Create a field that outputs the same list for every element. This is the list counterpart of
 * #GField::from_constant and allows lists to be used where a list field is expected.
 *
 * \return An empty optional if the values of the list can't be stored in a field, e.g. because
 * they are geometries.
 */
std::optional<fn::GListField> list_to_constant_field(GListPtr list);

/**
 * Evaluate a field that outputs a list for every element into a single list. Only works if the
 * field does not depend on any context input, because there is no context to evaluate it in.
 *
 * \return A null pointer if the field is context dependent.
 */
GListPtr constant_list_field_to_list(const fn::GListField &field);

/**
 * Wrap a field that outputs a single value in a field that outputs a list containing just that
 * value for every element. This allows single values and ordinary fields to be used where a list
 * field is expected.
 */
fn::GListField single_field_to_list_field(fn::GField field);

}  // namespace blender::nodes
