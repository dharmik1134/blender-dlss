/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup blenloader
 */

#define DNA_DEPRECATED_ALLOW

#include "DNA_ID.h"
#include "DNA_brush_types.h"
#include "DNA_mesh_types.h"
#include "DNA_modifier_types.h"
#include "DNA_sequence_types.h"

#include "BLI_listbase.hh"
#include "BLI_sys_types.hh"

#include "BKE_armature.hh"
#include "BKE_idprop.hh"
#include "BKE_main.hh"
#include "BKE_node.hh"
#include "BKE_node_runtime.hh"

#include "readfile.hh"

#include "versioning_common.hh"

// #include "CLG_log.h"

namespace blender {

// static CLG_LogRef LOG = {"blend.doversion"};

void do_versions_after_linking_504(FileData * /*fd*/, Main * /*bmain*/)
{
  /**
   * Always bump subversion in BKE_blender_version.h when adding versioning
   * code here, and wrap it inside a MAIN_VERSION_FILE_ATLEAST check.
   *
   * \note Keep this message at the bottom of the function.
   */
}

static void version_idproperty_ui_data(IDProperty *user_properties)
{
  if (!user_properties) {
    return;
  }

  for (IDProperty &prop : user_properties->data.group) {
    switch (IDP_ui_data_type(&prop)) {
      case IDP_UI_DATA_TYPE_INT: {
        IDPropertyUIDataInt *ui_data = reinterpret_cast<IDPropertyUIDataInt *>(prop.ui_data);
        if (ui_data->soft_min != ui_data->min || ui_data->soft_max != ui_data->max) {
          ui_data->base.flag |= IDP_UI_USE_SOFT_LIMITS;
        }
        break;
      }
      case IDP_UI_DATA_TYPE_FLOAT: {
        IDPropertyUIDataFloat *ui_data = reinterpret_cast<IDPropertyUIDataFloat *>(prop.ui_data);
        if (ui_data->soft_min != ui_data->min || ui_data->soft_max != ui_data->max) {
          ui_data->base.flag |= IDP_UI_USE_SOFT_LIMITS;
        }
        break;
      }
      default:
        break;
    }
  }
}

static void do_versions_idproperty_bones_recursive(Bone *bone)
{
  version_idproperty_ui_data(bone->prop);
  for (Bone &child_bone : bone->childbase) {
    do_versions_idproperty_bones_recursive(&child_bone);
  }
}

static void do_versions_idproperty_seq_recursive(ListBaseT<Strip> *seqbase)
{
  for (Strip &strip : *seqbase) {
    version_idproperty_ui_data(strip.prop);
    if (strip.type == STRIP_TYPE_META) {
      do_versions_idproperty_seq_recursive(&strip.seqbase);
    }
  }
}

/**
 * Set soft limit flag on every IDProperty ui data, see: !151714
 */
static void do_versions_idproperty_ui_data(Main *bmain)
{
  ID *id;
  FOREACH_MAIN_ID_BEGIN (bmain, id) {
    IDProperty *idprop_group = IDP_GetProperties(id);
    version_idproperty_ui_data(idprop_group);
  }
  FOREACH_MAIN_ID_END;

  /* Armature bones and bone collections. */
  for (bArmature &armature : bmain->armatures) {
    for (EditBone &ebone : *armature.edbo) {
      version_idproperty_ui_data(ebone.prop);
    }
    for (Bone &bone : armature.bonebase) {
      do_versions_idproperty_bones_recursive(&bone);
    }
    for (BoneCollection *bcoll : armature.collections_span()) {
      version_idproperty_ui_data(bcoll->prop);
    }
  }

  /* Nodes and node sockets. */
  for (bNodeTree &ntree : bmain->nodetrees) {
    for (bNode &node : ntree.nodes) {
      version_idproperty_ui_data(node.prop);
    }
    for (bNodeSocket &socket : ntree.inputs_legacy) {
      version_idproperty_ui_data(socket.prop);
    }
    for (bNodeSocket &socket : ntree.outputs_legacy) {
      version_idproperty_ui_data(socket.prop);
    }
  }

  for (Object &ob : bmain->objects) {
    /* The UI data from exposed node modifier properties is just copied from the corresponding node
     * group, but the copying only runs when necessary, so we still need to version data here. */
    for (ModifierData &md : ob.modifiers) {
      if (md.type == eModifierType_Nodes) {
        NodesModifierData *nmd = reinterpret_cast<NodesModifierData *>(&md);
        version_idproperty_ui_data(nmd->settings_legacy.properties);
      }
    }

    /* Object post bones. */
    if (ob.type == OB_ARMATURE && ob.pose != nullptr) {
      for (bPoseChannel &pchan : ob.pose->chanbase) {
        version_idproperty_ui_data(pchan.prop);
      }
    }
  }

  /* Sequences. */
  for (Scene &scene : bmain->scenes) {
    if (scene.ed != nullptr) {
      do_versions_idproperty_seq_recursive(&scene.ed->seqbase);
    }
  }
}

void blo_do_versions_504(FileData * /*fd*/, Library * /*lib*/, Main *bmain)
{
  /* Disable "Set Background Value" input to keep old behavior of Deactivate Voxels node. */
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 1)) {
    for (bNodeTree &tree : bmain->nodetrees) {
      if (tree.type != NTREE_GEOMETRY) {
        continue;
      }
      for (bNode &node : tree.nodes) {
        if (STREQ(node.idname, "GeometryNodeGridDeactivateVoxels")) {
          if (!bke::node_find_socket(node, SOCK_IN, "Set Background Value"_ustr)) {
            bNodeSocket &input = version_node_add_socket(
                tree, node, SOCK_IN, "NodeSocketBool", "Set Background Value");
            input.default_value_typed<bNodeSocketValueBoolean>()->value = false;
          }
        }
      }
    }
  }

  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 2)) {
    for (Mesh &mesh : bmain->meshes) {
      if (mesh.radial_symmetry[0] > 1 || mesh.radial_symmetry[1] > 1 ||
          mesh.radial_symmetry[2] > 1)
      {
        mesh.symmetry |= ME_SYMMETRY_RADIAL;
      }
    }
  }

  /* Tip roundness was added to many brush types in 5.4. Some brushes of these types
   * saved before this change stored a meaningless tip_roundness.*/
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 3)) {
    for (Brush &brush : bmain->brushes) {
      if (!(brush.ob_mode & OB_MODE_SCULPT)) {
        continue;
      }
      if (ELEM(brush.sculpt_brush_type,
               SCULPT_BRUSH_TYPE_BLOB,
               SCULPT_BRUSH_TYPE_CLAY,
               SCULPT_BRUSH_TYPE_CREASE,
               SCULPT_BRUSH_TYPE_DRAW,
               SCULPT_BRUSH_TYPE_DRAW_SHARP,
               SCULPT_BRUSH_TYPE_GRAB,
               SCULPT_BRUSH_TYPE_INFLATE,
               SCULPT_BRUSH_TYPE_LAYER,
               SCULPT_BRUSH_TYPE_NUDGE,
               SCULPT_BRUSH_TYPE_PINCH,
               SCULPT_BRUSH_TYPE_PLANE,
               SCULPT_BRUSH_TYPE_SCENE_PROJECT,
               SCULPT_BRUSH_TYPE_SLIDE_RELAX,
               SCULPT_BRUSH_TYPE_SMOOTH,
               SCULPT_BRUSH_TYPE_THUMB))
      {
        brush.tip_roundness = 1.0f;
        brush.tip_scale_x = 1.0f;
      }
    }
  }

  /* Default initialize proxy options.*/
  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 4)) {
    for (Scene &scene : bmain->scenes) {
      scene.r.compositor_proxy_preview_scale = 50;
    }
  }

  if (!MAIN_VERSION_FILE_ATLEAST(bmain, 504, 7)) {
    do_versions_idproperty_ui_data(bmain);
  }
  /**
   * Always bump subversion in BKE_blender_version.h when adding versioning
   * code here, and wrap it inside a MAIN_VERSION_FILE_ATLEAST check.
   *
   * \note Keep this message at the bottom of the function.
   */
}

}  // namespace blender
