/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include <algorithm>

#include "BLI_math_vector.hh"
#include "BLI_rand.hh"
#include "BLI_vector.hh"

#include "GEO_whitewater.hh"

#include "testing/testing.h"

namespace blender::geometry::whitewater::tests {

/* Lattice spacing, and the paper's reference influence radius of two spacings. */
static constexpr float spacing = 0.1f;
static constexpr float h = 2.0f * spacing;

/** Points on a regular lattice with `counts` points along each axis, starting at `origin`. */
static Vector<float3> lattice(const int3 counts, const float3 origin = float3(0.0f))
{
  Vector<float3> points;
  for (const int z : IndexRange(counts.z)) {
    for (const int y : IndexRange(counts.y)) {
      for (const int x : IndexRange(counts.x)) {
        points.append(origin + float3(x, y, z) * spacing);
      }
    }
  }
  return points;
}

/**
 * Settings that compute every potential: the particles in these tests move at 1 m/s, below the
 * default energy threshold, which would skip their trapped air and wave crest.
 */
static Settings all_potentials()
{
  Settings settings;
  settings.energy_range = float2(0.0f, 1.0f);
  return settings;
}

static int find_closest(const Span<float3> points, const float3 &position)
{
  int closest = 0;
  for (const int i : points.index_range()) {
    if (math::distance(points[i], position) < math::distance(points[closest], position)) {
      closest = i;
    }
  }
  return closest;
}

TEST(whitewater, PointGridMatchesBruteForce)
{
  /* Random points plus a lattice, so that some points lie exactly on the upper bound and on cell
   * borders. Queries come from inside, outside and far away from the points. */
  RandomNumberGenerator rng(3);
  Vector<float3> points = lattice(int3(5), float3(-0.2f));
  for ([[maybe_unused]] const int i : IndexRange(500)) {
    points.append(float3(rng.get_float(), rng.get_float(), rng.get_float()) * 0.6f - 0.2f);
  }
  points.append(float3(5.0f, 0.0f, 0.0f));
  const float radius = 0.1f;
  const PointGrid grid(points, radius);

  Vector<float3> queries = points;
  for ([[maybe_unused]] const int i : IndexRange(500)) {
    queries.append(float3(rng.get_float(), rng.get_float(), rng.get_float()) * 1.2f - 0.5f);
  }
  queries.append(float3(-10.0f));
  queries.append(float3(4.95f, 0.0f, 0.0f));
  for (const float3 &query : queries) {
    Vector<int> expected;
    for (const int i : points.index_range()) {
      if (math::distance_squared(query, points[i]) <= radius * radius) {
        expected.append(i);
      }
    }
    Vector<int> found;
    grid.foreach_in_radius(
        query, radius, [&](const int i, float /*distance_sq*/) { found.append(i); });
    std::sort(found.begin(), found.end());
    EXPECT_EQ(found, expected);
    EXPECT_EQ(grid.count_in_radius(query, radius), expected.size());
  }
}

TEST(whitewater, ClampPotential)
{
  /* Eq. 1 maps [tau_min, tau_max] linearly to [0, 1] and clamps outside of it. */
  const float2 range(5.0f, 20.0f);
  EXPECT_FLOAT_EQ(clamp_potential(2.0f, range), 0.0f);
  EXPECT_FLOAT_EQ(clamp_potential(5.0f, range), 0.0f);
  EXPECT_FLOAT_EQ(clamp_potential(12.5f, range), 0.5f);
  EXPECT_FLOAT_EQ(clamp_potential(20.0f, range), 1.0f);
  EXPECT_FLOAT_EQ(clamp_potential(30.0f, range), 1.0f);
  /* An empty range is a step, rather than a division by zero. */
  EXPECT_FLOAT_EQ(clamp_potential(4.0f, float2(5.0f)), 0.0f);
  EXPECT_FLOAT_EQ(clamp_potential(6.0f, float2(5.0f)), 1.0f);
}

TEST(whitewater, Kernel)
{
  /* Eq. 3. */
  EXPECT_FLOAT_EQ(kernel(0.0f, h), 1.0f);
  EXPECT_FLOAT_EQ(kernel(0.5f * h, h), 0.5f);
  EXPECT_FLOAT_EQ(kernel(h, h), 0.0f);
  EXPECT_FLOAT_EQ(kernel(2.0f * h, h), 0.0f);
}

TEST(whitewater, TrappedAir)
{
  /* Two particles at half the influence radius, so `W = 0.5`. With one neighbor each, the sums
   * are scaled by 33.5 to the paper's reference neighborhood. */
  const Vector<float3> positions = {float3(0.0f), float3(0.5f * h, 0.0f, 0.0f)};
  const float w = 0.5f;
  const float scale = 33.5f;
  auto trapped_air = [&](const float3 &v0, const float3 &v1) {
    const Vector<float3> velocities = {v0, v1};
    const Fluid fluid(positions, velocities, h);
    return compute_potentials(fluid, all_potentials())[0].trapped_air;
  };
  /* Eq. 2: `|v_ij| * (1 - v_ij . x_ij) * W` with |v_ij| = 2. Moving towards each other the
   * direction term is two, sideways one, and moving apart zero. */
  const float3 x(1.0f, 0.0f, 0.0f);
  const float3 y(0.0f, 1.0f, 0.0f);
  EXPECT_NEAR(trapped_air(x, -x), 2.0f * 2.0f * w * scale, 1e-4f);
  EXPECT_NEAR(trapped_air(y, -y), 2.0f * 1.0f * w * scale, 1e-4f);
  EXPECT_NEAR(trapped_air(-x, x), 0.0f, 1e-4f);
  /* Moving together is not a velocity difference. */
  EXPECT_NEAR(trapped_air(x, x), 0.0f, 1e-4f);
}

TEST(whitewater, SkipsPotentialsWithoutEnergy)
{
  /* Approaching particles have trapped air, but below the energy threshold it isn't computed,
   * because nothing would be emitted anyway (Eq. 8). */
  const Vector<float3> positions = {float3(0.0f), float3(0.5f * h, 0.0f, 0.0f)};
  const Vector<float3> velocities = {float3(1.0f, 0.0f, 0.0f), float3(-1.0f, 0.0f, 0.0f)};
  const Fluid fluid(positions, velocities, h);
  Settings settings;
  settings.energy_range = float2(1.0f, 5.0f);
  const Potentials skipped = compute_potentials(fluid, settings)[0];
  EXPECT_FLOAT_EQ(skipped.trapped_air, 0.0f);
  EXPECT_FLOAT_EQ(skipped.kinetic_energy, 0.5f);
  EXPECT_FLOAT_EQ(emission_count(skipped, settings, 1.0f), 0.0f);
  EXPECT_GT(compute_potentials(fluid, all_potentials())[0].trapped_air, 0.0f);
}

TEST(whitewater, KineticEnergy)
{
  const Vector<float3> positions = {float3(0.0f)};
  const Vector<float3> velocities = {float3(3.0f, 4.0f, 0.0f)};
  const Fluid fluid(positions, velocities, h);
  EXPECT_FLOAT_EQ(compute_potentials(fluid, all_potentials())[0].kinetic_energy, 12.5f);
}

TEST(whitewater, FullNeighborCount)
{
  /* Inside a simple cubic lattice, 32 neighbors are within two spacings. */
  const Vector<float3> positions = lattice(int3(16));
  const Vector<float3> velocities(positions.size(), float3(0.0f));
  const Fluid fluid(positions, velocities, h * 1.0001f);
  EXPECT_FLOAT_EQ(fluid.full_neighbor_count(), 32.0f);
}

TEST(whitewater, WaveCrestOnlyAtConvexSurfaceMovingOutwards)
{
  /* A ball whose particles all move outwards: a wave crest everywhere on its surface. */
  Vector<float3> ball;
  for (const float3 &p : lattice(int3(11), float3(-5.0f * spacing))) {
    if (math::length(p) <= 5.0f * spacing) {
      ball.append(p);
    }
  }
  Vector<float3> outwards;
  for (const float3 &p : ball) {
    outwards.append(math::normalize(p));
  }
  const Fluid ball_fluid(ball, outwards, 1.0001f * h);
  const int ball_top = find_closest(ball, float3(0.0f, 0.0f, 5.0f * spacing));
  EXPECT_GT(compute_potentials(ball_fluid, all_potentials())[ball_top].wave_crest, 0.01f);

  /* The same ball moving inwards is not a wave crest (Eq. 7). */
  Vector<float3> inwards;
  for (const float3 &v : outwards) {
    inwards.append(-v);
  }
  const Fluid inwards_fluid(ball, inwards, 1.0001f * h);
  EXPECT_FLOAT_EQ(compute_potentials(inwards_fluid, all_potentials())[ball_top].wave_crest, 0.0f);

  /* A larger radius for the flat and concave cases, so that the dent below has neighbors on its
   * walls, above the tangent plane, for the convexity test to reject. */
  const float radius = 3.0001f * spacing;

  /* A flat surface moving upwards has no curvature. */
  const float top = 9.0f * spacing;
  const Vector<float3> slab = lattice(int3(15, 15, 10));
  const Vector<float3> up(slab.size(), float3(0.0f, 0.0f, 1.0f));
  const Fluid slab_fluid(slab, up, radius);
  const int slab_top = find_closest(slab, float3(7.0f * spacing, 7.0f * spacing, top));
  EXPECT_NEAR(compute_potentials(slab_fluid, all_potentials())[slab_top].wave_crest, 0.0f, 1e-4f);

  /* A spherical dent in the slab is concave: the neighbors on its walls are above the tangent
   * plane at its bottom, so they don't count (Eq. 6), although their normals differ. */
  Vector<float3> dented;
  const float3 dent_center(7.0f * spacing, 7.0f * spacing, top + 3.5f * spacing);
  const float dent_radius = 5.0f * spacing;
  for (const float3 &p : slab) {
    if (math::distance(p, dent_center) > dent_radius) {
      dented.append(p);
    }
  }
  const Vector<float3> dented_up(dented.size(), float3(0.0f, 0.0f, 1.0f));
  const Fluid dented_fluid(dented, dented_up, radius);
  const int dent_bottom = find_closest(dented, dent_center - float3(0.0f, 0.0f, dent_radius));
  EXPECT_NEAR(
      compute_potentials(dented_fluid, all_potentials())[dent_bottom].wave_crest, 0.0f, 1e-4f);
}

TEST(whitewater, EmissionCount)
{
  Settings settings;
  settings.trapped_air_rate = 40.0f;
  settings.wave_crest_rate = 200.0f;
  Potentials potentials;
  potentials.can_emit = true;
  potentials.trapped_air = 12.5f;   /* Halfway: 0.5. */
  potentials.wave_crest = 8.0f;     /* Maximum: 1.0. */
  potentials.kinetic_energy = 5.0f; /* Maximum: 1.0. */
  /* Eq. 8: `I_k * (k_ta * I_ta + k_wc * I_wc) * dt`. */
  EXPECT_FLOAT_EQ(emission_count(potentials, settings, 0.1f), (40.0f * 0.5f + 200.0f) * 0.1f);

  /* Without kinetic energy, nothing is emitted. */
  potentials.kinetic_energy = 1.0f;
  EXPECT_FLOAT_EQ(emission_count(potentials, settings, 0.1f), 0.0f);

  potentials.kinetic_energy = 5.0f;
  potentials.can_emit = false;
  EXPECT_FLOAT_EQ(emission_count(potentials, settings, 0.1f), 0.0f);
}

TEST(whitewater, EmitInCylinderAlongVelocity)
{
  const Vector<float3> positions = lattice(int3(9));
  const float3 velocity(2.0f, 0.0f, 0.0f);
  const Vector<float3> velocities(positions.size(), velocity);
  const Fluid fluid(positions, velocities, h);
  const int center = find_closest(positions, float3(4.0f * spacing));

  Settings settings;
  settings.trapped_air_rate = 1000.0f;
  Array<Potentials> potentials(positions.size());
  potentials[center] = {/*trapped_air*/ 100.0f, 0.0f, /*kinetic_energy*/ 100.0f, true};
  const float dt = 0.04f;

  Particles particles;
  emit(fluid, potentials, settings, dt, particles);
  /* 1000 particles per second for 0.04 seconds, rounded either way. */
  EXPECT_GE(particles.size(), 40);
  EXPECT_LE(particles.size(), 41);

  /* The cylinder has the radius of a liquid particle, a quarter of the influence radius, and
   * extends along the velocity over one time step. */
  const float cylinder_radius = h / 4.0f;
  for (const int i : particles.positions.index_range()) {
    const float3 offset = particles.positions[i] - positions[center];
    EXPECT_GE(offset.x, 0.0f);
    EXPECT_LE(offset.x, dt * 2.0f + 1e-6f);
    EXPECT_LE(math::length(float2(offset.y, offset.z)), cylinder_radius + 1e-6f);
    /* The velocity is the liquid's, plus the radial offset. */
    const float3 extra_velocity = particles.velocities[i] - velocity;
    EXPECT_NEAR(extra_velocity.x, 0.0f, 1e-6f);
    EXPECT_NEAR(extra_velocity.y, offset.y, 1e-6f);
    EXPECT_NEAR(extra_velocity.z, offset.z, 1e-6f);
    EXPECT_GE(particles.lifetimes[i], settings.lifetime_range[0]);
    EXPECT_LE(particles.lifetimes[i], settings.lifetime_range[1]);
    /* Emitted inside the liquid, so they start as bubbles. */
    EXPECT_EQ(particles.types[i], ParticleType::Bubble);
  }
}

TEST(whitewater, RandomRoundingKeepsExpectedCount)
{
  /* Rounding to the nearest integer would never emit anything at 0.25 per step. */
  const Vector<float3> positions = lattice(int3(16));
  const Vector<float3> velocities(positions.size(), float3(1.0f, 0.0f, 0.0f));
  const Fluid fluid(positions, velocities, h);
  Settings settings;
  settings.trapped_air_rate = 0.25f;
  const Array<Potentials> potentials(positions.size(), {100.0f, 0.0f, 100.0f, true});
  Particles particles;
  emit(fluid, potentials, settings, 1.0f, particles);
  /* The expected count is 1024 with a standard deviation of 28. */
  EXPECT_NEAR(particles.size(), 1024, 140);
}

TEST(whitewater, EmitIsDeterministic)
{
  const Vector<float3> positions = lattice(int3(8));
  const Vector<float3> velocities(positions.size(), float3(1.0f, 0.0f, 0.0f));
  const Fluid fluid(positions, velocities, h);
  const Array<Potentials> potentials(positions.size(), {100.0f, 0.0f, 100.0f, true});
  Settings settings;
  settings.trapped_air_rate = 10.0f;
  Particles a;
  Particles b;
  emit(fluid, potentials, settings, 0.5f, a);
  emit(fluid, potentials, settings, 0.5f, b);
  EXPECT_EQ(a.positions, b.positions);
  EXPECT_EQ(a.velocities, b.velocities);

  settings.seed = 1;
  Particles c;
  emit(fluid, potentials, settings, 0.5f, c);
  EXPECT_NE(a.positions, c.positions);
}

TEST(whitewater, SprayIsBallistic)
{
  /* Far from any liquid, the particle follows a parabola exactly. */
  const Vector<float3> positions = {float3(100.0f)};
  const Vector<float3> velocities = {float3(0.0f)};
  const Fluid fluid(positions, velocities, h);
  Settings settings;
  const float3 x0(0.0f, 0.0f, 1.0f);
  const float3 v0(1.0f, 0.0f, 3.0f);
  Particles particles;
  particles.positions.append(x0);
  particles.velocities.append(v0);
  particles.lifetimes.append(1.0f);
  particles.types.append(ParticleType::Foam);

  const float dt = 1.0f / 24.0f;
  for ([[maybe_unused]] const int step : IndexRange(24)) {
    advect(fluid, settings, dt, particles);
  }
  const float t = 24 * dt;
  const float3 expected = x0 + v0 * t + 0.5f * settings.gravity * t * t;
  EXPECT_EQ(particles.types[0], ParticleType::Spray);
  EXPECT_NEAR(math::distance(particles.positions[0], expected), 0.0f, 1e-4f);
  EXPECT_NEAR(math::distance(particles.velocities[0], v0 + settings.gravity * t), 0.0f, 1e-4f);
  /* Spray does not age (Section 3.2, "Dissolution"). */
  EXPECT_FLOAT_EQ(particles.lifetimes[0], 1.0f);
}

TEST(whitewater, FoamIsCarriedAndDissolves)
{
  /* A particle on the surface of a liquid that moves uniformly. */
  const Vector<float3> positions = lattice(int3(15, 15, 6));
  const float3 liquid_velocity(0.5f, 0.0f, 0.0f);
  const Vector<float3> velocities(positions.size(), liquid_velocity);
  /* Slightly larger than two spacings, so that the full neighbor count is exactly 32. */
  const Fluid fluid(positions, velocities, 1.0001f * h);
  const float3 x0 = float3(7.0f, 7.0f, 5.5f) * spacing;
  Particles particles;
  particles.positions.append(x0);
  particles.velocities.append(float3(0.0f, 0.0f, 3.0f));
  particles.lifetimes.append(0.1f);
  particles.types.append(ParticleType::Spray);

  const float dt = 0.04f;
  advect(fluid, Settings(), dt, particles);
  ASSERT_EQ(particles.size(), 1);
  EXPECT_EQ(particles.types[0], ParticleType::Foam);
  EXPECT_NEAR(math::distance(particles.positions[0], x0 + liquid_velocity * dt), 0.0f, 1e-6f);
  EXPECT_NEAR(math::distance(particles.velocities[0], liquid_velocity), 0.0f, 1e-6f);
  EXPECT_FLOAT_EQ(particles.lifetimes[0], 0.1f - dt);

  /* The second step leaves 0.02 seconds of lifetime, the third removes the particle. */
  advect(fluid, Settings(), dt, particles);
  ASSERT_EQ(particles.size(), 1);
  EXPECT_EQ(particles.types[0], ParticleType::Foam);
  advect(fluid, Settings(), dt, particles);
  EXPECT_EQ(particles.size(), 0);
}

TEST(whitewater, BubbleRisesWithBuoyancyAndDrag)
{
  /* A particle deep inside still liquid. */
  const Vector<float3> positions = lattice(int3(11));
  const Vector<float3> velocities(positions.size(), float3(0.0f));
  const Fluid fluid(positions, velocities, h);
  Settings settings;
  settings.buoyancy = 2.0f;
  settings.drag = 0.8f;
  const float3 x0(5.0f * spacing);
  const float3 v0(1.0f, 0.0f, 0.0f);
  Particles particles;
  particles.positions.append(x0);
  particles.velocities.append(v0);
  particles.lifetimes.append(1.0f);
  particles.types.append(ParticleType::Foam);

  /* The exact solution of `dv/dt = -k_b * g + rate * (v_liquid - v)` with `rate = k_d / 0.02`,
   * which approaches the paper's terminal velocity `v_liquid - k_b * g * 0.02 / k_d`. */
  const float dt = 0.04f;
  advect(fluid, settings, dt, particles);
  const float rate = 0.8f / 0.02f;
  const float3 terminal = -2.0f * settings.gravity / rate;
  const float decay = std::exp(-rate * dt);
  const float3 expected_velocity = terminal + (v0 - terminal) * decay;
  const float3 expected_position = x0 + terminal * dt + (v0 - terminal) * (1.0f - decay) / rate;
  EXPECT_EQ(particles.types[0], ParticleType::Bubble);
  EXPECT_NEAR(math::distance(particles.velocities[0], expected_velocity), 0.0f, 1e-5f);
  EXPECT_NEAR(math::distance(particles.positions[0], expected_position), 0.0f, 1e-6f);
  /* Rising at about 0.49 m/s, the paper's terminal velocity at its 50 steps per second. */
  for ([[maybe_unused]] const int step : IndexRange(10)) {
    particles.positions[0] = x0;
    advect(fluid, settings, dt, particles);
  }
  EXPECT_NEAR(particles.velocities[0].z, 2.0f * 9.81f * 0.02f / 0.8f, 1e-4f);
  /* Bubbles don't age either. */
  EXPECT_FLOAT_EQ(particles.lifetimes[0], 1.0f);
}

TEST(whitewater, BubbleMotionDoesNotDependOnStepCount)
{
  /* One large step and many small ones end at the same place in still liquid. */
  const Vector<float3> positions = lattice(int3(11));
  const Vector<float3> velocities(positions.size(), float3(0.0f));
  const Fluid fluid(positions, velocities, h);
  auto run = [&](const int steps) {
    Particles particles;
    particles.positions.append(float3(5.0f * spacing));
    particles.velocities.append(float3(1.0f, 0.0f, -0.5f));
    particles.lifetimes.append(1.0f);
    particles.types.append(ParticleType::Bubble);
    for ([[maybe_unused]] const int step : IndexRange(steps)) {
      advect(fluid, Settings(), 0.04f / steps, particles);
    }
    return particles;
  };
  const Particles one = run(1);
  const Particles eight = run(8);
  EXPECT_NEAR(math::distance(one.positions[0], eight.positions[0]), 0.0f, 1e-5f);
  EXPECT_NEAR(math::distance(one.velocities[0], eight.velocities[0]), 0.0f, 1e-4f);
}

}  // namespace blender::geometry::whitewater::tests
