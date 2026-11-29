/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

#include "BLI_enum_flags.hh"
#include "BLI_path_utils.hh"

#include "DEG_depsgraph.hh"

#include "DNA_ID.h"

#include "IO_orientation.hh"

namespace blender {

struct Mesh;
struct bContext;
struct ReportList;

/**
 * Behavior when the name of an imported material
 * conflicts with an existing material.
 */
enum class eFBXMtlNameCollisionMode {
  MakeUnique = 0,
  ReferenceExisting = 1,
};

enum class eFBXVertexColorMode {
  None = 0,
  sRGB = 1,
  Linear = 2,
};

struct FBXImportParams {
  char filepath[FILE_MAX] = "";
  float global_scale = 1.0f;
  eFBXMtlNameCollisionMode mtl_name_collision_mode = eFBXMtlNameCollisionMode::MakeUnique;
  eFBXVertexColorMode vertex_colors = eFBXVertexColorMode::sRGB;
  bool validate_meshes = true;
  bool use_custom_normals = true;
  bool import_subdivision = false;
  bool use_custom_props = true;
  bool props_enum_as_string = true;
  bool ignore_leaf_bones = false;
  bool auto_bone_orientation = false;

  bool use_anim = true;
  float anim_offset = 1.0f;

  ReportList *reports = nullptr;
};

enum class eFBXSmoothingMode {
  Normals = 0,
  Face = 1,
  Edge = 2,
  SmoothingGroup = 3,
};

enum class eFBXTextureMode {
  Relative = 0,
  Absolute = 1,
  Copy = 2,
  Embed = 3,
};

enum class eFBXObjectTypes {
  None = 0,
  Mesh = 1 << 0,
  Armature = 1 << 1,
  Light = 1 << 2,
  Camera = 1 << 3,
  Empty = 1 << 4,
  Other = 1 << 5,
  All = Mesh | Armature | Light | Camera | Empty | Other,
};
ENUM_OPERATORS(eFBXObjectTypes)

enum class eFBXAnimationMode {
  Scene = 0,
  Actions = 1,
};

struct FBXExportParams {
  char filepath[FILE_MAX] = "";          /* Full path to the destination file. */
  char collection[MAX_ID_NAME - 2] = ""; /* Used for collection exports. */
  bool ascii_format = false;
  bool selected_objects_only = false;
  bool visible_objects_only = true;
  bool export_custom_properties = true;
  eFBXObjectTypes object_types = eFBXObjectTypes::All;

  eIOAxis forward_axis = IO_AXIS_NEGATIVE_Z;
  eIOAxis up_axis = IO_AXIS_Y;
  float global_scale = 1.0f;
  bool bake_axis_conversion = false;

  bool export_animation = true;
  eFBXAnimationMode animation_mode = eFBXAnimationMode::Scene;
  bool animation_slide_to_zero = true; /* Actions mode only. */
  float animation_frame_step = 1.0f;

  eFBXSmoothingMode smoothing = eFBXSmoothingMode::Normals;
  bool apply_modifiers = true;
  bool export_tangents = false;
  bool export_loose_edges = false;
  bool triangulate_meshes = false;
  eFBXTextureMode texture_mode = eFBXTextureMode::Relative;

  bool only_deform_bones = false;
  bool add_leaf_bones = true;

  eEvaluationMode evaluation_mode = DAG_EVAL_VIEWPORT;
  eFBXVertexColorMode vertex_colors = eFBXVertexColorMode::sRGB;
  ReportList *reports = nullptr;

  // clang-format off
  /*
  ================ FBX (C++):
  General: [expanded]
    Format        ASCII             OFF     Matches PLY, STL
    Texture Mode  Relative [Absolute, Copy, Embed]
    Include       Selection Only    OFF     Matches Alembic, OBJ, PLY, STL (FBX/glTF names "Limit To: Selected Objects")
                  Visible Only      ON      Note: USD/Alembic has removed it in 7c75651b, should we keep it?
    Custom Properties ON                    Matches USD and Alembic
    Types         Mesh, Armature, Light, Camera, Empty, Other
    Evaluation    [Render, *Viewport*]      Defaults to Viewport since Python exporter was always viewport
  Transform: [expanded]
    Scale         1.00
    Forward       -Z
    Up            Y
                  Bake Axis Conversion OFF
  Geometry: [expanded]
    Smoothing     Normals Only [Face, Edge, Smoothing Groups]
                  Apply Modifiers   ON
                  Loose Edges       OFF
                  Triangulate Faces OFF
                  Tangent Space     OFF
    Vertex Colors [None, *sRGB*, Linear]    Matches FBX, Note: effectively "Prioritize Active Color" from FBX always on
  Armature: [expanded]
                  Only Deform Bones OFF     Matches FBX
                  Add Leaf Bones    ON      Matches FBX
  Animation: ON, COLLAPSED
    Mode          Scene [Actions]
                  Start at Zero     ON      Actions mode only, matches Python exporter
    Sampling Rate 1.00



  ================ FBX (Python):
    Path Mode     Auto [Absolute, Relative, Match, Strip, Copy]
                  Embed Textures    OFF     Copy path mode only
    Batch Mode    Off  [Scene, Collection, Scene Collections, Active Scene Collections] - non-Off disables Limit To options below
                  Batch Own Dir     ON      File browser only, beside Batch Mode
  Include: EXPANDED
    Limit To      Selected Objects  OFF
                  Visible Objects   OFF
                  Active Collection OFF
    Object Types  Empty             ON
                  Camera            ON
                  Lamp              ON
                  Armature          ON
                  Mesh              ON
                  Other             ON
                  Custom Properties OFF
  Transform: EXPANDED
    Scale         1.00
    Apply Scalings "All Local" [FBX Units Scale, FBX Custom Scale, FBX All]
    Forward       -Z Forward
    Up            Y Up
                  Apply Unit        ON
                  Use Space Transform ON
                  Apply Transform   OFF [warning icon]
  Geometry: COLLAPSED
    Smoothing     Normals Only [Face, Edge, Smoothing Groups]
                  Export Subdivision Surface OFF
                  Apply Modifiers   ON
                  Loose Edges       OFF
                  Triangulate Faces OFF
                  Tangent Space     OFF
    Vertex Colors sRGB [None, Linear]
                  Prioritize Active Color OFF
  Armature: COLLAPSED
    Primary Bone Axis: Y Axis
    Secondary Bone Axis: X Axis
    Armature FBXNode Type: Null [Root, Limb Node]
                  Only Deform Bones OFF
                  Add Leaf Bones    ON
  Animation: ON, COLLAPSED
                  Key All Bones     ON
                  NLA Strips        ON
                  All Actions       ON
                  Force Start/End Keying  ON
    Sampling Rate 1.00
    Simplify      1.00


  ================ USD:
  General: EXPANDED
    Include       Selection Only    OFF
                  Animation         OFF
    Blender Data  Custom Properties ON
                  Blender Names     ON
                  Allow Unicode     ON
    File Refs     Relative Paths    ON
                  Convert Orientat  OFF
                    Forward Axis    -Z
                    Up Axis         Y
    Units         Meters [m, km, cm, mm, in, ft, yd, custom]
                    Custom: Meters Per Unit 1.000
    Xform Ops     "Translate, Rotate, Scale" ["Translate, Orient, Scale", "Matrix"]
    Use Settings For: Render [Viewport]
  Object Types: EXPANDED
                  Meshes            ON
                  Lights            ON
                  World Dome Light  ON
                  Cameras           ON
                  Curves            ON
                  Point Clouds      ON
                  Volumes           ON
                  Hair              OFF
  Geometry: EXPANDED
                  UV Maps           ON
                  Rename UV Maps    ON
                  Normals           ON
                  Merge parent Xform OFF
                  Triangulate Meshes OFF
                    Method Quads    Shortest Diagonal
                    Polygons        Beauty
    Subdivision   Best Match [Ignore, Tessellate]
  Rigging: COLLAPSED
                  Shape Keys        ON
                  Armatures         ON
                  Only Deform Bones OFF
  Materials: ON, COLLAPSED
                  USD Preview Surface ON
    Export Textures "New Path" [Keep, Preserve]
                  Overwrite Textures  OFF
  Experimental: COLLAPSED
                  Instancing          OFF

  ================ OBJ:
  General: EXPANDED
    Include       Selection Only      OFF
    Scale         1.000
    Forward Axis  -Z
    Up Axis       Y
  Geometry: EXPANDED
                  UV Coordinates      ON
                  Normals             ON
                  Colors              OFF
                  Curves as NURBS     OFF
                  Triangulated Mesh   OFF
                  Apply Modifiers     ON
                  Apply Transform     ON
    Properties    Viewport [Render]
  Grouping: EXPANDED
                  Object Groups       OFF
                  Material Groups     OFF
                  Vertex Groups       OFF
                  Smooth Groups       OFF
                    Smooth Group Bitflags OFF
  Materials: ON, EXPANDED
                  PBR Extensions      OFF
    Path Mode     Auto [Absolute, Relative, Match, Strip, Copy]
  Animation: OFF, COLLAPSED
    Frame Start   Scene start frame
    End           Scene end frame

  ================ glTF:
    Format        glTF Binary (.glb)
    Copyright     ""
                  Remember Export Settings OFF
  Include: COLLAPSED
    Limit To      Selected Objects    OFF
                  Visible Objects     OFF
                  Renderable Objects  OFF
                  Active Collection   OFF
                    Include Nested Collections ON
                  Active Scene        OFF
    Data          Custom Properties   OFF
                  Cameras             OFF
                  Punctual Lights     OFF
  Transform: COLLAPSED
                  +Y Up               ON
  Data: COLLAPSED
    Scene Graph: COLLAPSED
                  Geometry Nodes Instances OFF
                  Flatten Object Hierarchy OFF
                  Full Collection Hierarchy OFF
    Mesh: COLLAPSED
                  Apply Modifiers     OFF
                  UVs                 ON
                  Normals             ON
                  Tangents            OFF
                  Attributes          OFF
                  Loose Edges         OFF
                  Loose Points        OFF
      Vertex Colors: COLLAPSED
        Use Vertex Color: Material [Active, Name, None]
                  Export All Vertex Colors ON
                  Export Active Vertex Color When No Material ON
    Material: COLLAPSED
      Materials   Export [Placeholder, Viewport, No Export]
      Images      Automatic [JPEG, WebP, None]
    Shape Keys: ON, COLLAPSED
                  Shape Key Normals   ON
                  Shape Key Tangents  OFF
    Armature: COLLAPSED
                  Use Rest Position Armature ON
                  Export Deformation Bones Only OFF
                  Remove Armature Object  OFF
                  Flatten Bone Hierarchy  OFF
                  Add Leaf Bones          OFF
    Skinning: ON, COLLAPSED
      Bone Influences: 4
                  Include All Bone Influences OFF
    Lighting: COLLAPSED
      Lighting Mode: Standard [Unitless, Raw]
  Animation: ON, COLLAPSED
    Animation Mode Actions [Active actions merged, Broadcast actions, NLA Tracks, Scene]
                    Merged Animation Name "Animation"     Active actions merged only
    Bake & Merge: EXPANDED
                  Bake All Objects Animations OFF
                  Split Animation by Object ON            Scene mode only
      Merge Animation Actions [NLA Track Names, No Merge]
    Rest & Ranges: COLLAPSED
                  Use Current Frame as Object Rest Transformations OFF
                  Limit to Playback Range OFF
                  Set All glTF Animation Starting at 0 OFF
      Negative Frames Slide [Crop]
    Armature: COLLAPSED
                  Export all Armature Actions ON
                  Reset Pose Bones Between Actions ON
    Shape Keys Animation: ON, COLLAPSED
                  Reset Shape Keys Between Actions ON
    Sampling Animations: ON, COLLAPSED
      Sampling Rate 1
      Sampling Interpolation Fallback Linear [Step]
    Optimize Animations: COLLAPSED
                  Optimize Animation Size ON
                  Force Keeping Channels for Bones ON
                  Force Keeping Channel for Objects OFF
  */
  // clang-format on
};

void FBX_import(bContext *C, const FBXImportParams &params);
void FBX_export(bContext *C, const FBXExportParams &params);

}  // namespace blender
