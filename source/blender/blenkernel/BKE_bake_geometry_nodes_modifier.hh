/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#pragma once

#include <variant>

#include "BLI_mutex.hh"
#include "BLI_set.hh"
#include "BLI_sub_frame.hh"

#include "BKE_bake_items_paths.hh"
#include "BKE_bake_items_serialize.hh"
#include "BKE_bake_values.hh"
#include "BKE_geometry_set.hh"

#include "DNA_modifier_types.h"

namespace blender {

struct NodesModifierData;
struct Main;
struct Object;
struct Scene;

namespace bke::bake {

enum class CacheStatus {
  /** The cache is up-to-date with the inputs. */
  Valid,
  /**
   * Nodes or input values have changed since the cache was created, i.e. the output would be
   * different if the simulation was run again.
   */
  Invalid,
  /** The cache has been baked and will not be invalidated by changing inputs. */
  Baked,
};

/**
 * Stores the state for a specific frame.
 */
struct FrameCache {
  SubFrame frame;
  BakeValues values;
  /**
   * Used when the baked data is loaded lazily. The meta data either has to be loaded from a file
   * or from an in-memory buffer.
   */
  std::optional<std::variant<std::string, Span<std::byte>>> meta_data_source;
};

/**
 * Stores the state after the previous simulation step. This is only used, when the frame-cache is
 * not used.
 */
struct PrevCache {
  BakeValues values;
  SubFrame frame;
};

/**
 * Baked data that corresponds to either a Simulation Output or Bake node.
 */
struct NodeBakeCache {
  /** All cached frames sorted by frame. */
  Vector<std::unique_ptr<FrameCache>> frames;

  /** Loads blob data from memory when the bake is packed. */
  std::unique_ptr<MemoryBlobReader> memory_blob_reader;
  /** Where to load blobs from disk when loading the baked data lazily from disk. */
  std::optional<std::string> blobs_dir;

  /** Used to avoid reading blobs multiple times for different frames. */
  std::unique_ptr<BlobReadSharing> blob_sharing;
  /** Used to avoid checking if a bake exists many times. */
  bool failed_finding_bake = false;

  /** Range spanning from the first to the last baked frame. */
  IndexRange frame_range() const;

  void reset();
};

struct TextExportFormat {};

struct OBJExportFormat {
  /** Method used to reference paths. Equivalent of bpy_extras.io_utils.path_reference_mode. */
  enum class PathReferenceMode {
    /** Use relative paths with subdirectories only. */
    Auto,
    /** Always write absolute paths. */
    Absolute,
    /** Write relative paths where possible. */
    Relative,
    /** Match absolute/relative setting with input path. */
    Match,
    /** Filename only. */
    Strip,
    /** Copy the file to the destination path. */
    Copy,
  };

  /* Geometry Transform options. */
  math::AxisSigned forward_axis = math::AxisSigned::Z_NEG;
  math::AxisSigned up_axis = math::AxisSigned::Y_POS;
  float global_scale = 1.0f;
  /* File Write Options. */
  bool export_uv = true;
  bool export_normals = true;
  bool export_colors = false;
  bool export_materials = true;
  bool export_triangulated_mesh = false;
  PathReferenceMode path_mode = PathReferenceMode::Auto;
  bool export_pbr_extensions = false;
  /* Grouping options. */
  bool export_object_groups = false;
  bool export_material_groups = false;
  bool export_vertex_groups = false;
  /* Calculate smooth groups from sharp edges. */
  bool export_smooth_groups = false;
  /* Create bitflags instead of the default "0"/"1" group IDs. */
  bool smooth_groups_bitflags = false;
};

/**
 * Exported data that corresponds to an export node.
 */
struct NodeExportCache {
  using Format = std::variant<TextExportFormat, OBJExportFormat>;

  struct Frame {
    SubFrame frame;
    std::string path;
    bke::SocketValueVariant data;
    Format format;
  };

  std::unique_ptr<Frame> current_frame;

  void reset();
};

struct SimulationNodeCache {
  NodeBakeCache bake;

  CacheStatus cache_status = CacheStatus::Valid;

  /** Previous simulation state when only that is stored (instead of the state for every frame). */
  std::optional<PrevCache> prev_cache;

  void reset();
};

struct BakeNodeCache {
  NodeBakeCache bake;

  void reset();
};

struct ExportNodeCache {
  NodeExportCache export_cache;

  void reset();
};

// TODO Should be outside of "bake" namespace
struct ModifierCache {
  mutable Mutex mutex;
  /**
   * Set of nested node IDs (see #bNestedNodeRef) that are expected to be baked in the next
   * evaluation. This is filled and cleared by the bake operator.
   */
  Set<int> requested_bakes;
  /**
   * Set of nested node IDs (see #bNestedNodeRef) that is expected to be exported in the next
   * evaluation. This is filled and cleared by the export operator.
   */
  Set<int> requested_exports;
  Map<int, std::unique_ptr<SimulationNodeCache>> simulation_cache_by_id;
  Map<int, std::unique_ptr<BakeNodeCache>> bake_cache_by_id;
  Map<int, std::unique_ptr<ExportNodeCache>> export_cache_by_id;

  SimulationNodeCache *get_simulation_node_cache(const int id);
  BakeNodeCache *get_bake_node_cache(const int id);
  NodeBakeCache *get_node_bake_cache(const int id);

  ExportNodeCache *get_export_node_cache(const int id);
  NodeExportCache *get_node_export_cache(const int id);

  void reset_cache(int id);
};

/**
 * Reset all simulation caches in the scene, for use when some fundamental change made them
 * impossible to reuse.
 */
void scene_simulation_states_reset(Scene &scene);

std::optional<NodesModifierBakeTarget> get_node_bake_target(const Object &object,
                                                            const NodesModifierData &nmd,
                                                            int node_id);
std::optional<BakePath> get_node_bake_path(const Main &bmain,
                                           const Object &object,
                                           const NodesModifierData &nmd,
                                           int node_id);
std::optional<IndexRange> get_node_bake_frame_range(const Scene &scene,
                                                    const Object &object,
                                                    const NodesModifierData &nmd,
                                                    int node_id);
std::optional<std::string> get_modifier_bake_path(const Main &bmain,
                                                  const Object &object,
                                                  const NodesModifierData &nmd);

/**
 * Get default directory for baking modifier to disk.
 */
std::string get_default_modifier_bake_directory(const Main &bmain,
                                                const Object &object,
                                                const NodesModifierData &nmd);
std::string get_default_node_bake_directory(const Main &bmain,
                                            const Object &object,
                                            const NodesModifierData &nmd,
                                            int node_id);

}  // namespace bke::bake
}  // namespace blender
