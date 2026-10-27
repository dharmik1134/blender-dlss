/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include "FN_multi_function.hh"

#include "NOD_geometry_exec.hh"
#include "NOD_geometry_nodes_list.hh"

namespace blender::nodes {

class ListFieldContext : public FieldContext {
 public:
  ListFieldContext() = default;

  GVArray get_varray_for_input(const FieldInput &field_input,
                               const IndexMask &mask,
                               ResourceScope & /*scope*/) const override;
};

class SampleIndexFunction : public mf::MultiFunction {
  GListPtr list_;
  mf::Signature signature_;

 public:
  SampleIndexFunction(GListPtr list);

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override;
  void hash_unique(UniqueHashBytes &hash) const override;
};

bool execute_multi_function_on_value_variant__list(const MultiFunction &fn,
                                                   const std::shared_ptr<MultiFunction> &owned_fn,
                                                   const Span<SocketValueVariant *> input_values,
                                                   const Span<SocketValueVariant *> output_values,
                                                   GeoNodesUserData *user_data,
                                                   std::string &r_error_message);

GListPtr evaluate_field_to_list(GField field, const int64_t count);

/** True when the groups of both spans have the same sizes, without comparing their values. */
bool have_same_group_sizes(const GGroupedSpan &a, const GGroupedSpan &b);

/** The range of the values of all groups in #GGroupedSpan::data. */
IndexRange get_values_range(const GGroupedSpan &groups);

/**
 * The vectors selected by \a mask in a flat array. Vectors computed in a field are always stored
 * that way, so a copy into \a r_storage is only necessary in rare cases.
 */
GGroupedSpan grouped_span_ensure(const GVVectorArray &vectors,
                                 const IndexMask &mask,
                                 std::optional<GVectorArray> &r_storage);

/**
 * Wraps a multi-function that works on single values so that it is applied to every value of a
 * list instead. Every output and the inputs selected by \a input_is_list become lists. Other
 * inputs stay single values, which are used for every value in the lists of their element.
 *
 * This is the list-field counterpart of #execute_multi_function_on_value_variant__list, which does
 * the same thing for lists that are not part of a field.
 */
class SingleToListWrapFunction : public mf::MultiFunction {
 private:
  const MultiFunction &fn_;
  std::shared_ptr<MultiFunction> owned_fn_;
  /** Whether each parameter of #fn_ is a list in this function's signature. */
  Array<bool> param_is_list_;
  mf::Signature signature_;

 public:
  /** \param input_is_list: Whether each input of \a fn, in order, is passed a list. */
  SingleToListWrapFunction(const MultiFunction &fn,
                           std::shared_ptr<MultiFunction> owned_fn,
                           Span<bool> input_is_list);

  void call(const IndexMask &mask, mf::Params params, mf::Context context) const override;
  void hash_unique(UniqueHashBytes &hash) const override;
};

}  // namespace blender::nodes
