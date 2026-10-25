/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#include <atomic>
#include <memory>
#include <sstream>

#include "BLI_array.hh"
#include "BLI_color_types.hh"
#include "BLI_generic_array.hh"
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
  /** Function of `gpu_shader_geometry_field_store_lib.glsl` that stores the result. */
  const char *store_function;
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
                       "float",
                       gpu::VertAttrType::SFLOAT_32};
  }
  if (type.is<float3>()) {
    return GPUTypeInfo{GPU_VEC3,
                       3,
                       false,
                       "set_rgb",
                       "node_geometry_field_store_float3",
                       "float3",
                       gpu::VertAttrType::SFLOAT_32_32_32};
  }
  if (type.is<ColorGeometry4f>()) {
    return GPUTypeInfo{GPU_VEC4,
                       4,
                       false,
                       "set_rgba",
                       "node_geometry_field_store_float4",
                       "float4",
                       gpu::VertAttrType::SFLOAT_32_32_32_32};
  }
  if (type.is<int>()) {
    return GPUTypeInfo{GPU_INT,
                       1,
                       true,
                       "set_int",
                       "node_geometry_field_store_int",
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

/** Get the GPU storage of an attribute that can be used for the input without conversion. */
static const bke::GList::GPUData *find_gpu_attribute(const bke::GeometryComponent &component,
                                                     const StringRef name,
                                                     const bke::AttrDomain domain,
                                                     const CPPType &type)
{
  const bke::AttributeStorage *storage = get_attribute_storage(component);
  if (!storage || has_vertex_group(component, name)) {
    return nullptr;
  }
  const bke::Attribute *attribute = storage->lookup(name);
  if (!attribute || attribute->domain() != domain || attribute->data().cpp_type() != type) {
    return nullptr;
  }
  return std::get_if<bke::GList::GPUData>(&attribute->data().data());
}

/** A field input of the shader, which is loaded from a buffer, except for the index. */
struct ShaderInput {
  /** Name of the GPU material attribute that represents the input. */
  std::string attribute_name;
  GPUTypeInfo type_info;
  bool is_index = false;
  /** The buffer of a GPU attribute, the owner keeps it alive. */
  const gpu::VertBuf *gpu_buffer = nullptr;
  ImplicitSharingPtr<bke::GList::GPUArrayOwner> gpu_buffer_owner;
  /** Values evaluated on the CPU, they are uploaded to the GPU. */
  std::optional<GArray<>> cpu_values;
};

static constexpr const char *index_attribute_name = "geometry_field_index";
static constexpr int group_size = 64;

/** Buffer names have to outlive the shader create info, so they are static strings. */
static const char *output_buffer_name = "geometry_field_output[]";
static constexpr int max_input_buffers = 15;
static const char *input_buffer_names[max_input_buffers] = {
    "geometry_field_input_0[]",
    "geometry_field_input_1[]",
    "geometry_field_input_2[]",
    "geometry_field_input_3[]",
    "geometry_field_input_4[]",
    "geometry_field_input_5[]",
    "geometry_field_input_6[]",
    "geometry_field_input_7[]",
    "geometry_field_input_8[]",
    "geometry_field_input_9[]",
    "geometry_field_input_10[]",
    "geometry_field_input_11[]",
    "geometry_field_input_12[]",
    "geometry_field_input_13[]",
    "geometry_field_input_14[]",
};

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
  static bool is_supported(const fn::GField &field, Set<const void *> &checked)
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
      if (dynamic_cast<const fn::IndexFieldInput *>(&field_input) ||
          dynamic_cast<const bke::AttributeFieldInput *>(&field_input))
      {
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
      if (!is_supported(input, checked)) {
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
      const ShaderInput *input = this->find_input(attribute.name);
      if (!input->is_index) {
        result.append(input);
      }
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
    GPU_link(material, builder.output_type_.store_function, link, &store_link);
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
    if (inputs_.size() >= GPU_MAX_ATTR) {
      /* More attributes are replaced by constants. */
      return nullptr;
    }
    auto input = std::make_unique<ShaderInput>();
    input->type_info = type_info;
    if (dynamic_cast<const fn::IndexFieldInput *>(&field_input)) {
      input->attribute_name = index_attribute_name;
      input->is_index = true;
    }
    else if (const auto *attribute_input = dynamic_cast<const bke::AttributeFieldInput *>(
                 &field_input))
    {
      input->attribute_name = "geometry_field_input_" + std::to_string(inputs_.size());
      if (const bke::GList::GPUData *gpu_data = find_gpu_attribute(
              component_, attribute_input->attribute_name(), domain_, field_input.cpp_type()))
      {
        /* The values are on the GPU already, no transfer is necessary. */
        input->gpu_buffer = gpu_data->buffer;
        input->gpu_buffer_owner = gpu_data->sharing_info;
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
        input->cpu_values = std::move(values);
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
   * Generate the compute shader around the code of the graph. This is only called when the shader
   * is not cached yet. The generated code must only depend on what the cache uses to find the
   * shader: the code of the graph and the names of the attributes.
   */
  void generate_code(GPUMaterial *material, GPUCodegenOutput &codegen)
  {
    using namespace gpu::shader;
    ShaderCreateInfo &info = *reinterpret_cast<ShaderCreateInfo *>(codegen.create_info);

    info.local_group_size(group_size);
    info.builtins(BuiltinBits::GLOBAL_INVOCATION_ID);
    info.compute_source("gpu_shader_geometry_field_main.glsl");
    info.push_constant(Type::int_t, "geometry_field_size");
    info.storage_buf(0,
                     Qualifier::write,
                     output_type_.is_int ? "int" : "float",
                     output_buffer_name,
                     Frequency::PASS);

    std::stringstream load_code;
    std::stringstream declare_attributes;
    declare_attributes << "  struct {\n";
    int buffer_index = 0;
    for (const GPUMaterialAttribute &attribute : GPU_material_attributes(material)) {
      const ShaderInput &input = *this->find_input(attribute.name);
      const GPUTypeInfo &type_info = input.type_info;
      declare_attributes << "    " << type_info.glsl_type << " v" << attribute.id << ";\n";
      load_code << "  var_attrs.v" << attribute.id << " = ";
      if (input.is_index) {
        load_code << "int(gl_GlobalInvocationID.x);\n";
        continue;
      }
      if (buffer_index >= max_input_buffers) {
        failed_ = true;
        break;
      }
      const StringRef buffer_name = StringRef(input_buffer_names[buffer_index]).drop_suffix(2);
      info.storage_buf(1 + buffer_index,
                       Qualifier::read,
                       type_info.is_int ? "int" : "float",
                       input_buffer_names[buffer_index],
                       Frequency::PASS);
      buffer_index++;
      const int components = type_info.components;
      if (components == 1) {
        load_code << buffer_name << "[gl_GlobalInvocationID.x];\n";
      }
      else {
        load_code << type_info.glsl_type << "(";
        for (const int component : IndexRange(components)) {
          load_code << buffer_name << "[gl_GlobalInvocationID.x * " << components << "u + "
                    << component << "u]" << (component + 1 < components ? ", " : "");
        }
        load_code << ");\n";
      }
    }
    declare_attributes << "  } var_attrs;\n";

    /* Resources and functions to store the result, the functions for other types are empty. */
    std::stringstream store_code;
    store_code << info.typedef_source_generated;
    for (const char *frequency : {"PASS", "BATCH", "GEOMETRY"}) {
      store_code << "#ifdef CREATE_INFO_RES_" << frequency << "_geometry_field\n";
      store_code << "CREATE_INFO_RES_" << frequency << "_geometry_field\n";
      store_code << "#endif\n";
    }
    for (const GPUTypeInfo &type_info : {*get_gpu_type_info(CPPType::get<float>()),
                                         *get_gpu_type_info(CPPType::get<float3>()),
                                         *get_gpu_type_info(CPPType::get<ColorGeometry4f>()),
                                         *get_gpu_type_info(CPPType::get<int>())})
    {
      store_code << "void " << StringRef(type_info.store_function).drop_known_prefix("node_")
                 << "(" << type_info.glsl_type << " value)\n{\n";
      if (type_info.gpu_type == output_type_.gpu_type) {
        const int components = type_info.components;
        if (components == 1) {
          store_code << "  geometry_field_output[gl_GlobalInvocationID.x] = value;\n";
        }
        else {
          for (const int component : IndexRange(components)) {
            store_code << "  geometry_field_output[gl_GlobalInvocationID.x * " << components
                       << "u + " << component << "u] = value[" << component << "];\n";
          }
        }
      }
      store_code << "}\n\n";
    }

    for (auto &resource : info.pass_resources_) {
      resource.info_name = "geometry_field";
    }
    for (auto &resource : info.batch_resources_) {
      resource.info_name = "geometry_field";
    }
    for (auto &resource : info.geometry_resources_) {
      resource.info_name = "geometry_field";
    }

    std::stringstream eval_code;
    eval_code << "void geometry_field_evaluate()\n{\n";
    eval_code << "  if (gl_GlobalInvocationID.x >= uint(geometry_field_size)) {\n";
    eval_code << "    return;\n";
    eval_code << "  }\n";
    if (!GPU_material_attributes(material).is_empty()) {
      eval_code << declare_attributes.str() << load_code.str();
    }
    eval_code << codegen.composite.serialized;
    eval_code << "}\n";

    info.generated_sources.append({"gpu_shader_geometry_field_store.glsl", {}, store_code.str()});
    info.generated_sources.append(
        {"gpu_shader_geometry_field_eval.glsl", codegen.composite.dependencies, eval_code.str()});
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
  if (GPU_backend_get_type() == GPU_BACKEND_VULKAN &&
      !GPU_vertbuf_upload_checked(output.get(), nullptr))
  {
    CLOG_DEBUG(&LOG, "Output allocation failed, evaluating on the CPU");
    return std::nullopt;
  }

  const Vector<const ShaderInput *> buffer_inputs = builder.buffer_inputs();
  Array<gpu::VertBufPtr> vulkan_inputs(buffer_inputs.size());
  if (GPU_backend_get_type() == GPU_BACKEND_VULKAN) {
    for (const int i : buffer_inputs.index_range()) {
      const ShaderInput &input = *buffer_inputs[i];
      if (!input.cpu_values) {
        continue;
      }
      const GPUVertFormat input_format = GPU_vertformat_from_attribute(
          "value", input.type_info.vert_attr_type);
      vulkan_inputs[i].reset(
          GPU_vertbuf_create_on_device(input_format, input.cpu_values->size()));
      if (!GPU_vertbuf_upload_checked(vulkan_inputs[i].get(), input.cpu_values->data())) {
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
        uploaded_values += input.cpu_values->size();
      }
      else {
        const GArray<> &values = *input.cpu_values;
        gpu::StorageBuf *buffer = GPU_storagebuf_create_ex(
            values.size() * values.type().size, values.data(), GPU_USAGE_STATIC, __func__);
        GPU_storagebuf_bind(buffer, 1 + i);
        uploaded_buffers.append(buffer);
        uploaded_values += values.size();
      }
    }
    GPU_shader_uniform_1i(shader, "geometry_field_size", domain_size);
    GPU_compute_dispatch(shader, divide_ceil_u(domain_size, group_size), 1, 1);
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

Vector<bool> try_capture_fields_on_gpu(bke::GeometryComponent &component,
                                       const Span<StringRef> names,
                                       const bke::AttrDomain domain,
                                       const fn::Field<bool> &selection,
                                       const Span<fn::GField> fields)
{
  Vector<bool> captured(fields.size(), false);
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
  if (divide_ceil_u(domain_size, group_size) > uint(GPU_max_work_group_count(0))) {
    return captured;
  }

  Vector<int> field_indices;
  for (const int i : fields.index_range()) {
    if (!bke::attribute_name_is_anonymous(names[i]) || attributes->is_builtin(names[i])) {
      continue;
    }
    Set<const void *> checked;
    if (!FieldShaderBuilder::is_supported(fields[i], checked)) {
      continue;
    }
    if (!fields[i].depends_on_input()) {
      /* Constants are stored as single values on the CPU. */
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
