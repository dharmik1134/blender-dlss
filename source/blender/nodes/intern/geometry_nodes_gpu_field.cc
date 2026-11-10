/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include <atomic>
#include <memory>
#include <sstream>

#include <xxhash.h>

#include "BLI_array.hh"
#include "BLI_color_types.hh"
#include "BLI_generic_array.hh"
#include "BLI_implicit_sharing.hh"
#include "BLI_listbase.hh"
#include "BLI_map.hh"
#include "BLI_math_base_c.hh"
#include "BLI_math_matrix_types.hh"
#include "BLI_mutex.hh"
#include "BLI_resource_scope.hh"
#include "BLI_task.hh"
#include "BLI_threads.hh"

#include "DNA_customdata_types.h"
#include "DNA_node_types.h"
#include "DNA_texture_types.h"

#include "BKE_anonymous_attribute_id.hh"
#include "BKE_attribute_storage.hh"
#include "BKE_curves.hh"
#include "BKE_deform.hh"
#include "BKE_geometry_fields.hh"
#include "BKE_geometry_set.hh"
#include "BKE_list.hh"
#include "BKE_mesh.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"
#include "BKE_pointcloud.hh"
#include "BKE_type_conversions.hh"

#include "FN_field_evaluation.hh"

#include "GPU_capabilities.hh"
#include "GPU_compute.hh"
#include "GPU_context.hh"
#include "GPU_material.hh"
#include "GPU_shader.hh"
#include "GPU_state.hh"
#include "GPU_storage_buffer.hh"
#include "GPU_thread_context.hh"
#include "GPU_uniform_buffer.hh"
#include "GPU_vertex_buffer.hh"

#include "gpu_shader_create_info.hh"
#include "gpu_shader_geometry_field_defines.hh"

#include "IMB_colormanagement.hh"

#include "CLG_log.h"

#include "NOD_geometry_nodes_gpu_field.hh"

#include "geometry_nodes_gpu_field_operation.hh"

namespace blender::nodes::gpu_field {

static CLG_LogRef LOG = {"nodes.gpu_field"};

static std::atomic<bool> gpu_evaluation_forced = false;

void set_forced(const bool forced)
{
  gpu_evaluation_forced = forced;
}

bool is_forced()
{
  return gpu_evaluation_forced;
}

NodeFieldOperation::NodeFieldOperation(const bNode &node,
                                       std::shared_ptr<const mf::MultiFunction> fn,
                                       Vector<fn::GField> inputs)
    : fn::FieldOperation(std::move(fn), std::move(inputs)), node_(node)
{
}

NodeFieldOperation::NodeFieldOperation(const bNode &node,
                                       const mf::MultiFunction &fn,
                                       Vector<fn::GField> inputs)
    : fn::FieldOperation(fn, std::move(inputs)), node_(node)
{
}

/* -------------------------------------------------------------------- */
/** \name Supported Types
 * \{ */

/** How values of a type are represented in the shader and in GPU buffers. */
struct GPUTypeInfo {
  GPUType gpu_type;
  /** The values are stored as this many 32-bit components in the buffers. */
  int components;
  bool is_int;
  /** Material library function that passes a value of this type through. */
  const char *set_function;
  /** Function of `gpu_shader_geometry_field_lib.bsl.hh` that stores the result. */
  const char *store_function;
  /** Function of `gpu_shader_geometry_field_lib.bsl.hh` that loads an input. */
  const char *load_function;
  const char *glsl_type;
  gpu::VertAttrType vert_attr_type;
};

static std::optional<GPUTypeInfo> get_gpu_type_info(const CPPType &type)
{
  if (type.is<float>()) {
    return GPUTypeInfo{GPU_FLOAT,
                       1,
                       false,
                       "set_value",
                       "node_geometry_field_store_float",
                       "geometry_field_input_float",
                       "float",
                       gpu::VertAttrType::SFLOAT_32};
  }
  if (type.is<float3>()) {
    return GPUTypeInfo{GPU_VEC3,
                       3,
                       false,
                       "set_rgb",
                       "node_geometry_field_store_float3",
                       "geometry_field_input_float3",
                       "float3",
                       gpu::VertAttrType::SFLOAT_32_32_32};
  }
  if (type.is<ColorGeometry4f>()) {
    return GPUTypeInfo{GPU_VEC4,
                       4,
                       false,
                       "set_rgba",
                       "node_geometry_field_store_float4",
                       "geometry_field_input_float4",
                       "float4",
                       gpu::VertAttrType::SFLOAT_32_32_32_32};
  }
  if (type.is<int>()) {
    return GPUTypeInfo{GPU_INT,
                       1,
                       true,
                       "set_int",
                       "node_geometry_field_store_int",
                       "geometry_field_input_int",
                       "int",
                       gpu::VertAttrType::SINT_32};
  }
  return std::nullopt;
}

/**
 * The GPU functions of shader nodes don't always behave like the multi-functions of geometry
 * nodes. Operations whose GPU function handles some finite inputs differently are evaluated on the
 * CPU: inverse square root and power with zero, logarithm with base one, arcsine and arccosine out
 * of their domain, the compare epsilon and scalar map range with equal bounds or negative steps.
 * Arctangent 2 with a negative zero and the hyperbolic tangent of large values give wrong results
 * with fast math.
 *
 * Results of the other operations differ by rounding, because shaders are compiled with fast math.
 * Rounding a quotient (modulo, wrap, snap, ping-pong and stepped map range) or testing a dot
 * product (refract, face forward) can change the result by a whole step at the boundaries, and
 * noise with many octaves amplifies the differences like any small change of its inputs. For
 * non-finite inputs the results can differ completely.
 */
static bool node_type_is_supported(const bNode &node)
{
  const StringRef idname = node.idname;
  if (ELEM(idname, "ShaderNodeCombineXYZ", "ShaderNodeSeparateXYZ", "ShaderNodeClamp")) {
    return true;
  }
  if (idname == "ShaderNodeMath") {
    return !ELEM(node.custom1,
                 NODE_MATH_POWER,
                 NODE_MATH_LOGARITHM,
                 NODE_MATH_INV_SQRT,
                 NODE_MATH_ARCSINE,
                 NODE_MATH_ARCCOSINE,
                 NODE_MATH_ARCTAN2,
                 NODE_MATH_TANH,
                 NODE_MATH_COMPARE);
  }
  if (idname == "ShaderNodeVectorMath") {
    return node.custom1 != NODE_VECTOR_MATH_POWER;
  }
  if (idname == "ShaderNodeMapRange") {
    const NodeMapRange &storage = *static_cast<const NodeMapRange *>(node.storage);
    return storage.data_type == CD_PROP_FLOAT3;
  }
  if (idname == "ShaderNodeTexNoise") {
    /* The texture mapping isn't used in geometry nodes, but the GPU function applies it. That
     * only gives the same result when it is the identity. */
    const TexMapping &mapping = static_cast<const NodeTexBase *>(node.storage)->tex_mapping;
    return float4x4(mapping.mat) == float4x4::identity() && mapping.type != TEXMAP_TYPE_NORMAL &&
           !(mapping.flag & (TEXMAP_CLIP_MIN | TEXMAP_CLIP_MAX));
  }
  return false;
}

/** Implicit conversions with GPU functions (from the compositor) that match the CPU conversion. */
struct ConversionInfo {
  const CPPType *from;
  const CPPType *to;
  const char *function;
};

static Span<ConversionInfo> get_supported_conversions()
{
  static const Array<ConversionInfo> conversions = {
      {&CPPType::get<float>(), &CPPType::get<float3>(), "float_to_float3"},
      {&CPPType::get<float>(), &CPPType::get<ColorGeometry4f>(), "float_to_color"},
      {&CPPType::get<int>(), &CPPType::get<float>(), "int_to_float"},
      {&CPPType::get<int>(), &CPPType::get<float3>(), "int_to_float3"},
      {&CPPType::get<int>(), &CPPType::get<ColorGeometry4f>(), "int_to_color"},
      {&CPPType::get<float3>(), &CPPType::get<float>(), "float3_to_float"},
      {&CPPType::get<float3>(), &CPPType::get<ColorGeometry4f>(), "float3_to_color"},
      {&CPPType::get<ColorGeometry4f>(), &CPPType::get<float3>(), "color_to_float3"},
      {&CPPType::get<ColorGeometry4f>(), &CPPType::get<float>(), "color_to_float"},
  };
  return conversions;
}

static const ConversionInfo *find_conversion(const fn::FieldOperation &operation)
{
  if (operation.inputs().size() != 1 || operation.multi_function().param_amount() != 2) {
    return nullptr;
  }
  const CPPType &from = operation.inputs()[0].cpp_type();
  const CPPType &to = operation.output_cpp_type(0);
  const bke::DataTypeConversions &conversions = bke::get_implicit_type_conversions();
  for (const ConversionInfo &info : get_supported_conversions()) {
    if (*info.from != from || *info.to != to) {
      continue;
    }
    if (conversions.get_conversion_multi_function(mf::DataType::ForSingle(from),
                                                  mf::DataType::ForSingle(to)) !=
        &operation.multi_function())
    {
      return nullptr;
    }
    return &info;
  }
  return nullptr;
}

static GPUType gpu_type_from_socket(const bNodeSocket &socket)
{
  switch (socket.type) {
    case SOCK_FLOAT:
      return GPU_FLOAT;
    case SOCK_INT:
      return GPU_INT;
    case SOCK_BOOLEAN:
      return GPU_BOOL;
    case SOCK_VECTOR:
      switch (socket.default_value_typed<bNodeSocketValueVector>()->dimensions) {
        case 2:
          return GPU_VEC2;
        case 3:
          return GPU_VEC3;
        case 4:
          return GPU_VEC4;
      }
      return GPU_NONE;
    case SOCK_RGBA:
      return GPU_VEC4;
    default:
      return GPU_NONE;
  }
}

static const char *set_function_for_gpu_type(const GPUType type)
{
  switch (type) {
    case GPU_FLOAT:
      return "set_value";
    case GPU_VEC2:
      /* From the compositor library. */
      return "set_float2";
    case GPU_VEC3:
      return "set_rgb";
    case GPU_VEC4:
      return "set_rgba";
    case GPU_INT:
      return "set_int";
    case GPU_BOOL:
      return "set_bool";
    default:
      return nullptr;
  }
}

/** The input sockets that correspond to the parameters of the multi-function of the node. */
static Vector<int> node_function_input_sockets(const bNode &node)
{
  Vector<int> indices;
  for (const bNodeSocket *socket : node.input_sockets()) {
    if (socket->is_available() && socket->typeinfo->geometry_nodes_default_value) {
      indices.append(socket->index());
    }
  }
  return indices;
}

static Vector<int> node_function_output_sockets(const bNode &node)
{
  Vector<int> indices;
  for (const bNodeSocket *socket : node.output_sockets()) {
    if (socket->is_available() && socket->typeinfo->geometry_nodes_default_value) {
      indices.append(socket->index());
    }
  }
  return indices;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Field Inputs
 * \{ */

static const bke::AttributeStorage *get_attribute_storage(const bke::GeometryComponent &component)
{
  switch (component.type()) {
    case bke::GeometryComponent::Type::Mesh:
      if (const Mesh *mesh = static_cast<const bke::MeshComponent &>(component).get()) {
        return &mesh->attribute_storage.wrap();
      }
      return nullptr;
    case bke::GeometryComponent::Type::PointCloud:
      if (const PointCloud *pointcloud =
              static_cast<const bke::PointCloudComponent &>(component).get())
      {
        return &pointcloud->attribute_storage.wrap();
      }
      return nullptr;
    case bke::GeometryComponent::Type::Curve:
      if (const Curves *curves = static_cast<const bke::CurveComponent &>(component).get()) {
        return &curves->geometry.attribute_storage.wrap();
      }
      return nullptr;
    default:
      return nullptr;
  }
}

/** Like the attribute accessors, find vertex groups before attributes with the same name. */
static bool has_vertex_group(const bke::GeometryComponent &component, const StringRef name)
{
  switch (component.type()) {
    case bke::GeometryComponent::Type::Mesh:
      if (const Mesh *mesh = static_cast<const bke::MeshComponent &>(component).get()) {
        return BKE_defgroup_name_index(&mesh->vertex_group_names, name) != -1;
      }
      return false;
    case bke::GeometryComponent::Type::Curve:
      if (const Curves *curves = static_cast<const bke::CurveComponent &>(component).get()) {
        return BKE_defgroup_name_index(&curves->geometry.vertex_group_names, name) != -1;
      }
      return false;
    default:
      return false;
  }
}

/**
 * Get the storage of an attribute that can be used for the input without interpolation or
 * conversion, either GPU storage or an array.
 */
static const bke::GList::DataVariant *find_plain_attribute(const bke::GeometryComponent &component,
                                                           const StringRef name,
                                                           const bke::AttrDomain domain,
                                                           const int domain_size,
                                                           const CPPType &type)
{
  const bke::AttributeStorage *storage = get_attribute_storage(component);
  if (!storage || has_vertex_group(component, name)) {
    return nullptr;
  }
  const bke::Attribute *attribute = storage->lookup(name);
  if (!attribute || attribute->domain() != domain || attribute->data().cpp_type() != type ||
      attribute->data().size() != domain_size)
  {
    return nullptr;
  }
  return &attribute->data().data();
}

/** An attribute input of the shader, which is loaded from a buffer. */
struct ShaderInput {
  /** Name of the GPU material attribute that represents the input. */
  std::string attribute_name;
  GPUTypeInfo type_info;
  /** The buffer of a GPU attribute, the owner keeps it alive. */
  const gpu::VertBuf *gpu_buffer = nullptr;
  ImplicitSharingPtr<bke::GList::GPUArrayOwner> gpu_buffer_owner;
  /** Values on the CPU, they are uploaded to the GPU. */
  GSpan cpu_values;
  /** Owns #cpu_values when they were evaluated for the input. */
  std::optional<GArray<>> evaluated_values;
  /**
   * Shares #cpu_values when they are the array of an attribute, so that a buffer uploaded before
   * can be reused, see #InputBufferCache.
   */
  const ImplicitSharingInfo *cpu_sharing_info = nullptr;
};

/**
 * Number of attribute inputs that a field shader can read on the GPU. The inputs and the output
 * are the only storage buffers of the shader, see #geometry_field::KernelGlobals. Negative when
 * there is no storage buffer for the output either.
 */
static int max_inputs_num()
{
  return std::min(GEOMETRY_FIELD_INPUT_LEN, GPU_max_compute_shader_storage_blocks() - 1);
}

/**
 * Check that the output and attribute input buffers of a field fit in storage buffers. The shader
 * also indexes them with 32-bit unsigned integers in 4-byte units.
 */
static bool buffers_fit(const int domain_size,
                        const CPPType &output_type,
                        const Set<const fn::FieldInput *> &attribute_inputs)
{
  const int64_t max_size = std::min<int64_t>(GPU_max_storage_buffer_size(), int64_t(4) << 32);
  int64_t type_size = output_type.size;
  for (const fn::FieldInput *input : attribute_inputs) {
    type_size = std::max<int64_t>(type_size, input->cpp_type().size);
  }
  return int64_t(domain_size) * type_size <= max_size;
}

/** \} */

/* -------------------------------------------------------------------- */
/** \name Shader Building
 * \{ */

/**
 * Builds the GPU material graph that evaluates a field, and generates the compute shader around
 * it. The structure is similar to the compositor's #ShaderOperation.
 */
class FieldShaderBuilder {
 private:
  const bke::GeometryComponent &component_;
  const bke::AttrDomain domain_;
  const int domain_size_;
  const fn::GField &field_;
  const GPUTypeInfo output_type_;

  GPUMaterial *material_ = nullptr;
  bool failed_ = false;

  /** GPU node stacks of the compiled operations. Their values are referenced by the graph. */
  struct OperationStacks {
    Array<GPUNodeStack> inputs;
    Array<GPUNodeStack> outputs;
    /** The link of every output of the multi-function. */
    Vector<GPUNodeLink *> output_links;
  };
  Map<const fn::FieldOperation *, std::unique_ptr<OperationStacks>> operations_;
  Map<const fn::FieldInput *, GPUNodeLink *> input_links_;
  Vector<std::unique_ptr<ShaderInput>> inputs_;
  float3 luminance_coefficients_;

 public:
  FieldShaderBuilder(const bke::GeometryComponent &component,
                     const bke::AttrDomain domain,
                     const int domain_size,
                     const fn::GField &field,
                     const GPUTypeInfo &output_type)
      : component_(component),
        domain_(domain),
        domain_size_(domain_size),
        field_(field),
        output_type_(output_type)
  {
    IMB_colormanagement_get_luminance_coefficients(luminance_coefficients_);
  }

  ~FieldShaderBuilder()
  {
    if (material_) {
      GPU_material_free_single(material_);
    }
  }

  /**
   * Check if the field can be evaluated on the GPU, without using the GPU, so that unsupported
   * fields don't cost anything.
   */
  static bool is_supported(const fn::GField &field,
                           Set<const void *> &checked,
                           Set<const fn::FieldInput *> &attribute_inputs)
  {
    const fn::GField &field_ref = field.deref_field_ref();
    if (!get_gpu_type_info(field_ref.cpp_type())) {
      CLOG_DEBUG(&LOG, "Unsupported type: %s", field_ref.cpp_type().name().c_str());
      return false;
    }
    if (field_ref.get_if_constant()) {
      return true;
    }
    if (const auto *input = std::get_if<fn::GField::Input>(&field_ref.variant())) {
      const fn::FieldInput &field_input = *input->node;
      if (dynamic_cast<const fn::IndexFieldInput *>(&field_input)) {
        return true;
      }
      if (dynamic_cast<const bke::AttributeFieldInput *>(&field_input)) {
        attribute_inputs.add(&field_input);
        if (attribute_inputs.size() > max_inputs_num()) {
          CLOG_DEBUG(&LOG, "Too many attribute inputs for the storage buffers of the GPU");
          return false;
        }
        return true;
      }
      CLOG_DEBUG(&LOG, "Unsupported field input: %s", field_input.debug_name().c_str());
      return false;
    }
    const auto *multi_fn = std::get_if<fn::GField::MultiFn>(&field_ref.variant());
    if (!multi_fn) {
      return false;
    }
    const fn::FieldOperation &operation = *multi_fn->node;
    if (!checked.add(&operation)) {
      return true;
    }
    if (const auto *node_operation = dynamic_cast<const NodeFieldOperation *>(&operation)) {
      const bNode &node = node_operation->node();
      if (!node.typeinfo->gpu_fn || !node_type_is_supported(node)) {
        CLOG_DEBUG(&LOG, "Unsupported node: %s", node.idname);
        return false;
      }
      const Vector<int> input_sockets = node_function_input_sockets(node);
      if (input_sockets.size() != operation.inputs().size()) {
        CLOG_DEBUG(&LOG, "Unexpected inputs of node: %s", node.idname);
        return false;
      }
      for (const int i : input_sockets.index_range()) {
        const std::optional<GPUTypeInfo> type_info = get_gpu_type_info(
            operation.inputs()[i].cpp_type());
        if (!type_info ||
            type_info->gpu_type != gpu_type_from_socket(node.input_socket(input_sockets[i])))
        {
          CLOG_DEBUG(&LOG,
                     "Unsupported input type of node %s: %s",
                     node.idname,
                     operation.inputs()[i].cpp_type().name().c_str());
          return false;
        }
      }
      if (node_function_output_sockets(node).size() !=
          operation.multi_function().param_amount() - operation.inputs().size())
      {
        CLOG_DEBUG(&LOG, "Unexpected outputs of node: %s", node.idname);
        return false;
      }
    }
    else if (!find_conversion(operation)) {
      CLOG_DEBUG(
          &LOG, "Unsupported function: %s", operation.multi_function().debug_name().c_str());
      return false;
    }
    for (const fn::GField &input : operation.inputs()) {
      if (!is_supported(input, checked, attribute_inputs)) {
        return false;
      }
    }
    return true;
  }

  /** Create the GPU material, which compiles the shader or finds it in the shader cache. */
  bool build()
  {
    material_ = GPU_material_from_callbacks(
        GPU_MAT_GEOMETRY_NODES, &construct_material_cb, &generate_code_cb, this, 0);
    if (failed_) {
      return false;
    }
    /* GPU functions may use features that are not provided here, like textures or attributes of
     * a mesh batch. */
    if (!GPU_material_textures(material_).is_empty()) {
      return false;
    }
    for (const GPUMaterialAttribute &attribute : GPU_material_attributes(material_)) {
      if (!this->find_input(attribute.name)) {
        return false;
      }
    }
    return GPU_material_get_shader(material_) != nullptr;
  }

  GPUMaterial *material() const
  {
    return material_;
  }

  const ShaderInput *find_input(const StringRef attribute_name) const
  {
    for (const std::unique_ptr<ShaderInput> &input : inputs_) {
      if (input->attribute_name == attribute_name) {
        return input.get();
      }
    }
    return nullptr;
  }

  /** Inputs that are loaded from buffers, in the order of their binding slots. */
  Vector<const ShaderInput *> buffer_inputs() const
  {
    Vector<const ShaderInput *> result;
    for (const GPUMaterialAttribute &attribute : GPU_material_attributes(material_)) {
      result.append(this->find_input(attribute.name));
    }
    return result;
  }

 private:
  static void construct_material_cb(void *thunk, GPUMaterial *material)
  {
    FieldShaderBuilder &builder = *static_cast<FieldShaderBuilder *>(thunk);
    builder.material_ = material;
    GPUNodeLink *link = builder.link_field(builder.field_);
    if (!link) {
      builder.failed_ = true;
      /* Still create a valid graph, it is just never used. */
      static const float zero[4] = {0.0f};
      link = GPU_constant(zero);
    }
    GPUNodeLink *store_link;
    GPU_link(material, builder.output_type_.store_function, link, GPU_shading_data(), &store_link);
    GPU_material_add_output_link_composite(material, store_link);
  }

  GPUNodeLink *link_field(const fn::GField &field)
  {
    const fn::GField &field_ref = field.deref_field_ref();
    const std::optional<GPUTypeInfo> type_info = get_gpu_type_info(field_ref.cpp_type());
    if (!type_info) {
      return nullptr;
    }
    if (const void *value = field_ref.get_if_constant()) {
      /* Constants are uniforms, so that changing them doesn't need a new shader. */
      GPUNodeLink *uniform = type_info->is_int ? GPU_uniform(static_cast<const int *>(value)) :
                                                 GPU_uniform(static_cast<const float *>(value));
      GPUNodeLink *link;
      GPU_link(material_, type_info->set_function, uniform, &link);
      return link;
    }
    if (const auto *input = std::get_if<fn::GField::Input>(&field_ref.variant())) {
      return this->link_field_input(*input->node, *type_info);
    }
    if (const auto *multi_fn = std::get_if<fn::GField::MultiFn>(&field_ref.variant())) {
      const OperationStacks *stacks = this->ensure_operation(*multi_fn->node);
      if (!stacks) {
        return nullptr;
      }
      return stacks->output_links[multi_fn->output_i];
    }
    return nullptr;
  }

  GPUNodeLink *link_field_input(const fn::FieldInput &field_input, const GPUTypeInfo &type_info)
  {
    if (GPUNodeLink *const *link = input_links_.lookup_ptr(&field_input)) {
      return *link;
    }
    if (dynamic_cast<const fn::IndexFieldInput *>(&field_input)) {
      GPUNodeLink *link;
      GPU_link(material_, "node_geometry_field_index", GPU_shading_data(), &link);
      input_links_.add(&field_input, link);
      return link;
    }
    if (inputs_.size() >= max_inputs_num()) {
      /* There are no more input buffers. */
      return nullptr;
    }
    auto input = std::make_unique<ShaderInput>();
    input->type_info = type_info;
    if (const auto *attribute_input = dynamic_cast<const bke::AttributeFieldInput *>(&field_input))
    {
      input->attribute_name = "geometry_field_input_" + std::to_string(inputs_.size());
      const bke::GList::DataVariant *data = find_plain_attribute(component_,
                                                                 attribute_input->attribute_name(),
                                                                 domain_,
                                                                 domain_size_,
                                                                 field_input.cpp_type());
      const auto *gpu_data = data ? std::get_if<bke::GList::GPUData>(data) : nullptr;
      const auto *array_data = data ? std::get_if<bke::GList::ArrayData>(data) : nullptr;
      if (gpu_data) {
        /* The values are on the GPU already, no transfer is necessary. */
        input->gpu_buffer = gpu_data->buffer;
        input->gpu_buffer_owner = gpu_data->sharing_info;
      }
      else if (array_data) {
        /* Upload the values of the attribute without copying them first. */
        input->cpu_values = GSpan(field_input.cpp_type(), array_data->data, domain_size_);
        input->cpu_sharing_info = array_data->sharing_info.get();
      }
      else {
        /* Get the values on the CPU like the CPU evaluation, including domain interpolation and
         * type conversion. */
        const bke::GeometryFieldContext field_context(component_, domain_);
        ResourceScope scope;
        const IndexMask mask(domain_size_);
        GVArray varray = field_input.get_varray_for_context(field_context, mask, scope);
        if (!varray) {
          /* A missing attribute has the default value, like in the CPU evaluation of fields. */
          varray = GVArray::from_single_default(field_input.cpp_type(), domain_size_);
        }
        GArray<> values(field_input.cpp_type(), domain_size_, NoInitialization());
        varray.materialize_to_uninitialized(values.data());
        input->cpu_values = values.as_span();
        input->evaluated_values = std::move(values);
      }
    }
    else {
      return nullptr;
    }
    GPUNodeLink *link;
    GPU_link(material_,
             type_info.set_function,
             GPU_attribute(material_, CD_AUTO_FROM_NAME, input->attribute_name.c_str()),
             &link);
    inputs_.append(std::move(input));
    input_links_.add(&field_input, link);
    return link;
  }

  const OperationStacks *ensure_operation(const fn::FieldOperation &operation)
  {
    if (const std::unique_ptr<OperationStacks> *stacks = operations_.lookup_ptr(&operation)) {
      return stacks->get();
    }
    std::unique_ptr<OperationStacks> stacks;
    if (const auto *node_operation = dynamic_cast<const NodeFieldOperation *>(&operation)) {
      stacks = this->compile_node_operation(*node_operation);
    }
    else if (const ConversionInfo *conversion = find_conversion(operation)) {
      stacks = this->compile_conversion(operation, *conversion);
    }
    if (!stacks) {
      return nullptr;
    }
    const OperationStacks *result = stacks.get();
    operations_.add_new(&operation, std::move(stacks));
    return result;
  }

  static void init_node_stack(const bNodeSocket &socket, GPUNodeStack &stack)
  {
    stack.end = false;
    stack.link = nullptr;
    stack.sockettype = socket.type;
    stack.type = gpu_type_from_socket(socket);
    stack.value = GPU_node_stack_default_value(stack.type);
    stack.hasinput = false;
    stack.hasoutput = false;
  }

  std::unique_ptr<OperationStacks> compile_node_operation(const NodeFieldOperation &operation)
  {
    const bNode &node = operation.node();
    auto stacks = std::make_unique<OperationStacks>();
    stacks->inputs.reinitialize(node.input_sockets().size() + 1);
    stacks->outputs.reinitialize(node.output_sockets().size() + 1);
    stacks->inputs.last().end = true;
    stacks->outputs.last().end = true;
    for (const int i : node.input_sockets().index_range()) {
      init_node_stack(node.input_socket(i), stacks->inputs[i]);
    }
    for (const int i : node.output_sockets().index_range()) {
      init_node_stack(node.output_socket(i), stacks->outputs[i]);
    }

    const Vector<int> input_sockets = node_function_input_sockets(node);
    for (const int i : input_sockets.index_range()) {
      GPUNodeStack &stack = stacks->inputs[input_sockets[i]];
      stack.link = this->link_field(operation.inputs()[i]);
      if (!stack.link) {
        return nullptr;
      }
      stack.hasinput = true;
    }
    /* Other inputs are unavailable and not used, but the GPU functions expect them to be linked,
     * like in the compositor. A set function makes the link usable more than once. */
    for (const int i : node.input_sockets().index_range()) {
      GPUNodeStack &stack = stacks->inputs[i];
      if (stack.link || stack.type == GPU_NONE) {
        continue;
      }
      const char *set_function = set_function_for_gpu_type(stack.type);
      if (!set_function) {
        return nullptr;
      }
      GPU_link(material_, set_function, GPU_constant(stack), &stack.link);
    }

    const Vector<int> output_sockets = node_function_output_sockets(node);
    for (const int socket_index : output_sockets) {
      stacks->outputs[socket_index].hasoutput = true;
    }

    if (!node.typeinfo->gpu_fn(material_,
                               const_cast<bNode *>(&node),
                               nullptr,
                               stacks->inputs.data(),
                               stacks->outputs.data()))
    {
      return nullptr;
    }
    for (const int socket_index : output_sockets) {
      GPUNodeLink *link = stacks->outputs[socket_index].link;
      if (!link) {
        return nullptr;
      }
      stacks->output_links.append(link);
    }
    return stacks;
  }

  std::unique_ptr<OperationStacks> compile_conversion(const fn::FieldOperation &operation,
                                                      const ConversionInfo &conversion)
  {
    GPUNodeLink *input_link = this->link_field(operation.inputs()[0]);
    if (!input_link) {
      return nullptr;
    }
    auto stacks = std::make_unique<OperationStacks>();
    GPUNodeLink *link;
    if (conversion.from->is<ColorGeometry4f>() && conversion.to->is<float>()) {
      GPU_link(material_,
               conversion.function,
               input_link,
               GPU_constant(luminance_coefficients_),
               &link);
    }
    else {
      GPU_link(material_, conversion.function, input_link, &link);
    }
    stacks->output_links.append(link);
    return stacks;
  }

  static void generate_code_cb(void *thunk, GPUMaterial *material, GPUCodegenOutput *codegen)
  {
    static_cast<FieldShaderBuilder *>(thunk)->generate_code(material, *codegen);
  }

  /**
   * Generate the code of the field for the compute shader of
   * `gpu_shader_geometry_field_eval.bsl.hh`, and set the compilation constants of its resource
   * table #geometry_field::KernelGlobals. This is only called when the shader is not cached yet.
   * The generated code must only depend on what the cache uses to find the shader: the code of the
   * graph and the names of the attributes.
   */
  void generate_code(GPUMaterial *material, GPUCodegenOutput &codegen)
  {
    using namespace gpu::shader;
    ShaderCreateInfo &info = *reinterpret_cast<ShaderCreateInfo *>(codegen.create_info);

    info.compute_source("gpu_shader_geometry_field_eval.bsl.hh");
    info.compute_function("geometry_field_evaluate");
    info.additional_info("geometry_field_evaluate_infos_");

    /* The uniform buffer of the GPU material is declared by #geometry_field::NodeTreeRes. */
    for (auto &resource : info.batch_resources_) {
      if (resource.bind_type == ShaderCreateInfo::Resource::BindType::UNIFORM_BUFFER &&
          resource.uniformbuf.name == GPU_UBO_BLOCK_NAME)
      {
        info.batch_resources_.remove_first_occurrence_and_reorder(resource);
        break;
      }
    }
    /* The attributes are loaded from the buffers of #geometry_field::Inputs, not from vertex
     * inputs. */
    info.vertex_inputs_.clear();
    info.vertex_out_interfaces_.clear();

    info.compilation_constant(Type::int_t,
                              "output_type",
                              output_type_.is_int ? GEOMETRY_FIELD_TYPE_INT :
                                                    GEOMETRY_FIELD_TYPE_FLOAT);
    info.compilation_constant(Type::int_t, "output_components", output_type_.components);

    /* The code generator refers to the attributes as members of `var_attrs`. */
    std::stringstream declare_attributes;
    std::stringstream load_code;
    int buffer_index = 0;
    for (const GPUMaterialAttribute &attribute : GPU_material_attributes(material)) {
      const ShaderInput *input = this->find_input(attribute.name);
      if (!input || buffer_index >= max_inputs_num()) {
        failed_ = true;
        break;
      }
      const GPUTypeInfo &type_info = input->type_info;
      declare_attributes << "    " << type_info.glsl_type << " v" << attribute.id << ";\n";
      load_code << "  var_attrs.v" << attribute.id << " = " << type_info.load_function << "(kg, "
                << buffer_index << ", sd.index);\n";
      buffer_index++;
    }
    info.compilation_constant(Type::int_t, "input_len", buffer_index);

    /* Like the shader sources processed at build time, the generated code uses the lowered names,
     * #geometry_field::KernelGlobals is `geometry_field_KernelGlobals`. The signature matches the
     * placeholder in `gpu_shader_geometry_field_nodetree_lib.bsl.hh`. The uniforms are accessed
     * as `node_tree.u<id>` by the code generator, like in EEVEE. */
    std::stringstream eval_code;
    eval_code
        << "void nodetree_field(geometry_field_KernelGlobals kg, _ref(ShadingData, sd))\n{\n";
    if (buffer_index > 0) {
      eval_code << "  struct {\n" << declare_attributes.str() << "  } var_attrs;\n";
      eval_code << load_code.str();
    }
    eval_code << codegen.composite.serialized;
    eval_code << "}\n";

    Vector<StringRefNull> dependencies = codegen.composite.dependencies;
    dependencies.prepend("gpu_shader_geometry_field_lib.bsl.hh");

    info.generated_sources.append(
        {"gpu_shader_geometry_field_nodetree_type.bsl.hh", {}, info.typedef_source_generated});
    info.generated_sources.append(
        {"gpu_shader_geometry_field_nodetree_lib.bsl.hh", dependencies, eval_code.str()});
  }
};

/** \} */

/* -------------------------------------------------------------------- */
/** \name Evaluation
 * \{ */

/**
 * Shaders of the cache are shared between threads, and their uniforms are stored in the shader.
 * Binding resources also changes them on some back-ends. So only one thread records commands that
 * use these shaders and resources at a time. Shaders are compiled outside of the lock.
 */
static Mutex dispatch_mutex;

/** Create a device-only buffer with the values. Returns null on failure. */
static std::shared_ptr<gpu::VertBuf> upload_values(const GSpan values,
                                                   const GPUTypeInfo &type_info)
{
  /* The subrange update uses 32-bit byte offsets and lengths. */
  if (values.size_in_bytes() > UINT_MAX) {
    return nullptr;
  }
  const GPUVertFormat format = GPU_vertformat_from_attribute("value", type_info.vert_attr_type);
  gpu::VertBufPtr buffer(GPU_vertbuf_create_on_device(format, values.size()));
  if (!GPU_vertbuf_use(buffer.get()) ||
      !GPU_vertbuf_update_sub(buffer.get(), 0, values.size_in_bytes(), values.data()))
  {
    return nullptr;
  }
  return buffer;
}

/**
 * GPU copies of attribute arrays that were uploaded as inputs, so that arrays that don't change
 * between evaluations (like the positions of a mesh that isn't deformed) are only uploaded once,
 * also when several objects use them.
 *
 * Arrays are identified by their implicit sharing info, which is kept alive with a weak user so
 * that it isn't reused for other data. A hash of the values tells whether they changed since they
 * were uploaded. The version of the sharing info isn't enough for that, because values can be
 * changed without requesting write access, e.g. through RNA pointers to mesh vertices that were
 * created before the array was shared with the evaluated mesh. Buffers of freed arrays are removed
 * with the next lookup, the least recently used ones when the cache gets too large.
 *
 * The buffers are used by the contexts of all threads, so the upload is handed to the back-end
 * before a buffer is added. Commands of other contexts that use it are ordered after the upload
 * like for #bke::GList::GPUArrayOwner. Only used with Vulkan.
 */
class InputBufferCache {
 private:
  struct Key {
    const ImplicitSharingInfo *sharing_info;
    const void *data;
    const CPPType *type;
    int64_t size;

    uint64_t hash() const
    {
      return get_default_hash(sharing_info, data, type, size);
    }

    friend bool operator==(const Key &a, const Key &b) = default;
  };

  struct Entry {
    std::shared_ptr<gpu::VertBuf> buffer;
    XXH128_hash_t values_hash;
    uint64_t last_use;
  };

  /** Larger arrays are uploaded every time they are used. */
  static constexpr int64_t max_size_in_bytes = int64_t(512) << 20;

  Mutex mutex_;
  Map<Key, Entry> entries_;
  int64_t size_in_bytes_ = 0;
  uint64_t use_count_ = 0;

 public:
  /**
   * Get a buffer with the values, uploading them when they changed or weren't uploaded before.
   * Returns null when the upload failed.
   */
  std::shared_ptr<gpu::VertBuf> lookup_or_upload(const GSpan values,
                                                 const ImplicitSharingInfo &sharing_info,
                                                 const GPUTypeInfo &type_info)
  {
    if (values.size_in_bytes() > max_size_in_bytes) {
      return upload_values(values, type_info);
    }
    const Key key{&sharing_info, values.data(), &values.type(), values.size()};
    /* The values don't change while they are evaluated. Hashing them is much faster than an
     * upload. */
    const XXH128_hash_t values_hash = XXH3_128bits(values.data(), values.size_in_bytes());
    /* Uploading while the mutex is locked avoids uploading the same values on several threads. */
    std::scoped_lock lock(mutex_);
    use_count_++;
    if (Entry *entry = entries_.lookup_ptr(key)) {
      if (XXH128_isEqual(entry->values_hash, values_hash)) {
        entry->last_use = use_count_;
        CLOG_DEBUG(&LOG, "Reusing %d uploaded values", int(values.size()));
        std::shared_ptr<gpu::VertBuf> buffer = entry->buffer;
        this->remove_expired();
        return buffer;
      }
      this->remove(key);
    }
    std::shared_ptr<gpu::VertBuf> buffer = upload_values(values, type_info);
    if (!buffer) {
      return nullptr;
    }
    GPU_flush();
    sharing_info.add_weak_user();
    entries_.add_new(key, {buffer, values_hash, use_count_});
    size_in_bytes_ += values.size_in_bytes();
    /* Free unused buffers after allocating the new one, which lets the allocator reuse memory
     * blocks instead of releasing and allocating them again. */
    this->remove_expired();
    this->remove_least_recently_used(key);
    return buffer;
  }

  /** Free all buffers, while a GPU context is active. */
  void clear()
  {
    std::scoped_lock lock(mutex_);
    for (const Key &key : entries_.keys()) {
      key.sharing_info->remove_weak_user_and_delete_if_last();
    }
    entries_.clear();
    size_in_bytes_ = 0;
  }

 private:
  void remove(const Key &key)
  {
    entries_.remove_as(key);
    size_in_bytes_ -= key.size * key.type->size;
    key.sharing_info->remove_weak_user_and_delete_if_last();
  }

  void remove_expired()
  {
    entries_.remove_if([&](const auto item) {
      if (!item.key.sharing_info->is_expired()) {
        return false;
      }
      size_in_bytes_ -= item.key.size * item.key.type->size;
      item.key.sharing_info->remove_weak_user_and_delete_if_last();
      return true;
    });
  }

  void remove_least_recently_used(const Key &key_to_keep)
  {
    while (size_in_bytes_ > max_size_in_bytes) {
      const Key *oldest = nullptr;
      uint64_t oldest_use = UINT64_MAX;
      for (const auto item : entries_.items()) {
        if (item.key != key_to_keep && item.value.last_use < oldest_use) {
          oldest = &item.key;
          oldest_use = item.value.last_use;
        }
      }
      if (!oldest) {
        break;
      }
      this->remove(Key(*oldest));
    }
  }
};

static InputBufferCache &input_buffer_cache()
{
  static InputBufferCache cache;
  return cache;
}

void free_gpu_resources()
{
  input_buffer_cache().clear();
}

static std::optional<bke::GList> evaluate_field_on_gpu(const bke::GeometryComponent &component,
                                                       const bke::AttrDomain domain,
                                                       const int domain_size,
                                                       const fn::GField &field,
                                                       const GPUTypeInfo &type_info)
{
  FieldShaderBuilder builder(component, domain, domain_size, field, type_info);
  if (!builder.build()) {
    CLOG_DEBUG(&LOG, "Building the shader failed, evaluating on the CPU");
    return std::nullopt;
  }
  GPUMaterial *material = builder.material();
  gpu::Shader *shader = GPU_material_get_shader(material);

  const GPUVertFormat format = GPU_vertformat_from_attribute("value", type_info.vert_attr_type);
  gpu::VertBufPtr output(GPU_vertbuf_create_on_device(format, domain_size));
  if (!GPU_vertbuf_use(output.get())) {
    CLOG_DEBUG(&LOG, "Output allocation failed, evaluating on the CPU");
    return std::nullopt;
  }

  const Vector<const ShaderInput *> buffer_inputs = builder.buffer_inputs();
  Array<std::shared_ptr<gpu::VertBuf>> vulkan_inputs(buffer_inputs.size());
  if (GPU_backend_get_type() == GPU_BACKEND_VULKAN) {
    for (const int i : buffer_inputs.index_range()) {
      const ShaderInput &input = *buffer_inputs[i];
      if (input.gpu_buffer) {
        continue;
      }
      vulkan_inputs[i] = input.cpu_sharing_info ?
                             input_buffer_cache().lookup_or_upload(
                                 input.cpu_values, *input.cpu_sharing_info, input.type_info) :
                             upload_values(input.cpu_values, input.type_info);
      if (!vulkan_inputs[i]) {
        CLOG_DEBUG(&LOG, "Input upload failed, evaluating on the CPU");
        return std::nullopt;
      }
    }
  }
  Vector<gpu::StorageBuf *> uploaded_buffers;
  int uploaded_values = 0;
  {
    std::scoped_lock lock(dispatch_mutex);
    GPU_shader_bind(shader);
    gpu::UniformBuf *ubo = GPU_material_uniform_buffer_get(material);
    if (ubo) {
      GPU_uniformbuf_bind(ubo, GPU_shader_get_ubo_binding(shader, GPU_UBO_BLOCK_NAME));
    }
    GPU_vertbuf_bind_as_ssbo(output.get(), 0);
    for (const int i : buffer_inputs.index_range()) {
      const ShaderInput &input = *buffer_inputs[i];
      if (input.gpu_buffer) {
        /* Binding changes the buffer object (but not its values), which is why it only happens
         * while the mutex is locked. */
        GPU_vertbuf_bind_as_ssbo(const_cast<gpu::VertBuf *>(input.gpu_buffer), 1 + i);
      }
      else if (vulkan_inputs[i]) {
        GPU_vertbuf_bind_as_ssbo(vulkan_inputs[i].get(), 1 + i);
        uploaded_values += input.cpu_values.size();
      }
      else {
        const GSpan values = input.cpu_values;
        gpu::StorageBuf *buffer = GPU_storagebuf_create_ex(
            values.size_in_bytes(), values.data(), GPU_USAGE_STATIC, __func__);
        GPU_storagebuf_bind(buffer, 1 + i);
        uploaded_buffers.append(buffer);
        uploaded_values += values.size();
      }
    }
    GPU_shader_uniform_1i(shader, "element_count", domain_size);
    GPU_compute_dispatch(shader, divide_ceil_u(domain_size, GEOMETRY_FIELD_GROUP_SIZE), 1, 1);
    GPU_memory_barrier(GPU_BARRIER_SHADER_STORAGE | GPU_BARRIER_BUFFER_UPDATE);
    for (gpu::StorageBuf *buffer : uploaded_buffers) {
      GPU_storagebuf_unbind(buffer);
    }
    if (ubo) {
      GPU_uniformbuf_unbind(ubo);
    }
    GPU_shader_unbind();
  }
  for (gpu::StorageBuf *buffer : uploaded_buffers) {
    GPU_storagebuf_free(buffer);
  }
  /* Hand the commands to the back-end, so that other contexts that use the result are ordered
   * after them. This is only needed when the scope reused an active context, ending the scope
   * does it otherwise. */
  GPU_flush();

  CLOG_DEBUG(
      &LOG,
      "Evaluated %s field for %d elements on the GPU (%d input buffers, %d values uploaded, "
      "%s thread)",
      field.cpp_type().name().c_str(),
      domain_size,
      int(buffer_inputs.size()),
      uploaded_values,
      BLI_thread_is_main() ? "main" : "worker");

  const CPPType &type = field.cpp_type();
  auto *owner = MEM_new<bke::GList::GPUArrayOwner>(__func__, std::move(output), type);
  bke::GList::GPUData gpu_data{&owner->buffer(), ImplicitSharingPtr(owner)};
  return bke::GList(type, std::move(gpu_data), domain_size);
}

Array<bool> try_capture_fields_on_gpu(bke::GeometryComponent &component,
                                      const Span<StringRef> names,
                                      const bke::AttrDomain domain,
                                      const fn::Field<bool> &selection,
                                      const Span<fn::GField> fields)
{
  Array<bool> captured(fields.size(), false);
  CLOG_DEBUG(&LOG, "Trying to capture %d fields on the GPU", int(fields.size()));
  if (!ELEM(GPU_backend_get_type(), GPU_BACKEND_METAL, GPU_BACKEND_VULKAN)) {
    /* Only these backends support the GPU-backed GList readback contract. */
    return captured;
  }
  if (!gpu::GPU_thread_contexts_available()) {
    /* Without the contexts, results stored on the GPU can't be read back on every thread. They are
     * created when the GPU module is initialized, see #WM_init_gpu_backend. */
    CLOG_DEBUG(&LOG, "No GPU worker contexts, evaluating on the CPU");
    return captured;
  }
  if (max_inputs_num() < 0) {
    /* Fields without attribute inputs, like the index, still need the output buffer. */
    CLOG_DEBUG(&LOG, "No storage buffer for the output on the GPU, evaluating on the CPU");
    return captured;
  }
  if (selection.depends_on_input() || !fn::evaluate_constant_field(selection)) {
    return captured;
  }
  if (!get_attribute_storage(component)) {
    return captured;
  }
  const std::optional<bke::AttributeAccessor> attributes = component.attributes();
  const int domain_size = attributes->domain_size(domain);
  if (domain_size == 0) {
    return captured;
  }
  if (divide_ceil_u(domain_size, GEOMETRY_FIELD_GROUP_SIZE) > uint(GPU_max_work_group_count(0))) {
    return captured;
  }

  Vector<int> field_indices;
  for (const int i : fields.index_range()) {
    if (!bke::attribute_name_is_anonymous(names[i]) || attributes->is_builtin(names[i])) {
      continue;
    }
    Set<const void *> checked;
    Set<const fn::FieldInput *> attribute_inputs;
    if (!FieldShaderBuilder::is_supported(fields[i], checked, attribute_inputs)) {
      continue;
    }
    if (!fields[i].depends_on_input()) {
      /* Constants are stored as single values on the CPU. */
      continue;
    }
    if (!buffers_fit(domain_size, fields[i].cpp_type(), attribute_inputs)) {
      CLOG_DEBUG(&LOG, "Buffers are too large for the GPU, evaluating on the CPU");
      continue;
    }
    field_indices.append(i);
  }
  if (field_indices.is_empty()) {
    return captured;
  }

  Vector<std::optional<bke::GList>> results(fields.size());
  threading::isolate_task([&]() {
    gpu::ThreadContextScope context_scope;
    if (!context_scope.is_active()) {
      CLOG_DEBUG(&LOG, "No GPU context available, evaluating on the CPU");
      return;
    }
    for (const int i : field_indices) {
      const GPUTypeInfo type_info = *get_gpu_type_info(fields[i].cpp_type());
      results[i] = evaluate_field_on_gpu(component, domain, domain_size, fields[i], type_info);
    }
  });

  std::optional<bke::MutableAttributeAccessor> attributes_for_write;
  for (const int i : field_indices) {
    if (!results[i]) {
      continue;
    }
    if (!attributes_for_write) {
      attributes_for_write = component.attributes_for_write();
    }
    const bke::AttrType data_type = bke::cpp_type_to_attribute_type(fields[i].cpp_type());
    captured[i] = attributes_for_write->add_override(
        names[i], domain, data_type, bke::AttributeInitList(*results[i]));
  }
  return captured;
}

/** \} */

}  // namespace blender::nodes::gpu_field
