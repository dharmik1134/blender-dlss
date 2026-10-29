/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup geo
 */

#include <type_traits>

#include "BKE_attribute_math.hh"
#include "BKE_curves.hh"
#include "BKE_curves_utils.hh"

#include "BLI_array.hh"
#include "BLI_generic_span.hh"
#include "BLI_index_mask.hh"
#include "BLI_index_range.hh"
#include "BLI_threads.hh"
#include "BLI_vector.hh"
#include "BLI_virtual_array.hh"

#include "GEO_smooth_curves.hh"

namespace blender::geometry {

namespace {

/* Plain-old-data mirrors of the small float vector types. Their memory layout matches the
 * corresponding #VecBase types, but their simple layout of consecutive floats lets the compiler
 * auto-vectorize the smoothing loop below. The union-based #VecBase layout (with its swizzle
 * members) otherwise prevents that. */
struct PodFloat2 {
  float x, y;

  PodFloat2() = default;
  explicit PodFloat2(const float value) : x(value), y(value) {}
  constexpr PodFloat2(const float x, const float y) : x(x), y(y) {}

  PodFloat2 operator+(const PodFloat2 &other) const
  {
    return {x + other.x, y + other.y};
  }
  PodFloat2 operator-(const PodFloat2 &other) const
  {
    return {x - other.x, y - other.y};
  }
  PodFloat2 operator*(const float value) const
  {
    return {x * value, y * value};
  }
};

struct PodFloat3 {
  float x, y, z;

  PodFloat3() = default;
  explicit PodFloat3(const float value) : x(value), y(value), z(value) {}
  constexpr PodFloat3(const float x, const float y, const float z) : x(x), y(y), z(z) {}

  PodFloat3 operator+(const PodFloat3 &other) const
  {
    return {x + other.x, y + other.y, z + other.z};
  }
  PodFloat3 operator-(const PodFloat3 &other) const
  {
    return {x - other.x, y - other.y, z - other.z};
  }
  PodFloat3 operator*(const float value) const
  {
    return {x * value, y * value, z * value};
  }
};

template<typename T> struct PodTypeOf;
template<> struct PodTypeOf<float> {
  using type = float;
};
template<> struct PodTypeOf<float2> {
  using type = PodFloat2;
};
template<> struct PodTypeOf<float3> {
  using type = PodFloat3;
};

template<typename T> static typename PodTypeOf<T>::type to_pod(const T &value)
{
  using Point = typename PodTypeOf<T>::type;
  if constexpr (std::is_same_v<T, float>) {
    return value;
  }
  else if constexpr (std::is_same_v<T, float2>) {
    return Point(value.x, value.y);
  }
  else {
    return Point(value.x, value.y, value.z);
  }
}

template<typename T> static T from_pod(const typename PodTypeOf<T>::type &value)
{
  if constexpr (std::is_same_v<T, float>) {
    return value;
  }
  else if constexpr (std::is_same_v<T, float2>) {
    return T(value.x, value.y);
  }
  else {
    return T(value.x, value.y, value.z);
  }
}

}  // namespace

template<typename T>
static void gaussian_blur_1D(const Span<T> src,
                             const int iterations,
                             const VArray<float> &influence_by_point,
                             const bool smooth_ends,
                             const bool keep_shape,
                             const bool is_cyclic,
                             MutableSpan<T> dst)
{
  /**
   * 1D Gaussian-like smoothing function.
   *
   * NOTE: This is the algorithm used by #BKE_gpencil_stroke_smooth_point (legacy),
   *       but generalized and written in C++.
   *
   * This function uses a binomial kernel, which is the discrete version of gaussian blur.
   * The weight for a value at the relative index is:
   * `w = nCr(n, j + n/2) / 2^n = (n/1 * (n-1)/2 * ... * (n-j-n/2)/(j+n/2)) / 2^n`.
   * All weights together sum up to 1.
   * This is equivalent to doing multiple iterations of averaging neighbors,
   * where: `n = iterations * 2 and -n/2 <= j <= n/2`.
   *
   * Now the problem is that `nCr(n, j + n/2)` is very hard to compute for `n > 500`, since even
   * double precision isn't sufficient. A very good robust approximation for `n > 20` is:
   * `nCr(n, j + n/2) / 2^n = sqrt(2/(pi*n)) * exp(-2*j*j/n)`.
   *
   * `keep_shape` is a new option to stop the points from severely deforming.
   * It uses different partially negative weights.
   * `w = 2 * (nCr(n, j + n/2) / 2^n) - (nCr(3*n, j + n) / 2^(3*n))`
   * `  ~ 2 * sqrt(2/(pi*n)) * exp(-2*j*j/n) - sqrt(2/(pi*3*n)) * exp(-2*j*j/(3*n))`
   * All weights still sum up to 1.
   * Note that these weights only work because the averaging is done in relative coordinates.
   */

  BLI_assert(!src.is_empty());
  BLI_assert(src.size() == dst.size());

  /* Avoid computation if there is just one point. */
  if (src.size() == 1) {
    return;
  }

  struct StepWeight {
    int64_t offset;  // could be a int but there would be wasted space, so why not?
    float w_diff;
  };
  Vector<StepWeight, 64> step_weights(iterations);
  /* Weight Initialization. */
  const int n_half = keep_shape ? (iterations * iterations) / 8 + iterations :
                                  (iterations * iterations) / 4 + 2 * iterations + 12;
  double curr_w = keep_shape ? 2.0 : 1.0;
  double curr_w2 = keep_shape ?
                       (1.0 / M_SQRT3) * exp((2 * iterations * iterations) / double(n_half * 3)) :
                       0.0;

  const int64_t total_points = src.size();
  const int64_t last_pt = total_points - 1;

  double safe_total_w = 0.0;
  for (const int64_t step : IndexRange(iterations)) {
    const int offset = iterations - step;
    step_weights[step] = {offset, float(curr_w - curr_w2)};
    safe_total_w += 2.0 * step_weights[step].w_diff;
    curr_w *= (n_half + offset) / double(n_half + 1 - offset);
    curr_w2 *= (n_half * 3 + offset) / double(n_half * 3 + 1 - offset);
  }

  const double final_w_diff = curr_w - curr_w2;
  safe_total_w += final_w_diff;
  const float inv_total_w = float(1.0 / safe_total_w);

  const int64_t max_offset = iterations;
  const int64_t safe_begin = std::min(max_offset, total_points);
  const int64_t safe_end = std::max(safe_begin, total_points - max_offset);
  const IndexRange safe(safe_begin, safe_end - safe_begin);

  const int threads_num = BLI_system_thread_count();
  constexpr int64_t min_grain_size = 1024;
  constexpr int64_t max_grain_size = 32768;

  const int64_t grain_size = std::clamp(
      (safe.size() - 1) / (threads_num * 4), min_grain_size, max_grain_size);

  const IndexRange edges[2] = {IndexRange(0, safe_begin),
                               IndexRange(safe_end, total_points - safe_end)};

  devirtualize_varray(influence_by_point, [&](const auto influence_by_point) {
    for (const IndexRange edge : edges) {
      threading::parallel_for(edge, 1024, [&](const IndexRange range) {
        for (const int64_t index : range) {
          if (ELEM(index, 0, last_pt) && !smooth_ends && !is_cyclic) {
            dst[index] = src[index];
            continue;
          }

          T accum(0);
          double total_w = 0.0;
          const T cval = src[index];

          for (const StepWeight &sw : step_weights) {
            const int64_t offset = sw.offset;
            double w_before = sw.w_diff;
            double w_after = sw.w_diff;

            int64_t before = index - offset;
            int64_t after = index + offset;

            if (is_cyclic) {
              before = before % total_points;
              if (before < 0) {
                before += total_points;
              }
              after = after % total_points;
            }
            else {
              if (!smooth_ends && (before < 0)) {
                w_before *= -before / float(index);
              }
              before = math::max(before, int64_t(0));

              if (!smooth_ends && (after > last_pt)) {
                w_after *= (after - (total_points - 1)) / float(total_points - 1 - index);
              }
              after = math::min(after, last_pt);
            }

            accum += (src[before] - cval) * w_before;
            accum += (src[after] - cval) * w_after;
            total_w += w_before + w_after;
          }
          total_w += final_w_diff;
          dst[index] = cval + (influence_by_point[index] * accum) / total_w;
        }
      });
    }

    threading::parallel_for(safe, grain_size, [&](const IndexRange range) {
      using Point = typename PodTypeOf<T>::type;
      const T *const src_data = src.data();
      T *const dst_data = dst.data();

#if defined(__SSE2__) || defined(__ARM_NEON) || defined(__AVX2__) || defined(__wasm_simd128__) || \
    defined(__ALTIVEC__)
      constexpr bool try_lane_batching = true;
#else
      constexpr bool try_lane_batching = false;
#endif

      int64_t index = range.start();
      if constexpr (try_lane_batching) {
        constexpr int64_t lanes = 4;
        if (range.size() >= 64) {
          for (; index + lanes <= range.one_after_last(); index += lanes) {
            Point center[lanes];
            Point accum[lanes];
            for (const int64_t lane : IndexRange(lanes)) {
              center[lane] = to_pod(src_data[index + lane]);
              accum[lane] = Point(0);
            }
            for (const StepWeight &sw : step_weights) {
              const int64_t offset = sw.offset;
              const float w = sw.w_diff;
/* -O3 completely unrolls this loop and then fails to SLP-vectorize the lane math
 * (measured ~3x slower); force it to stay rolled. */
#if defined(__GNUC__) && !defined(__clang__)
#  pragma GCC unroll 1
#endif
              for (const int64_t lane : IndexRange(lanes)) {
                const Point before = to_pod(src_data[index - offset + lane]);
                const Point after = to_pod(src_data[index + offset + lane]);
                accum[lane] = accum[lane] + (before - center[lane]) * w;
                accum[lane] = accum[lane] + (after - center[lane]) * w;
              }
            }
            for (const int64_t lane : IndexRange(lanes)) {
              const Point result = center[lane] +
                                   accum[lane] * (influence_by_point[index + lane] * inv_total_w);
              dst_data[index + lane] = from_pod<T>(result);
            }
          }
        }
      }
      for (; index < range.one_after_last(); ++index) {
        T accum(0);
        const T cval = src[index];
        for (const StepWeight &sw : step_weights) {
          const int64_t offset = sw.offset;
          const float w = sw.w_diff;
          accum += (src[index - offset] - cval) * w;
          accum += (src[index + offset] - cval) * w;
        }
        dst[index] = cval + accum * (float(influence_by_point[index]) * inv_total_w);
      }
    });
  });
}

void gaussian_blur_1D(const GSpan src,
                      const int iterations,
                      const VArray<float> &influence_by_point,
                      const bool smooth_ends,
                      const bool keep_shape,
                      const bool is_cyclic,
                      GMutableSpan dst)
{
  bke::attribute_math::to_static_type(src.type(), [&]<typename T>() {
    /* Only allow smoothing of float, float2, or float3. */
    /* Reduces unnecessary code generation. */
    if constexpr (is_same_any_v<T, float, float2, float3>) {
      gaussian_blur_1D(src.typed<T>(),
                       iterations,
                       influence_by_point,
                       smooth_ends,
                       keep_shape,
                       is_cyclic,
                       dst.typed<T>());
    }
  });
}

void smooth_curve_attribute(const IndexMask &curves_to_smooth,
                            const OffsetIndices<int> points_by_curve,
                            const VArray<bool> &point_selection,
                            const VArray<bool> &cyclic,
                            const int iterations,
                            const VArray<float> &influence_by_point,
                            const bool smooth_ends,
                            const bool keep_shape,
                            GMutableSpan attribute_data)
{
  VArraySpan<float> influences(influence_by_point);

  auto smooth_points_range =
      [&](const IndexRange range, const bool cyclic, Vector<std::byte> &orig_data) {
        GMutableSpan dst_data = attribute_data.slice(range);
        orig_data.resize(dst_data.size_in_bytes());
        dst_data.type().copy_assign_n(dst_data.data(), orig_data.data(), range.size());
        const GSpan src_data(dst_data.type(), orig_data.data(), range.size());

        gaussian_blur_1D(src_data,
                         iterations,
                         VArray<float>::from_span(influences.slice(range)),
                         smooth_ends,
                         keep_shape,
                         cyclic,
                         dst_data);
      };

  curves_to_smooth.foreach_index(
      [&](const int curve_i) {
        Vector<std::byte> orig_data;
        const IndexRange points = points_by_curve[curve_i];

        IndexMaskMemory memory;
        const IndexMask selection_mask = IndexMask::from_bools(points, point_selection, memory);
        if (selection_mask.is_empty()) {
          return;
        }

        const std::optional<IndexRange> selection_range = selection_mask.to_range();
        if (selection_range && *selection_range == points) {
          smooth_points_range(points, cyclic[curve_i], orig_data);
        }
        else {
          selection_mask.foreach_range([&](const IndexRange range) {
            /* Individual ranges should be treated as non-cyclic. */
            smooth_points_range(range, false, orig_data);
          });
        }
      },
      exec_mode::grain_size(512));
}

void smooth_curve_attribute(const IndexMask &curves_to_smooth,
                            const OffsetIndices<int> points_by_curve,
                            const VArray<bool> &point_selection,
                            const VArray<bool> &cyclic,
                            const int iterations,
                            const float influence,
                            const bool smooth_ends,
                            const bool keep_shape,
                            GMutableSpan attribute_data)
{
  smooth_curve_attribute(curves_to_smooth,
                         points_by_curve,
                         point_selection,
                         cyclic,
                         iterations,
                         VArray<float>::from_single(influence, points_by_curve.total_size()),
                         smooth_ends,
                         keep_shape,
                         attribute_data);
}

void smooth_curve_positions(bke::CurvesGeometry &curves,
                            const IndexMask &curves_to_smooth,
                            const VArray<bool> &point_selection,
                            const int iterations,
                            const VArray<float> &influence_by_point,
                            const bool smooth_ends,
                            const bool keep_shape)
{
  bke::MutableAttributeAccessor attributes = curves.attributes_for_write();
  const OffsetIndices points_by_curve = curves.points_by_curve();
  const VArray<bool> cyclic = curves.cyclic();
  if (!curves.has_curve_with_type(CURVE_TYPE_BEZIER)) {
    bke::GSpanAttributeWriter positions = attributes.lookup_for_write_span("position");
    smooth_curve_attribute(curves_to_smooth,
                           points_by_curve,
                           point_selection,
                           cyclic,
                           iterations,
                           influence_by_point,
                           smooth_ends,
                           keep_shape,
                           positions.span);
    positions.finish();
  }
  else {
    IndexMaskMemory memory;
    const IndexMask bezier_curves_to_smooth = curves.indices_for_curve_type(
        CURVE_TYPE_BEZIER, curves_to_smooth, memory);

    /* Write the positions of the handles and the control points into a flat array.
     * This will smooth the handle positions together with the control point positions, because the
     * smoothing algorithm takes neighboring values to apply the gaussian smoothing to. */
    Array<float3> all_positions = bke::curves::bezier::retrieve_all_positions(
        curves, bezier_curves_to_smooth);

    VArraySpan<float> influences(influence_by_point);
    bezier_curves_to_smooth.foreach_index(
        [&](const int curve) {
          Vector<float3> orig_data;
          const IndexRange points = points_by_curve[curve];

          IndexMaskMemory memory;
          const IndexMask selection_mask = IndexMask::from_bools(points, point_selection, memory);
          if (selection_mask.is_empty()) {
            return;
          }

          selection_mask.foreach_range([&](const IndexRange range) {
            IndexRange positions_range(range.start() * 3, range.size() * 3);
            /* Ignore the left handle of the first point and the right handle of the last point. */
            if (!smooth_ends && !cyclic[curve]) {
              positions_range = positions_range.drop_front(1).drop_back(1);
            }
            MutableSpan<float3> dst_data = all_positions.as_mutable_span().slice(positions_range);

            orig_data.resize(dst_data.size());
            orig_data.as_mutable_span().copy_from(dst_data);

            /* The influence is mapped from handle+control point index to only control point index.
             */
            Array<float> point_influences(positions_range.size());
            if (!smooth_ends && !cyclic[curve]) {
              threading::parallel_for(
                  positions_range.index_range(), 4096, [&](const IndexRange influences_range) {
                    for (const int index : influences_range) {
                      /* Account for the left handle of the first
                       * point being ignored. */
                      point_influences[index] = influences.slice(range)[(index + 1) / 3];
                    }
                  });
            }
            else {
              threading::parallel_for(
                  positions_range.index_range(), 4096, [&](const IndexRange influences_range) {
                    for (const int index : influences_range) {
                      point_influences[index] = influences.slice(range)[index / 3];
                    }
                  });
            }

            gaussian_blur_1D(orig_data.as_span(),
                             iterations,
                             VArray<float>::from_span(point_influences.as_span()),
                             smooth_ends,
                             keep_shape,
                             cyclic[curve],
                             dst_data);
          });
        },
        exec_mode::grain_size(512));

    /* Copy the resulting values from the flat array back into the three position attributes for
     * the left and right handles as well as the control points. */
    bke::curves::bezier::write_all_positions(curves, bezier_curves_to_smooth, all_positions);

    /* Smooth the other curve positions. */
    const IndexMask other_curves_to_smooth = bezier_curves_to_smooth.complement(
        curves.curves_range(), memory);
    if (!other_curves_to_smooth.is_empty()) {
      bke::GSpanAttributeWriter positions = attributes.lookup_for_write_span("position");
      smooth_curve_attribute(other_curves_to_smooth,
                             points_by_curve,
                             point_selection,
                             cyclic,
                             iterations,
                             influence_by_point,
                             smooth_ends,
                             keep_shape,
                             positions.span);
      positions.finish();
    }

    curves.calculate_bezier_auto_handles();
    curves.calculate_bezier_aligned_handles();
  }

  curves.tag_positions_changed();
}

void smooth_curve_positions(bke::CurvesGeometry &curves,
                            const IndexMask &curves_to_smooth,
                            const VArray<bool> &point_selection,
                            const int iterations,
                            const float influence,
                            const bool smooth_ends,
                            const bool keep_shape)
{
  smooth_curve_positions(curves,
                         curves_to_smooth,
                         point_selection,
                         iterations,
                         VArray<float>::from_single(influence, curves.points_num()),
                         smooth_ends,
                         keep_shape);
}

}  // namespace blender::geometry
