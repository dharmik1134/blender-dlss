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
 * the GPU material. Each buffer stores 32-bit components, either integers or float bit patterns.
 * Vectors and colors use consecutive components. The generated #nodetree_field selects the
 * `geometry_field_input_*` loader matching the type of each buffer.
 */
struct Inputs {
  /** Number of attribute buffers, only these are declared. */
  [[compilation_constant]] const int input_len;

  [[storage(1, read), condition(input_len > 0)]] const int (&input_0)[];
  [[storage(2, read), condition(input_len > 1)]] const int (&input_1)[];
  [[storage(3, read), condition(input_len > 2)]] const int (&input_2)[];
  [[storage(4, read), condition(input_len > 3)]] const int (&input_3)[];
  [[storage(5, read), condition(input_len > 4)]] const int (&input_4)[];
  [[storage(6, read), condition(input_len > 5)]] const int (&input_5)[];
  [[storage(7, read), condition(input_len > 6)]] const int (&input_6)[];
  [[storage(8, read), condition(input_len > 7)]] const int (&input_7)[];
  [[storage(9, read), condition(input_len > 8)]] const int (&input_8)[];
  [[storage(10, read), condition(input_len > 9)]] const int (&input_9)[];
  [[storage(11, read), condition(input_len > 10)]] const int (&input_10)[];
  [[storage(12, read), condition(input_len > 11)]] const int (&input_11)[];
  [[storage(13, read), condition(input_len > 12)]] const int (&input_12)[];
  [[storage(14, read), condition(input_len > 13)]] const int (&input_13)[];
  [[storage(15, read), condition(input_len > 14)]] const int (&input_14)[];

  /** Value \a i of the buffer of the input at \a input_index, as it is stored. */
  int load(const int input_index, const uint i) const
  {
    switch (input_index) {
      case 0:
        if (input_len > 0) [[static_branch]] {
          return input_0[i];
        }
        break;
      case 1:
        if (input_len > 1) [[static_branch]] {
          return input_1[i];
        }
        break;
      case 2:
        if (input_len > 2) [[static_branch]] {
          return input_2[i];
        }
        break;
      case 3:
        if (input_len > 3) [[static_branch]] {
          return input_3[i];
        }
        break;
      case 4:
        if (input_len > 4) [[static_branch]] {
          return input_4[i];
        }
        break;
      case 5:
        if (input_len > 5) [[static_branch]] {
          return input_5[i];
        }
        break;
      case 6:
        if (input_len > 6) [[static_branch]] {
          return input_6[i];
        }
        break;
      case 7:
        if (input_len > 7) [[static_branch]] {
          return input_7[i];
        }
        break;
      case 8:
        if (input_len > 8) [[static_branch]] {
          return input_8[i];
        }
        break;
      case 9:
        if (input_len > 9) [[static_branch]] {
          return input_9[i];
        }
        break;
      case 10:
        if (input_len > 10) [[static_branch]] {
          return input_10[i];
        }
        break;
      case 11:
        if (input_len > 11) [[static_branch]] {
          return input_11[i];
        }
        break;
      case 12:
        if (input_len > 12) [[static_branch]] {
          return input_12[i];
        }
        break;
      case 13:
        if (input_len > 13) [[static_branch]] {
          return input_13[i];
        }
        break;
      case 14:
        if (input_len > 14) [[static_branch]] {
          return input_14[i];
        }
        break;
    }
    return 0;
  }

  /** Float value \a i of the input at \a input_index. Numeric type conversions are explicit
   * operations in the generated field code, so this only reinterprets float bit patterns. */
  float load_float(const int input_index, const uint i) const
  {
    return intBitsToFloat(this->load(input_index, i));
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
  return kg.inputs.load(input_index, index);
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
