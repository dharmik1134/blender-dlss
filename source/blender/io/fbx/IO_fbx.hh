/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup fbx
 */

#pragma once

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

struct FBXExportParams {
  char filepath[FILE_MAX] = "";          /* Full path to the destination file. */
  char collection[MAX_ID_NAME - 2] = ""; /* Used for collection exports. */
  bool ascii_format = false;
  bool selected_objects_only = false;
  bool visible_objects_only = true;

  eFBXSmoothingMode smoothing = eFBXSmoothingMode::Normals;
  bool apply_modifiers = true;
  bool export_tangents = false;
  bool export_loose_edges = false;
  bool triangulate_meshes = false;

  eEvaluationMode evaluation_mode = DAG_EVAL_RENDER;
  eFBXVertexColorMode vertex_colors = eFBXVertexColorMode::sRGB;
  ReportList *reports = nullptr;

  // clang-format off
  /*
  ================ Proposed FBX:
  General: [expanded]
    Format        ASCII             OFF     Matches PLY, STL
    Include       Selection Only    OFF     Matches Alembic, OBJ, PLY, STL (FBX/glTF names "Limit To: Selected Objects")
                  Visible Only      OFF     Matches Alembic, USD (FBX/glTF names "Limit To: Visible Objects")
    Evaluation    [*Render*, Viewport]      {Alembic "Settings", OBJ "Properties", USD "Use Settings for"}
  Geometry: [expanded]
    Vertex Colors [None, *sRGB*, Linear]    Matches FBX, Note: effectively "Prioritize Active Color" from FBX always on



  ================ FBX:
    Path Mode     Auto [Absolute, Relative, Match, Strip, Copy]
    Batch Mode    Off  [Scene, Collection, Scene Collections, Active Scene Collections] - non-Off disables Limit To options below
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
                  Visible Only      ON
                  Animation         OFF
    Blender Data  Custom Properties ON
                  Blender Names     ON
                  Allow Unicode     OFF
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
                    Merge Quads     Shortest Diagonal
                    Polygons        Beauty
    Subdivision   Best Match [Ignore, Tessellate]
  Rigging: COLLAPSED
                  Shape Keys        ON
                  Armatures         ON
                  Only Deform Bones OFF
  Materials: ON, COLLAPSED
                  USD Preview Surface ON
                  MaterialX Network OFF
    Export Textures "New Path"
                  Overwrite Textures  OFF
    USDZ Texture Size: Keep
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
    Properties    Viewport [Render]
  Grouping: EXPANDED
                  Object Groups       OFF
                  Material Groups     OFF
                  Vertex Groups       OFF
                  Smooth Groups       OFF
  Materials: ON, EXPANDED
                  PBR Extensions      OFF
    Path Mode     Auto [Absolute, Relative, Match, Strip, Copy]
  Animation: OFF, COLLAPSED
    Frame Start   1
    Frame End     250

  ================ glTF:
    Format        glTF Binary (.glb)
    Copyright     ""
                  Remember Export Settings OFF
  Include: COLLAPSED
    Limit To      Selected Objects    OFF
                  Visible Objects     OFF
                  Renderable Objects  OFF
                  Active Collection   OFF
                  Active Scene        OFF
    Data          Custom Properties   OFF
                  Cameras             OFF
                  Punctual Lights     OFF
  Transform: COLLAPSED
                  +Y Up               ON
  Data: COLLAPSED
    Scene Graph: COLLAPSED
                  Geometry Nodes Instances OFF
                  GPU Instances       OFF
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
                  Shared Accessors    OFF
      Vertex Colors: EXPANDED
        Use Vertex Color: Material [Active, Name, None]
                  Export All Vertex Colors ON
                  Export Active Vertex Color When No Material ON
    Material: COLLAPSED
      Materials   Export [Placeholder, Viewport, No Export]
      Images      Automatic [JPEG, WebP, None]
                  Create WebP         OFF
                  WebP Fallback       OFF
      Unused Textures & Images: EXPANDED
                  Unused Images       OFF
                  Prepare Unused Textures OFF
    Shape Keys: ON, COLLAPSED
                  Shape Key Normals   ON
                  Shape Key Tangents  OFF
      Optimize Shape Keys: EXPANDED
                  Use Spare Accessor If Better ON
                  Omitting Sparse Accessor If Data Is Empty OFF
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
    Compression: OFF, COLLAPSED
                  [TBD, lots of settings]
  Animation: ON, COLLAPSED
                  [TBD, lots of settings]
  */
  // clang-format on
};

void FBX_import(bContext *C, const FBXImportParams &params);
void FBX_export(bContext *C, const FBXExportParams &params);

}  // namespace blender
