/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include "BLI_color_types.hh"
#include "BLI_math_vector_types.hh"

#include "BKE_colorband.hh"
#include "BKE_colortools.hh"
#include "BKE_node_socket_value.hh"

#include "DNA_node_types.h"

#include "NOD_geometry_nodes_closure.hh"
#include "NOD_geometry_nodes_closure_builtin.hh"

namespace blender::nodes {

using bke::SocketValueVariant;

class ClosureMultiFunctionForFloatCurve : public mf::MultiFunction {
 private:
  const CurveMapping &curve_mapping_;

 public:
  ClosureMultiFunctionForFloatCurve(const CurveMapping &curve_mapping)
      : curve_mapping_(curve_mapping)
  {
    static const mf::Signature signature = []() {
      mf::Signature signature;
      mf::SignatureBuilder builder{"Float Curve Closure", signature};
      builder.single_input<float>("Input");
      builder.single_output<float>("Output");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const VArray<float> &inputs = params.readonly_single_input<float>(0, "Input");
    MutableSpan<float> outputs = params.uninitialized_single_output<float>(1, "Output");

    mask.foreach_index([&](const int64_t i) {
      outputs[i] = BKE_curvemapping_evaluateF(&curve_mapping_, 0, inputs[i]);
    });
  }
};

class ClosureMultiFunctionForVectorCurve : public mf::MultiFunction {
 private:
  const CurveMapping &curve_mapping_;

 public:
  ClosureMultiFunctionForVectorCurve(const CurveMapping &curve_mapping)
      : curve_mapping_(curve_mapping)
  {
    static const mf::Signature signature = []() {
      mf::Signature signature;
      mf::SignatureBuilder builder{"Vector Curve Closure", signature};
      builder.single_input<float3>("Input");
      builder.single_output<float3>("Output");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const VArray<float3> &inputs = params.readonly_single_input<float3>(0, "Input");
    MutableSpan<float3> outputs = params.uninitialized_single_output<float3>(1, "Output");

    mask.foreach_index([&](const int64_t i) {
      BKE_curvemapping_evaluate3F(&curve_mapping_, outputs[i], inputs[i]);
    });
  }
};

class ClosureMultiFunctionForColorCurve : public mf::MultiFunction {
 private:
  const CurveMapping &curve_mapping_;

 public:
  ClosureMultiFunctionForColorCurve(const CurveMapping &curve_mapping)
      : curve_mapping_(curve_mapping)
  {
    static const mf::Signature signature = []() {
      mf::Signature signature;
      mf::SignatureBuilder builder{"Color Curve Closure", signature};
      builder.single_input<ColorGeometry4f>("Input");
      builder.single_output<ColorGeometry4f>("Output");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const VArray<ColorGeometry4f> &inputs = params.readonly_single_input<ColorGeometry4f>(0,
                                                                                          "Input");
    MutableSpan<ColorGeometry4f> outputs = params.uninitialized_single_output<ColorGeometry4f>(
        1, "Output");

    mask.foreach_index([&](const int64_t i) {
      BKE_curvemapping_evaluateRGBF(&curve_mapping_, outputs[i], inputs[i]);
      outputs[i].a = inputs[i].a;
    });
  }
};

class ClosureMultiFunctionForColorRamp : public mf::MultiFunction {
 private:
  const ColorBand &color_ramp_;

 public:
  ClosureMultiFunctionForColorRamp(const ColorBand &color_ramp) : color_ramp_(color_ramp)
  {
    static const mf::Signature signature = []() {
      mf::Signature signature;
      mf::SignatureBuilder builder{"Color Ramp Closure", signature};
      builder.single_input<float>("Input");
      builder.single_output<ColorGeometry4f>("Output");
      return signature;
    }();
    this->set_signature(&signature);
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const VArray<float> &inputs = params.readonly_single_input<float>(0, "Input");
    MutableSpan<ColorGeometry4f> outputs = params.uninitialized_single_output<ColorGeometry4f>(
        1, "Output");

    mask.foreach_index(
        [&](const int64_t i) { BKE_colorband_evaluate(&color_ramp_, inputs[i], outputs[i]); });
  }
};

/**
 * Makes a copy of the #CurveMapping to decouple the lifetime from the input.
 * This is important for closures that are stored for a longer period of time.
 */
static const CurveMapping &copy_curve_mapping_in_scope(ResourceScope &scope,
                                                       const CurveMapping &curve_mapping)
{
  CurveMapping *copy = BKE_curvemapping_copy(&curve_mapping);
  BKE_curvemapping_init(copy);
  scope.add_destruct_call([copy]() { BKE_curvemapping_free(copy); });
  return *copy;
}

static const ColorBand &copy_color_ramp_in_scope(ResourceScope &scope, const ColorBand &color_ramp)
{
  ColorBand *copy = BKE_colorband_copy_or_null(&color_ramp);
  scope.add_destruct_call([copy]() { MEM_delete(copy); });
  return *copy;
}

ClosurePtr closure_from_float_curve_mapping(const CurveMapping &curve_mapping)
{
  auto scope = std::make_unique<ResourceScope>();
  const CurveMapping &copied_curve_mapping = copy_curve_mapping_in_scope(*scope, curve_mapping);
  return Closure::from_multi_function(
      ClosureSignature::from_builtin(CLOSURE_SOCKET_VALUE_TYPE_FLOAT_CURVE),
      std::make_shared<ClosureMultiFunctionForFloatCurve>(copied_curve_mapping),
      {SocketValueVariant(0.0f)},
      std::nullopt,
      {},
      std::move(scope));
}

ClosurePtr closure_from_vector_curve_mapping(const CurveMapping &curve_mapping)
{
  auto scope = std::make_unique<ResourceScope>();
  const CurveMapping &copied_curve_mapping = copy_curve_mapping_in_scope(*scope, curve_mapping);
  return Closure::from_multi_function(
      ClosureSignature::from_builtin(CLOSURE_SOCKET_VALUE_TYPE_VECTOR_CURVE),
      std::make_shared<ClosureMultiFunctionForVectorCurve>(copied_curve_mapping),
      {SocketValueVariant(float3(0.0f))},
      std::nullopt,
      {},
      std::move(scope));
}

ClosurePtr closure_from_color_curve_mapping(const CurveMapping &curve_mapping)
{
  auto scope = std::make_unique<ResourceScope>();
  const CurveMapping &copied_curve_mapping = copy_curve_mapping_in_scope(*scope, curve_mapping);
  return Closure::from_multi_function(
      ClosureSignature::from_builtin(CLOSURE_SOCKET_VALUE_TYPE_COLOR_CURVE),
      std::make_shared<ClosureMultiFunctionForColorCurve>(copied_curve_mapping),
      {SocketValueVariant(ColorGeometry4f(0.0f, 0.0f, 0.0f, 0.0f))},
      std::nullopt,
      {},
      std::move(scope));
}

ClosurePtr closure_from_color_ramp(const ColorBand &color_ramp)
{
  auto scope = std::make_unique<ResourceScope>();
  const ColorBand &copied_color_ramp = copy_color_ramp_in_scope(*scope, color_ramp);
  return Closure::from_multi_function(
      ClosureSignature::from_builtin(CLOSURE_SOCKET_VALUE_TYPE_COLOR_RAMP),
      std::make_shared<ClosureMultiFunctionForColorRamp>(copied_color_ramp),
      {SocketValueVariant(0.0f)},
      std::nullopt,
      {},
      std::move(scope));
}

}  // namespace blender::nodes
