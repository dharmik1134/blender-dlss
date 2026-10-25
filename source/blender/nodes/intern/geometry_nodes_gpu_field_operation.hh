/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include "FN_field.hh"

namespace blender {
struct bNode;
}

namespace blender::nodes::gpu_field {

/**
 * A field operation that remembers the node that created it, so that it can be evaluated with the
 * GPU function of the node. The node is only accessed while evaluating the node tree that contains
 * it.
 */
class NodeFieldOperation : public fn::FieldOperation {
 private:
  const bNode &node_;

 public:
  NodeFieldOperation(const bNode &node,
                     std::shared_ptr<const mf::MultiFunction> fn,
                     Vector<fn::GField> inputs);
  NodeFieldOperation(const bNode &node, const mf::MultiFunction &fn, Vector<fn::GField> inputs);

  const bNode &node() const
  {
    return node_;
  }
};

}  // namespace blender::nodes::gpu_field
