/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "BLI_math_matrix.hh"

#include "BKE_action.hh"
#include "BKE_armature.hh"

#include "DEG_depsgraph_query.hh"

#include "NOD_rna_define.hh"
#include "NOD_socket_search_link.hh"
#include "NOD_geometry_nodes_list.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "COM_node_operation.hh"

#include "node_geometry_util.hh"

#include "DNA_armature_types.h"

#include <fmt/format.h>

namespace blender::nodes::node_geo_armature_info_cc {

static void node_declare(NodeDeclarationBuilder &b)
{
  b.use_custom_socket_order();
  b.allow_any_socket_order();

  b.add_output<decl::String>("Bone Bases"_ustr)
      .structure_type(StructureType::List)
      .description("Retrieves the main bones of the armature.");

  b.add_output<decl::String>("Bones"_ustr)
      .structure_type(StructureType::List)
      .description("Gets all the bones of the armature.");

  { /* bone collections */
    auto &p = b.add_panel("Bone Collections"_ustr).default_closed(true);
    p.add_output<decl::String>("Collection Bones"_ustr)
      .structure_type(StructureType::List)
      .description("Retrieves all bones within the bone collection.");
    p.add_output<decl::Bool>("Visible"_ustr)
      .structure_type(StructureType::Single)
      .description("Restores the visibility of the collection.");
    p.add_output<decl::Bool>("Exists"_ustr)
      .structure_type(StructureType::Single)
      .description("Check if the collection exists.");
    p.add_input<decl::String>("Collection Name"_ustr)
      .structure_type(StructureType::Single)
      .optional_label()
      .description("Name of the collection for which you want information.");
    p.add_input<decl::Bool>("Recursive"_ustr)
      .structure_type(StructureType::Single)
      .description("Include child bones and nested bone collections.");
  }

  b.add_input<decl::Object>("Armature"_ustr)
    .optional_label()
    .description("Armature object to retrieve the bone information from");
  b.add_input<decl::Bool>("Deform Only"_ustr)
    .structure_type(StructureType::Single)
    .description("Just select the bones that deform.");

}

static void node_layout(ui::Layout &layout, bContext * /*C*/, PointerRNA *ptr){}

static void node_gather_link_search_ops(GatherLinkSearchOpParams &params)
{
  const eNodeSocketDatatype other_type = params.other_socket().type;

  if (params.in_out() == SOCK_OUT) {
    if (ELEM(other_type, SOCK_STRING)) {
      params.add_item(IFACE_("Bone Bases"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Bone Bases"_ustr);
      });
      params.add_item(IFACE_("Bones"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Bones"_ustr);
      });
      params.add_item(IFACE_("Bone Collections"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Bone Collections"_ustr);
      });
    }
    if (ELEM(other_type, SOCK_BOOLEAN)) {
      params.add_item(IFACE_("Visible"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Visible"_ustr);
      });
      params.add_item(IFACE_("Exists"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Exists"_ustr);
      });
    }
  } else {
    if (ELEM(other_type, SOCK_STRING)) {
      params.add_item(IFACE_("Collection Name"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Collection Name"_ustr);
      });
    }
    if (ELEM(other_type, SOCK_BOOLEAN)){
      params.add_item(IFACE_("Recursive"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Recursive"_ustr);
      });
      params.add_item(IFACE_("Deform Only"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Deform Only"_ustr);
      });
    }
    if (ELEM(other_type, SOCK_OBJECT)) {
      params.add_item(IFACE_("Armature"), [](LinkSearchOpParams &params) {
        bNode &node = params.add_node("GeometryNodeArmatureInfo"_ustr);
        params.update_and_connect_available_socket(node, "Armature"_ustr);
      });
    }
  }
 
}

static void node_node_init(bNodeTree * /*tree*/, bNode *node)
{
  //node->custom1 = GEO_NODE_TRANSFORM_SPACE_ORIGINAL;
}

struct BoneCollectionsInfo
{
  Vector<std::string> bones;
  bool visible;
  bool exists;
};

static bool is_deform(const Bone &bone)
{
  return (bone.flag & BONE_NO_DEFORM) == 0;
}

static void collect_bones_recursive(const ListBaseT<Bone> &bones,
                                    Vector<const Bone *> &r_bones,
                                    const bool deform_only)
{
  for (const Bone *bone = bones.first(); bone != nullptr; bone = bone->next) {

    if (!deform_only || is_deform(*bone)) {
      r_bones.append(bone);
    }

    collect_bones_recursive(
        bone->childbase,
        r_bones,
        deform_only);
  }
}

static void append_unique_bone(Vector<std::string> &r_bones,
                               const Bone &bone)
{
  if (!r_bones.contains(bone.name)) {
    r_bones.append(bone.name);
  }
}

static void collect_collection_bones(const bArmature &armature,
                                     const BoneCollection &collection,
                                     const bool recursive,
                                     Vector<std::string> &r_bones, 
                                     const bool deform_only)
{
  for (const BoneCollectionMember *member = collection.bones.first();
       member != nullptr;
       member = member->next)
  {
    const Bone *bone = member->bone;

    if (bone == nullptr) {
      continue;
    }

    append_unique_bone(r_bones, *bone);

    if (recursive) {
      Vector<const Bone *> child_bones;
      collect_bones_recursive(bone->childbase, child_bones, deform_only);

      for (const Bone *child_bone : child_bones) {
        append_unique_bone(r_bones, *child_bone);
      }
    }
  }

  if (recursive) {
    const Span<const BoneCollection *> children =
        armature.collection_children(&collection);

    for (const BoneCollection *child_collection : children) {
      collect_collection_bones(
          armature, *child_collection, true, r_bones, deform_only);
    }
  }
}

static BoneCollectionsInfo get_bone_collections_info(
    const bArmature &armature,
    const std::string &collection_name,
    const bool recursive,
    const bool deform_only)
{
  const Span<const BoneCollection *> collections = armature.collections_span();

  const BoneCollection *collection = nullptr;

  for (const BoneCollection *coll : collections) {
    if (coll->name == collection_name) {
      collection = coll;
      break;
    }
  }

  if (collection == nullptr) {
    return {};
  }

  Vector<std::string> bones;

  collect_collection_bones(
      armature, *collection, recursive, bones, deform_only);

  return {
      std::move(bones),
      collection->is_visible(),
      true
  };
}

static void node_geo_exec(GeoNodeExecParams params)
{
  Object *object = params.extract_input<Object *>("Armature"_ustr);
  if (!object) {
    params.set_default_remaining_outputs();
    return;
  }
  if (object->type != OB_ARMATURE) {
    params.set_default_remaining_outputs();
    params.error_message_add(NodeWarningType::Error, TIP_("Object is not an armature"));
    return;
  }

  const bArmature *armature = BKE_armature_from_object(object);

  if (armature == nullptr) {
    params.set_default_remaining_outputs();
    return;
  }

  const bool deform_only = params.extract_input<bool>("Deform Only"_ustr);

  Vector<std::string> bone_bases;

  for (Bone *bone = armature->bonebase.first();
      bone != nullptr;
      bone = bone->next)
  {
    if (deform_only && !is_deform(*bone)) {
      continue;
    }
    bone_bases.append(bone->name);
  }

  params.set_output(
    "Bone Bases"_ustr,
    GList::from_container(std::move(bone_bases)));
  
  Vector<std::string> all_bones;
  Vector<const Bone *> bones;
  collect_bones_recursive(armature->bonebase, bones, deform_only);

  for (const Bone *bone : bones) {
    
    all_bones.append(bone->name);
  }

  params.set_output(
    "Bones"_ustr,
    GList::from_container(std::move(all_bones)));

  /* bone collections */
  const std::string bone_collection_name = params.extract_input<std::string>("Collection Name"_ustr);
  const bool recursive = params.extract_input<bool>("Recursive"_ustr);

  if (bone_collection_name.empty()) {
    params.set_output("Exists"_ustr, false);
    params.set_output("Visible"_ustr, false);
    params.set_output(
        "Collection Bones"_ustr,
        GList::from_container(Vector<std::string>{}));
    return;
  }

  BoneCollectionsInfo collection =
      get_bone_collections_info(*armature, bone_collection_name, recursive, deform_only);

  params.set_output("Exists"_ustr, collection.exists);
  params.set_output("Visible"_ustr, collection.exists && collection.visible);

  if (collection.exists) {
    params.set_output(
        "Collection Bones"_ustr,
        GList::from_container(std::move(collection.bones)));
  }
  else {
    params.set_output(
        "Collection Bones"_ustr,
        GList::from_container(Vector<std::string>{}));
  }

}

static void node_rna(StructRNA *srna){}

static void node_register()
{
  static bke::bNodeType ntype;
  geo_node_type_base(&ntype, "GeometryNodeArmatureInfo"_ustr);
  ntype.ui_name = "Armature Info";
  ntype.ui_description = "Retrieve information of armature";
  ntype.nclass = NODE_CLASS_INPUT;
  ntype.declare = node_declare;
  ntype.initfunc = node_node_init;
  ntype.draw_buttons = node_layout;
  ntype.geometry_node_execute = node_geo_exec;
  ntype.gather_link_search_ops = node_gather_link_search_ops;
  bke::node_register_type(ntype);

  node_rna(ntype.rna_ext.srna);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_geo_armature_info_cc
