/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

/** \file
 * \ingroup geo
 *
 * Spray, foam and air bubbles for particle-based liquids, following "Unified Spray, Foam and Air
 * Bubbles for Particle-Based Fluids" (Ihmsen et al. 2012). Equation numbers refer to that paper.
 *
 * Every liquid particle measures how likely it is to mix with air: when particles move towards
 * each other (trapped air), at the crest of a wave, and in proportion to its kinetic energy. It
 * emits "diffuse" particles accordingly. Each diffuse particle is then classified by how many
 * liquid particles surround it, and moves like spray (ballistic), foam (carried on the surface)
 * or bubbles (rising through the liquid).
 */

#include "BLI_array.hh"
#include "BLI_math_vector.hh"
#include "BLI_math_vector_types.hh"
#include "BLI_span.hh"
#include "BLI_utility_mixins.hh"
#include "BLI_vector.hh"

#include "GEO_point_grid.hh"

namespace blender::geometry::whitewater {

/** How a diffuse particle moves. Decided again in every step. */
enum class ParticleType : int8_t {
  /** Few liquid neighbors: flies ballistically. */
  Spray = 0,
  /** At the surface: carried by the liquid, dissolves over time. */
  Foam = 1,
  /** Inside the liquid: rises with buoyancy and is dragged along by the flow. */
  Bubble = 2,
};

struct Settings {
  /**
   * Influence radius `h` of the kernel. The paper's reference neighborhood is two particle
   * spacings, which surrounds a particle with about 33 neighbors.
   */
  float search_radius = 0.1f;
  float3 gravity = float3(0.0f, 0.0f, -9.81f);
  /**
   * Diffuse particles per second that a liquid particle emits at full potential (Eq. 8). The
   * defaults give about as much spray and foam as Mantaflow's default whitewater on a dam break.
   */
  float trapped_air_rate = 100.0f;
  float wave_crest_rate = 500.0f;
  /** Thresholds `tau_min` and `tau_max` of the clamping function (Eq. 1) for each potential. */
  float2 trapped_air_range = float2(5.0f, 20.0f);
  float2 wave_crest_range = float2(2.0f, 8.0f);
  float2 energy_range = float2(1.0f, 5.0f);
  /**
   * Bubble buoyancy `k_b` as a multiple of gravity, and drag `k_d` as the fraction of the
   * velocity difference to the liquid that is removed in one of the paper's 1/50 second steps
   * (Section 3.2). Bubbles rise with `k_b * |g| * 0.02 / k_d` relative to the liquid.
   */
  float buoyancy = 2.0f;
  float drag = 0.8f;
  /** Range of the initial foam lifetime in seconds. */
  float2 lifetime_range = float2(2.0f, 5.0f);
  uint32_t seed = 0;
};

/** Generation potentials of a liquid particle, before clamping (Section 3.1). */
struct Potentials {
  /** Scaled velocity difference `v_diff` (Eq. 2). */
  float trapped_air = 0.0f;
  /** Convex curvature `kappa~` (Eq. 5, 6), zero unless moving along the normal (Eq. 7). */
  float wave_crest = 0.0f;
  /** Kinetic energy per unit mass, `0.5 * |v|^2`. */
  float kinetic_energy = 0.0f;
  /** Whether the particle has enough neighbors for the estimates to be meaningful. */
  bool can_emit = false;
};

/** Diffuse particles, stored as one array per attribute. */
struct Particles {
  Vector<float3> positions;
  Vector<float3> velocities;
  /** Remaining lifetime in seconds. Only foam ages (Section 3.2, "Dissolution"). */
  Vector<float> lifetimes;
  Vector<ParticleType> types;

  int size() const
  {
    return int(positions.size());
  }
};

/** Map a potential to [0, 1] between the two thresholds (Eq. 1). */
float clamp_potential(float value, float2 range);

/** Linear weighting function, one at the center and zero at the influence radius (Eq. 3). */
inline float kernel(const float distance, const float radius)
{
  return std::max(1.0f - distance / radius, 0.0f);
}

/**
 * The liquid particles, a search structure for their neighborhoods and what the potentials need
 * to know about each neighborhood. Both the liquid and the diffuse particles are classified by
 * how many liquid particles are within the search radius. Counts are compared to the count of a
 * fully surrounded particle, so that the paper's thresholds apply no matter how many particles
 * the liquid uses per voxel.
 */
class Liquid : NonCopyable, NonMovable {
  Span<float3> positions_;
  Span<float3> velocities_;
  PointGrid grid_;
  Array<int> neighbor_counts_;
  Array<float3> neighbor_direction_sums_;
  float full_neighbor_count_;

 public:
  /** \note The spans must outlive this object. */
  Liquid(Span<float3> positions, Span<float3> velocities, float search_radius);

  Span<float3> positions() const
  {
    return positions_;
  }
  Span<float3> velocities() const
  {
    return velocities_;
  }
  float search_radius() const
  {
    return grid_.radius();
  }
  /** Number of other liquid particles within the search radius of each liquid particle. */
  Span<int> neighbor_counts() const
  {
    return neighbor_counts_;
  }
  /**
   * Sum of the unit vectors from every neighbor to each liquid particle. At the surface it points
   * out of the liquid: it is the negative gradient of the particle density for the linear kernel.
   */
  Span<float3> neighbor_direction_sums() const
  {
    return neighbor_direction_sums_;
  }
  /** Neighbor count of a particle inside the liquid. The 90th percentile of all counts. */
  float full_neighbor_count() const
  {
    return full_neighbor_count_;
  }

  /** Number of liquid particles within the search radius of `position`. */
  int count_neighbors(const float3 &position) const
  {
    return grid_.count_in_radius(position);
  }

  /** Call `fn(index, offset, distance, weight)` for liquid particles near `position`, where
   * `offset` is `position - neighbor_position`, `distance` its length and `weight` is #kernel. */
  template<typename Fn> void foreach_neighbor(const float3 &position, Fn &&fn) const
  {
    grid_.foreach_in_radius(position, [&](const int index, const float distance_sq) {
      const float distance = std::sqrt(distance_sq);
      fn(index, position - positions_[index], distance, kernel(distance, grid_.radius()));
    });
  }
};

/**
 * Compute the generation potentials of every liquid particle (Section 3.1). Trapped air and wave
 * crest are left at zero for particles whose kinetic energy is below the energy threshold, since
 * Eq. 8 makes their emission zero anyway.
 */
Array<Potentials> compute_potentials(const Liquid &liquid, const Settings &settings);

/**
 * Number of diffuse particles that a liquid particle emits in a time step (Eq. 8). The result is
 * fractional; #emit rounds it randomly so that small rates still emit on average.
 */
float emission_count(const Potentials &potentials, const Settings &settings, float delta_time);

/** Classify every particle and move it by one time step (Section 3.2). Removes dissolved foam. */
void advect(const Liquid &liquid,
            const Settings &settings,
            float delta_time,
            Particles &particles);

/**
 * Emit new particles from every liquid particle with potential. They are placed in a cylinder
 * around the liquid particle that extends along its velocity over one time step (Section 3.1,
 * "Sampling"). The result is deterministic for the same input.
 */
void emit(const Liquid &liquid,
          Span<Potentials> potentials,
          const Settings &settings,
          float delta_time,
          Particles &particles);

/** Advance existing particles, then emit new ones. */
void step(const Liquid &liquid, const Settings &settings, float delta_time, Particles &particles);

}  // namespace blender::geometry::whitewater
