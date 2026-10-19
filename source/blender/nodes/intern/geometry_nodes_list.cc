/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include "BKE_node.hh"

#include "FN_field_evaluation.hh"
#include "FN_multi_function_builder.hh"

#include "NOD_geometry_nodes_list.hh"

namespace blender::nodes {

namespace {

/**
 * Outputs the same list for every element. This owns the list, unlike
 * #mf::CustomMF_GenericConstantArray which only references a span.
 */
class ConstantListFunction : public mf::MultiFunction {
 private:
  GListPtr list_;
  mf::Signature signature_;

 public:
  ConstantListFunction(GListPtr list) : list_(std::move(list))
  {
    mf::SignatureBuilder builder{"Constant List", signature_};
    builder.vector_output("Value", list_->cpp_type());
    this->set_signature(&signature_);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    GGroupedArray &lists = params.vector_output(0, "Value");
    const CPPType &type = list_->cpp_type();
    const int size = int(list_->size());

    const GMutableSpan dst = lists.init_constant_size(size, mask);
    if (size == 0) {
      return;
    }

    const GGroupedSpan groups = lists.as_span();
    const std::variant<GSpan, GPointer> values = list_->values();
    if (const auto *span = std::get_if<GSpan>(&values)) {
      mask.foreach_index([&](const int64_t i) {
        type.copy_construct_n(span->data(), dst.slice(groups.group_range(i)).data(), size);
      });
    }
    else if (const auto *value = std::get_if<GPointer>(&values)) {
      mask.foreach_index([&](const int64_t i) {
        type.fill_construct_n(value->get(), dst.slice(groups.group_range(i)).data(), size);
      });
    }
  }

  void hash_unique(UniqueHashBytes &hash) const override
  {
    static constexpr int8_t id = 0;
    hash.add(&id);
    hash.add(list_.get());
  }
};

/** Outputs a list with a single value for every element. */
class SingleValueToListFunction : public mf::MultiFunction {
 private:
  mf::Signature signature_;

 public:
  SingleValueToListFunction(const CPPType &type)
  {
    mf::SignatureBuilder builder{"Single Value to List", signature_};
    builder.single_input("Value", type);
    builder.vector_output("List", type);
    this->set_signature(&signature_);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const GVArray &values = params.readonly_single_input(0, "Value");
    GGroupedArray &lists = params.vector_output(1, "List");

    const GMutableSpan dst = lists.init_constant_size(1, mask);

    const GGroupedSpan groups = lists.as_span();
    mask.foreach_index([&](const int64_t i) {
      values.get_to_uninitialized(i, dst[groups.group_range(i).start()]);
    });
  }
};

}  // namespace

fn::GField single_field_to_list_field(fn::GField field)
{
  BLI_assert(field.data_type().is_single());
  auto fn = std::make_shared<SingleValueToListFunction>(field.cpp_type());
  return fn::GField(fn::FieldOperation::from(std::move(fn), {std::move(field)}), 0);
}

std::optional<fn::GField> list_to_constant_field(GListPtr list)
{
  if (!list) {
    return std::nullopt;
  }
  if (!bke::geo_nodes_base_cpp_type_to_socket_type(list->cpp_type())) {
    /* Lists of e.g. geometries or other lists can't be stored in a field. */
    return std::nullopt;
  }
  auto fn = std::make_shared<ConstantListFunction>(std::move(list));
  return fn::GField(fn::FieldOperation::from(std::move(fn), {}), 0);
}

GListPtr constant_list_field_to_list(const fn::GField &field)
{
  BLI_assert(field.data_type().is_vector());
  if (field.depends_on_input()) {
    return {};
  }
  return GList::from_garray(fn::evaluate_constant_list_field(field));
}

}  // namespace blender::nodes
