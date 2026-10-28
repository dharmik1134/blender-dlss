/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Resources and node functions of the compute shader that evaluates a geometry nodes field, see
 * `gpu_shader_geometry_field_eval.bsl.hh`.
 *
 * The geometry nodes GPU field evaluator (`geometry_nodes_gpu_field.cc`) builds a GPU material
 * from the GPU functions of the nodes, generates #nodetree_field from it and sets the compilation
 * constants of the resource tables.
 */

#pragma once

#include "gpu_shader_compat.hh"

#include "gpu_shader_geometry_field_defines.hh"
#include "gpu_shader_geometry_field_nodetree_type.bsl.hh"

/**
 * The element the field is evaluated for and the result of the evaluation. The code generator
 * passes it as `sd` to node functions that take shading data (see #GPU_shading_data).
 */
struct ShadingData {
  /** Index of the element in the domain. */
  uint index;
  /** The evaluated value, set by the store node of the output type. */
  float value_float;
  float3 value_float3;
  float4 value_float4;
  int value_int;
};

namespace geometry_field {

/** Uniform buffer with the values of the uniforms of the GPU material, like constant inputs. */
struct NodeTreeRes {
  [[uniform(0 /*GPU_NODE_TREE_UBO_SLOT*/)]] const NodeTree &node_tree;
};

/**
 * Buffers with the values of the attributes the field reads, in the order of the attributes of
 * the GPU material. The type of each buffer is given by its compilation constant. The generated
 * #nodetree_field reads them with the `geometry_field_input_*` functions below.
 */
struct Inputs {
  [[compilation_constant]] const int input_0_type;
  [[compilation_constant]] const int input_1_type;
  [[compilation_constant]] const int input_2_type;
  [[compilation_constant]] const int input_3_type;
  [[compilation_constant]] const int input_4_type;
  [[compilation_constant]] const int input_5_type;
  [[compilation_constant]] const int input_6_type;
  [[compilation_constant]] const int input_7_type;
  [[compilation_constant]] const int input_8_type;
  [[compilation_constant]] const int input_9_type;
  [[compilation_constant]] const int input_10_type;
  [[compilation_constant]] const int input_11_type;
  [[compilation_constant]] const int input_12_type;
  [[compilation_constant]] const int input_13_type;
  [[compilation_constant]] const int input_14_type;

  [[storage(1, read),
    condition(input_0_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_0_float)[];
  [[storage(1, read),
    condition(input_0_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_0_int)[];
  [[storage(2, read),
    condition(input_1_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_1_float)[];
  [[storage(2, read),
    condition(input_1_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_1_int)[];
  [[storage(3, read),
    condition(input_2_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_2_float)[];
  [[storage(3, read),
    condition(input_2_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_2_int)[];
  [[storage(4, read),
    condition(input_3_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_3_float)[];
  [[storage(4, read),
    condition(input_3_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_3_int)[];
  [[storage(5, read),
    condition(input_4_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_4_float)[];
  [[storage(5, read),
    condition(input_4_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_4_int)[];
  [[storage(6, read),
    condition(input_5_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_5_float)[];
  [[storage(6, read),
    condition(input_5_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_5_int)[];
  [[storage(7, read),
    condition(input_6_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_6_float)[];
  [[storage(7, read),
    condition(input_6_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_6_int)[];
  [[storage(8, read),
    condition(input_7_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_7_float)[];
  [[storage(8, read),
    condition(input_7_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_7_int)[];
  [[storage(9, read),
    condition(input_8_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_8_float)[];
  [[storage(9, read),
    condition(input_8_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_8_int)[];
  [[storage(10, read),
    condition(input_9_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_9_float)[];
  [[storage(10, read),
    condition(input_9_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_9_int)[];
  [[storage(11, read),
    condition(input_10_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_10_float)[];
  [[storage(11, read),
    condition(input_10_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_10_int)[];
  [[storage(12, read),
    condition(input_11_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_11_float)[];
  [[storage(12, read),
    condition(input_11_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_11_int)[];
  [[storage(13, read),
    condition(input_12_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_12_float)[];
  [[storage(13, read),
    condition(input_12_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_12_int)[];
  [[storage(14, read),
    condition(input_13_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_13_float)[];
  [[storage(14, read),
    condition(input_13_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_13_int)[];
  [[storage(15, read),
    condition(input_14_type == GEOMETRY_FIELD_TYPE_FLOAT)]] const float (&input_14_float)[];
  [[storage(15, read),
    condition(input_14_type == GEOMETRY_FIELD_TYPE_INT)]] const int (&input_14_int)[];

  /** Value \a i of the float buffer of the input at \a input_index. */
  float load_float(const int input_index, const uint i) const
  {
    if (input_0_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 0) {
        return input_0_float[i];
      }
    }
    if (input_1_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 1) {
        return input_1_float[i];
      }
    }
    if (input_2_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 2) {
        return input_2_float[i];
      }
    }
    if (input_3_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 3) {
        return input_3_float[i];
      }
    }
    if (input_4_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 4) {
        return input_4_float[i];
      }
    }
    if (input_5_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 5) {
        return input_5_float[i];
      }
    }
    if (input_6_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 6) {
        return input_6_float[i];
      }
    }
    if (input_7_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 7) {
        return input_7_float[i];
      }
    }
    if (input_8_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 8) {
        return input_8_float[i];
      }
    }
    if (input_9_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 9) {
        return input_9_float[i];
      }
    }
    if (input_10_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 10) {
        return input_10_float[i];
      }
    }
    if (input_11_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 11) {
        return input_11_float[i];
      }
    }
    if (input_12_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 12) {
        return input_12_float[i];
      }
    }
    if (input_13_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 13) {
        return input_13_float[i];
      }
    }
    if (input_14_type == GEOMETRY_FIELD_TYPE_FLOAT) [[static_branch]] {
      if (input_index == 14) {
        return input_14_float[i];
      }
    }
    return 0.0f;
  }

  /** Value \a i of the int buffer of the input at \a input_index. */
  int load_int(const int input_index, const uint i) const
  {
    if (input_0_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 0) {
        return input_0_int[i];
      }
    }
    if (input_1_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 1) {
        return input_1_int[i];
      }
    }
    if (input_2_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 2) {
        return input_2_int[i];
      }
    }
    if (input_3_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 3) {
        return input_3_int[i];
      }
    }
    if (input_4_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 4) {
        return input_4_int[i];
      }
    }
    if (input_5_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 5) {
        return input_5_int[i];
      }
    }
    if (input_6_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 6) {
        return input_6_int[i];
      }
    }
    if (input_7_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 7) {
        return input_7_int[i];
      }
    }
    if (input_8_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 8) {
        return input_8_int[i];
      }
    }
    if (input_9_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 9) {
        return input_9_int[i];
      }
    }
    if (input_10_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 10) {
        return input_10_int[i];
      }
    }
    if (input_11_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 11) {
        return input_11_int[i];
      }
    }
    if (input_12_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 12) {
        return input_12_int[i];
      }
    }
    if (input_13_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 13) {
        return input_13_int[i];
      }
    }
    if (input_14_type == GEOMETRY_FIELD_TYPE_INT) [[static_branch]] {
      if (input_index == 14) {
        return input_14_int[i];
      }
    }
    return 0;
  }
};

/** Buffer the evaluated values are written to. */
struct Output {
  [[compilation_constant]] const int output_type;
  /** Number of floats of each value. */
  [[compilation_constant]] const int output_components;

  [[storage(0, write),
    condition(output_type == GEOMETRY_FIELD_TYPE_FLOAT)]] float (&output_float)[];
  [[storage(0, write), condition(output_type == GEOMETRY_FIELD_TYPE_INT)]] int (&output_int)[];
};

/** All resources of the field evaluation, passed explicitly to the generated #nodetree_field. */
struct KernelGlobals {
  [[resource_table]] NodeTreeRes nt;
  [[resource_table]] Inputs inputs;
  [[resource_table]] Output field_output;

  /** Number of elements in the domain. */
  [[push_constant]] const int element_count;
};

}  // namespace geometry_field

/* Functions that the generated #nodetree_field loads the attribute inputs with. The input index
 * is a constant in the generated code, so only one buffer access remains after compilation. */

float geometry_field_input_float(const geometry_field::KernelGlobals &kg,
                                 const int input_index,
                                 const uint index)
{
  return kg.inputs.load_float(input_index, index);
}

float3 geometry_field_input_float3(const geometry_field::KernelGlobals &kg,
                                   const int input_index,
                                   const uint index)
{
  return float3(kg.inputs.load_float(input_index, index * 3u + 0u),
                kg.inputs.load_float(input_index, index * 3u + 1u),
                kg.inputs.load_float(input_index, index * 3u + 2u));
}

float4 geometry_field_input_float4(const geometry_field::KernelGlobals &kg,
                                   const int input_index,
                                   const uint index)
{
  return float4(kg.inputs.load_float(input_index, index * 4u + 0u),
                kg.inputs.load_float(input_index, index * 4u + 1u),
                kg.inputs.load_float(input_index, index * 4u + 2u),
                kg.inputs.load_float(input_index, index * 4u + 3u));
}

int geometry_field_input_int(const geometry_field::KernelGlobals &kg,
                             const int input_index,
                             const uint index)
{
  return kg.inputs.load_int(input_index, index);
}

[[node]]
void node_geometry_field_index(const ShadingData &sd, int &index)
{
  index = int(sd.index);
}

/* The store functions set the result of the evaluation. Their output is the output of the GPU
 * material, so that the code generator only keeps the nodes that the result depends on. */

[[node]]
void node_geometry_field_store_float(float value, ShadingData &sd, float &out_value)
{
  sd.value_float = value;
  out_value = value;
}

[[node]]
void node_geometry_field_store_float3(float3 value, ShadingData &sd, float3 &out_value)
{
  sd.value_float3 = value;
  out_value = value;
}

[[node]]
void node_geometry_field_store_float4(float4 value, ShadingData &sd, float4 &out_value)
{
  sd.value_float4 = value;
  out_value = value;
}

[[node]]
void node_geometry_field_store_int(int value, ShadingData &sd, int &out_value)
{
  sd.value_int = value;
  out_value = value;
}
