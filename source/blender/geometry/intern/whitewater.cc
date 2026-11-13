/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup geo
 */

#include <algorithm>

#include "BLI_bounds.hh"
#include "BLI_math_base.hh"
#include "BLI_math_vector.hh"
#include "BLI_noise.hh"
#include "BLI_offset_indices.hh"
#include "BLI_rand.hh"
#include "BLI_task.hh"

#include "GEO_whitewater.hh"

namespace blender::geometry::whitewater {

/**
 * Neighbor counts from the paper. They hold for its reference neighborhood with an influence
 * radius of two particle spacings, which contains `4/3 * pi * 2^3 ~= 33.5` particles.
 */
static constexpr float reference_neighbors = 33.5f;
/** Diffuse particles with fewer liquid neighbors are spray, with more they are bubbles. */
static constexpr float spray_neighbors = 6.0f;
static constexpr float bubble_neighbors = 20.0f;
/**
 * Liquid particles with fewer neighbors don't emit, because their normal and curvature estimates
 * are too noisy. The paper gives no value; this is the one used by SPlisHSPlasH's implementation.
 */
static constexpr float min_emit_neighbors = 15.0f;
/**
 * Liquid particles with at most this many neighbors are at the surface and get a normal. A flat
 * surface has about half of a full neighborhood (69% on a regular lattice), a particle a third of
 * the influence radius deep about 75%.
 */
static constexpr float surface_neighbors = 25.0f;
/** The paper's time step: it simulates at 50 frames per second (Section 4). */
static constexpr float reference_time_step = 0.02f;
/** Particles moving within about 53 degrees of their normal can be at a wave crest (Eq. 7). */
static constexpr float wave_crest_min_cosine = 0.6f;

/** Scale a neighbor count of the paper's reference neighborhood to the given liquid. */
static float scale_count(const Fluid &fluid, const float reference_count)
{
  return reference_count / reference_neighbors * fluid.full_neighbor_count();
}

static ParticleType classify(const Fluid &fluid, const int neighbor_count)
{
  if (neighbor_count < scale_count(fluid, spray_neighbors)) {
    return ParticleType::Spray;
  }
  if (neighbor_count > scale_count(fluid, bubble_neighbors)) {
    return ParticleType::Bubble;
  }
  return ParticleType::Foam;
}

float clamp_potential(const float value, const float2 range)
{
  if (range[1] <= range[0]) {
    return value >= range[0] ? 1.0f : 0.0f;
  }
  return (std::min(value, range[1]) - std::min(value, range[0])) / (range[1] - range[0]);
}

PointGrid::PointGrid(const Span<float3> positions, const float radius)
{
  const std::optional<Bounds<float3>> bounds = bounds::min_max(positions);
  if (!bounds) {
    return;
  }
  /* Cells as large as the radius, unless that makes far more cells than points, for example
   * when a few splashes are far away from the rest. Larger cells stay correct, just slower. */
  const float3 extent = bounds->max - bounds->min;
  const double max_cells = std::max(double(positions.size()) * 4.0, 4096.0);
  float cell_size = radius > 0.0f ? radius : math::reduce_max(extent) + 1.0f;
  /* Count in double precision, which can't overflow for tiny cells. */
  const auto cells_for = [&](const float size) {
    const double3 resolution = math::floor(double3(extent) / double(size)) + 1.0;
    return resolution.x * resolution.y * resolution.z;
  };
  while (cells_for(cell_size) > max_cells) {
    cell_size *= 2.0f;
  }
  resolution_ = int3(math::floor(extent / cell_size)) + 1;
  origin_ = bounds->min;
  max_ = bounds->max;
  inv_cell_size_ = 1.0f / cell_size;

  /* Counting sort of the points by cell. It is stable, so the points of a cell stay in index
   * order and searches are deterministic. */
  Array<int> point_cells(positions.size());
  threading::parallel_for(positions.index_range(), 4096, [&](const IndexRange range) {
    for (const int i : range) {
      int3 cell;
      for (const int axis : IndexRange(3)) {
        cell[axis] = std::clamp(
            this->cell_coordinate(positions[i][axis], axis), 0, resolution_[axis] - 1);
      }
      point_cells[i] = (cell.z * resolution_.y + cell.y) * resolution_.x + cell.x;
    }
  });
  cell_offsets_.reinitialize(resolution_.x * resolution_.y * resolution_.z + 1);
  cell_offsets_.fill(0);
  for (const int cell : point_cells) {
    cell_offsets_[cell]++;
  }
  offset_indices::accumulate_counts_to_offsets(cell_offsets_);
  Array<int> next = cell_offsets_;
  sorted_indices_.reinitialize(positions.size());
  sorted_positions_.reinitialize(positions.size());
  for (const int i : positions.index_range()) {
    const int dst = next[point_cells[i]]++;
    sorted_indices_[dst] = i;
    sorted_positions_[dst] = positions[i];
  }
}

Fluid::Fluid(const Span<float3> positions,
             const Span<float3> velocities,
             const float search_radius)
    : positions_(positions),
      velocities_(velocities),
      radius_(search_radius),
      grid_(positions, search_radius)
{
  BLI_assert(positions.size() == velocities.size());
  if (positions.is_empty()) {
    full_neighbor_count_ = 1.0f;
    return;
  }
  /* One neighborhood search per particle gathers everything that #compute_potentials needs to
   * know about it before it can look at its neighbors' values. */
  neighbor_counts_.reinitialize(positions.size());
  neighbor_direction_sums_.reinitialize(positions.size());
  threading::parallel_for(positions.index_range(), 1024, [&](const IndexRange range) {
    for (const int i : range) {
      float3 direction_sum(0.0f);
      int count = 0;
      this->foreach_neighbor(
          positions[i], [&](const int j, const float3 &offset, const float distance, float /*w*/) {
            if (j != i) {
              direction_sum += distance > 0.0f ? offset / distance : float3(0.0f);
              count++;
            }
          });
      neighbor_counts_[i] = count;
      neighbor_direction_sums_[i] = direction_sum;
    }
  });
  /* Most particles of a liquid are inside it, but splashes and thin sheets can make up a large
   * share. A high percentile is robust against both those and locally compressed regions. */
  Array<int> counts = neighbor_counts_;
  const int64_t percentile_index = (counts.size() - 1) * 9 / 10;
  std::nth_element(counts.begin(), counts.begin() + percentile_index, counts.end());
  full_neighbor_count_ = std::max(float(counts[percentile_index]), 1.0f);
}

Array<Potentials> compute_potentials(const Fluid &fluid, const Settings &settings)
{
  const Span<float3> positions = fluid.positions();
  const Span<float3> velocities = fluid.velocities();
  const Span<int> neighbor_counts = fluid.neighbor_counts();
  const Span<float3> direction_sums = fluid.neighbor_direction_sums();
  const float surface_count = scale_count(fluid, surface_neighbors);
  const float emit_count = scale_count(fluid, min_emit_neighbors);
  /* Scale the sums to the paper's reference neighborhood, so that its thresholds keep their
   * meaning. This takes the place of the SPH particle volume in a normalized formulation. */
  const float sum_scale = reference_neighbors / fluid.full_neighbor_count();

  /* Only particles at the surface get a normal. */
  Array<float3> normals(positions.size());
  threading::parallel_for(positions.index_range(), 4096, [&](const IndexRange range) {
    for (const int i : range) {
      normals[i] = neighbor_counts[i] <= surface_count ? math::normalize(direction_sums[i]) :
                                                         float3(0.0f);
    }
  });

  Array<Potentials> potentials(positions.size());
  threading::parallel_for(positions.index_range(), 1024, [&](const IndexRange range) {
    for (const int i : range) {
      const float3 &normal = normals[i];
      const float3 &velocity = velocities[i];
      Potentials &result = potentials[i];
      result.kinetic_energy = 0.5f * math::length_squared(velocity);
      result.can_emit = neighbor_counts[i] >= emit_count;
      /* Without enough kinetic energy nothing is emitted (Eq. 8), so the other potentials don't
       * matter. This skips the most expensive part for calm liquid. */
      if (clamp_potential(result.kinetic_energy, settings.energy_range) == 0.0f) {
        continue;
      }
      const bool at_surface = !math::is_zero(normal);
      float velocity_difference = 0.0f;
      float curvature = 0.0f;
      fluid.foreach_neighbor(
          positions[i],
          [&](const int j, const float3 &offset, const float distance, const float w) {
            if (j == i) {
              return;
            }
            /* Eq. 2: Large for particles moving towards each other, zero when they separate.
             * Multiplied out, `|v_ij| * (1 - dot(v_ij / |v_ij|, x_ij / |x_ij|))` becomes
             * `|v_ij| - dot(v_ij, x_ij) / |x_ij|`, which needs no normalized velocity. */
            const float3 relative_velocity = velocity - velocities[j];
            const float approach = distance > 0.0f ?
                                       math::dot(relative_velocity, offset) / distance :
                                       0.0f;
            velocity_difference += (math::length(relative_velocity) - approach) * w;
            /* Eq. 4-6: The surface curvature, counting only neighbors below the tangent plane,
             * i.e. convex regions. `offset` is `x_ij`, so the paper's `x_ji . n_i < 0` becomes
             * `x_ij . n_i > 0`. Neighbors on the plane don't count, with a tolerance for rounding
             * errors in the normal. Both particles need a normal, so interior neighbors don't
             * count either. */
            const float3 &neighbor_normal = normals[j];
            if (at_surface && !math::is_zero(neighbor_normal) &&
                math::dot(offset, normal) > 1e-3f * distance)
            {
              curvature += (1.0f - math::dot(normal, neighbor_normal)) * w;
            }
          });

      result.trapped_air = velocity_difference * sum_scale;
      /* Eq. 7: Only particles moving outwards are at a wave crest, not at every convex edge. */
      const bool moving_outwards = math::dot(math::normalize(velocity), normal) >=
                                   wave_crest_min_cosine;
      result.wave_crest = moving_outwards ? curvature * sum_scale : 0.0f;
    }
  });
  return potentials;
}

float emission_count(const Potentials &potentials,
                     const Settings &settings,
                     const float delta_time)
{
  if (!potentials.can_emit) {
    return 0.0f;
  }
  const float trapped_air = clamp_potential(potentials.trapped_air, settings.trapped_air_range);
  const float wave_crest = clamp_potential(potentials.wave_crest, settings.wave_crest_range);
  const float energy = clamp_potential(potentials.kinetic_energy, settings.energy_range);
  return energy *
         (settings.trapped_air_rate * trapped_air + settings.wave_crest_rate * wave_crest) *
         delta_time;
}

void advect(const Fluid &fluid,
            const Settings &settings,
            const float delta_time,
            Particles &particles)
{
  const Span<float3> fluid_velocities = fluid.velocities();
  const float3 &gravity = settings.gravity;
  const float dt = delta_time;

  threading::parallel_for(particles.positions.index_range(), 512, [&](const IndexRange range) {
    for (const int i : range) {
      float3 &position = particles.positions[i];
      float3 &velocity = particles.velocities[i];

      /* The averaged liquid velocity, using the kernel as normalized weights. */
      int neighbor_count = 0;
      float3 velocity_sum(0.0f);
      float weight_sum = 0.0f;
      fluid.foreach_neighbor(
          position,
          [&](const int j, const float3 & /*offset*/, float /*distance*/, const float w) {
            neighbor_count++;
            velocity_sum += fluid_velocities[j] * w;
            weight_sum += w;
          });
      const float3 fluid_velocity = weight_sum > 0.0f ? velocity_sum / weight_sum : velocity;

      const ParticleType type = classify(fluid, neighbor_count);
      particles.types[i] = type;
      switch (type) {
        case ParticleType::Spray:
          /* Ballistic motion. This is exact for constant gravity, unlike the paper's Euler-Cromer
           * step, which overshoots by `g * dt * t / 2`: 20 cm after one second at 24 fps. */
          position += velocity * dt + 0.5f * gravity * dt * dt;
          velocity += gravity * dt;
          break;
        case ParticleType::Foam:
          /* Carried by the liquid. The paper only moves the position; storing the liquid's
           * velocity as well gives correct motion blur and a sensible start if it turns to spray.
           */
          position += fluid_velocity * dt;
          velocity = fluid_velocity;
          particles.lifetimes[i] -= dt;
          break;
        case ParticleType::Bubble: {
          /* Buoyancy against gravity and drag towards the liquid velocity:
           * `dv/dt = -k_b * g + rate * (v_liquid - v)`. The paper applies the drag factor `k_d`
           * once per time step, which makes the rise speed proportional to the step size. Instead,
           * the drag is a rate that matches the paper at its 50 steps per second, and the equation
           * is solved exactly, so the result is the same for any number of steps. */
          const float rate = settings.drag / reference_time_step;
          const float3 terminal_velocity = fluid_velocity - settings.buoyancy * gravity / rate;
          const float decay = std::exp(-rate * dt);
          position += terminal_velocity * dt +
                      (velocity - terminal_velocity) * (1.0f - decay) / rate;
          velocity = terminal_velocity + (velocity - terminal_velocity) * decay;
          break;
        }
      }
    }
  });

  /* Remove dissolved foam, keeping the order of the others. */
  int kept = 0;
  for (const int i : particles.positions.index_range()) {
    if (particles.lifetimes[i] > 0.0f) {
      particles.positions[kept] = particles.positions[i];
      particles.velocities[kept] = particles.velocities[i];
      particles.lifetimes[kept] = particles.lifetimes[i];
      particles.types[kept] = particles.types[i];
      kept++;
    }
  }
  particles.positions.resize(kept);
  particles.velocities.resize(kept);
  particles.lifetimes.resize(kept);
  particles.types.resize(kept);
}

/**
 * Random numbers for one liquid particle. Hashing its position makes them change in every step
 * without the caller having to pass in the frame.
 */
static RandomNumberGenerator particle_rng(const uint32_t seed, const int index, const float3 &p)
{
  return RandomNumberGenerator(noise::hash(seed, uint32_t(index), noise::hash_float(p)));
}

void emit(const Fluid &fluid,
          const Span<Potentials> potentials,
          const Settings &settings,
          const float delta_time,
          Particles &particles)
{
  const Span<float3> positions = fluid.positions();
  const Span<float3> velocities = fluid.velocities();

  /* Count the particles to emit, rounding randomly so that the expected count is exact. */
  Array<int> offset_data(positions.size() + 1);
  threading::parallel_for(positions.index_range(), 2048, [&](const IndexRange range) {
    for (const int i : range) {
      RandomNumberGenerator rng = particle_rng(settings.seed, i, positions[i]);
      offset_data[i] = int(emission_count(potentials[i], settings, delta_time) + rng.get_float());
    }
  });
  const OffsetIndices<int> emitted = offset_indices::accumulate_counts_to_offsets(offset_data);

  const int old_size = particles.size();
  const int new_size = old_size + emitted.total_size();
  particles.positions.resize(new_size);
  particles.velocities.resize(new_size);
  particles.lifetimes.resize(new_size);
  particles.types.resize(new_size);

  /* The paper's cylinder has the radius of a liquid particle. The reference neighborhood's
   * influence radius is two spacings, or four particle radii. */
  const float cylinder_radius = fluid.search_radius() / 4.0f;
  const float2 &lifetime_range = settings.lifetime_range;

  threading::parallel_for(positions.index_range(), 512, [&](const IndexRange range) {
    for (const int i : range) {
      if (emitted[i].is_empty()) {
        continue;
      }
      RandomNumberGenerator rng = particle_rng(settings.seed, i, positions[i]);
      rng.get_float(); /* Used for the count above. */

      /* A frame perpendicular to the liquid particle's velocity. */
      const float3 &velocity = velocities[i];
      const float speed = math::length(velocity);
      const float3 axis = speed > 0.0f ? velocity / speed : float3(0.0f, 0.0f, 1.0f);
      const float3 e1 = math::normalize(math::orthogonal(axis));
      const float3 e2 = math::cross(axis, e1);
      /* Larger potentials make longer lived foam, as larger foam clusters are more stable. */
      const float energy = clamp_potential(potentials[i].kinetic_energy, settings.energy_range);

      for (const int index : emitted[i]) {
        const int dst = old_size + index;
        const float r = cylinder_radius * std::sqrt(rng.get_float());
        const float theta = 2.0f * float(M_PI) * rng.get_float();
        const float h = rng.get_float() * delta_time * speed;
        const float3 radial = r * std::cos(theta) * e1 + r * std::sin(theta) * e2;
        particles.positions[dst] = positions[i] + radial + h * axis;
        /* The paper uses the radial offset as extra velocity to spread splashes. */
        particles.velocities[dst] = velocity + radial;
        particles.lifetimes[dst] = math::interpolate(
            lifetime_range[0], lifetime_range[1], energy * rng.get_float());
        particles.types[dst] = classify(fluid, fluid.count_neighbors(particles.positions[dst]));
      }
    }
  });
}

void step(const Fluid &fluid,
          const Settings &settings,
          const float delta_time,
          Particles &particles)
{
  const Array<Potentials> potentials = compute_potentials(fluid, settings);
  advect(fluid, settings, delta_time, particles);
  emit(fluid, potentials, settings, delta_time, particles);
}

}  // namespace blender::geometry::whitewater
