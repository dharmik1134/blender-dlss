/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#pragma once

#include "eevee_stratified_reservoir_lib.bsl.hh"
#include "gpu_shader_test_lib.bsl.hh"

[[compute, local_size(1)]]
void eevee_test_stratified_reservoir_main(
    [[resource_table]] [[maybe_unused]] const ShaderTestOutput &srt)
{
  TEST(eevee_stratified_reservoir, InvalidWeights)
  {
    eevee::StratifiedReservoir reservoir = eevee::StratifiedReservoir::create(0u);
    reservoir.add(0u, 0.0f);
    reservoir.add(1u, -1.0f);
    reservoir.add(2u, uintBitsToFloat(0x7FC00000u)); /* NaN. */
    reservoir.add(3u, uintBitsToFloat(0x7F800000u)); /* Infinity. */
    reservoir.add(4u, uintBitsToFloat(1u));          /* Smallest denormal. */
    EXPECT_EQ(reservoir.count, 0u);
    EXPECT_EQ(reservoir.inv_chance(0), 0.0f);

    reservoir.add(5u, FLT_MIN);
    reservoir.add(6u, 1e30f);
    EXPECT_EQ(reservoir.count, 2u);
    EXPECT_EQ(uint2(reservoir.slots.chosen_id[0], reservoir.slots.chosen_id[1]), uint2(5u, 6u));
    EXPECT_EQ(float2(reservoir.inv_chance(0), reservoir.inv_chance(1)), float2(1.0f));
  }

  TEST(eevee_stratified_reservoir, FewCandidates)
  {
    eevee::StratifiedReservoir reservoir = eevee::StratifiedReservoir::create(1u);
    reservoir.add(10u, 0.5f);
    reservoir.add(11u, 4.0f);
    reservoir.add(12u, 0.001f);
    EXPECT_EQ(uint3(reservoir.slots.chosen_id[0],
                    reservoir.slots.chosen_id[1],
                    reservoir.slots.chosen_id[2]),
              uint3(10u, 11u, 12u));
    EXPECT_EQ(float3(reservoir.inv_chance(0), reservoir.inv_chance(1), reservoir.inv_chance(2)),
              float3(1.0f));
    EXPECT_EQ(float4(reservoir.inv_chance(3),
                     reservoir.inv_chance(4),
                     reservoir.inv_chance(5),
                     reservoir.inv_chance(6)),
              float4(0.0f));
    EXPECT_EQ(reservoir.inv_chance(7), 0.0f);
  }

  TEST(eevee_stratified_reservoir, Dealing)
  {
    uint dealt_twice = 0u;
    uint first_batch_same_index = 0xFFu;
    uint one_per_batch = 0xFFu;
    uint chosen_from_slot = 0xFFu;
    for (uint seed = 0u; seed < 16u; seed++) {
      eevee::StratifiedReservoir reservoir = eevee::StratifiedReservoir::create(seed);
      for (int i = 0; i < 3 * LIGHT_SAMPLE_COUNT; i++) {
        reservoir.add(uint(i), float(1u << uint(i)));
      }
      uint dealt = 0u;
      for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
        /* Bit `n` of `mask` is set if candidate `n` was dealt to slot `i`. */
        uint mask = uint(reservoir.slots.total_weight[i]);
        dealt_twice |= dealt & mask;
        dealt |= mask;
        if ((mask & 0xFFu) != (1u << uint(i))) {
          first_batch_same_index &= ~(1u << uint(i));
        }
        if (bitCount((mask >> 8u) & 0xFFu) != 1 || bitCount((mask >> 16u) & 0xFFu) != 1) {
          one_per_batch &= ~(1u << uint(i));
        }
        if (((mask >> reservoir.slots.chosen_id[i]) & 1u) == 0u) {
          chosen_from_slot &= ~(1u << uint(i));
        }
      }
    }
    EXPECT_EQ(dealt_twice, 0u);
    EXPECT_EQ(first_batch_same_index, 0xFFu);
    EXPECT_EQ(one_per_batch, 0xFFu);
    EXPECT_EQ(chosen_from_slot, 0xFFu);
  }

  TEST(eevee_stratified_reservoir, SlotOffset)
  {
    /* The 9th candidate should go to each slot with the same probability. */
    constexpr int seed_count = 16384;
    float slot_frequency[LIGHT_SAMPLE_COUNT];
    for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
      slot_frequency[i] = 0.0f;
    }
    for (int seed = 0; seed < seed_count; seed++) {
      eevee::StratifiedReservoir reservoir = eevee::StratifiedReservoir::create(uint(seed));
      for (int i = 0; i < LIGHT_SAMPLE_COUNT + 1; i++) {
        reservoir.add(uint(i), 1.0f);
      }
      for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
        if (reservoir.slots.total_weight[i] == 2.0f) {
          slot_frequency[i] += 1.0f / float(seed_count);
        }
      }
    }
    float max_error = 0.0f;
    for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
      max_error = max(max_error, abs(slot_frequency[i] - 1.0f / float(LIGHT_SAMPLE_COUNT)));
    }
    EXPECT_NEAR(max_error, 0.0f, 0.015f);
  }

  TEST(eevee_stratified_reservoir, Unbiased)
  {
    /* The inverse chance of each candidate should average to 1 over all seeds. */
    constexpr int candidate_count = 20;
    constexpr int seed_count = 16384;
    float average[candidate_count];
    for (int i = 0; i < candidate_count; i++) {
      average[i] = 0.0f;
    }
    for (int seed = 0; seed < seed_count; seed++) {
      eevee::StratifiedReservoir reservoir = eevee::StratifiedReservoir::create(uint(seed));
      for (int i = 0; i < candidate_count; i++) {
        reservoir.add(uint(i), 1.0f + float((i * 7) % 10));
      }
      for (int i = 0; i < LIGHT_SAMPLE_COUNT; i++) {
        average[reservoir.slots.chosen_id[i]] += reservoir.inv_chance(i) / float(seed_count);
      }
    }
    float max_error = 0.0f;
    for (int i = 0; i < candidate_count; i++) {
      max_error = max(max_error, abs(average[i] - 1.0f));
    }
    EXPECT_NEAR(max_error, 0.0f, 0.1f);
  }
}

PipelineCompute eevee_test_stratified_reservoir(eevee_test_stratified_reservoir_main);
