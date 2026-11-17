/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup nodes
 */

#pragma once

#include "BLI_mutex.hh"
#include "BLI_sub_frame.hh"

#include "BKE_main.hh"
#include "BKE_node_socket_value.hh"

namespace blender::nodes {

class NodeDataExporter {
 public:
  virtual ~NodeDataExporter() = default;

  virtual bool export_frame(const StringRefNull filepath,
                            const bke::SocketValueVariant &data,
                            const Main *bmain,
                            ReportList *reports,
                            std::string &error_message) const = 0;
};

/**
 * Exported data that corresponds to an export node.
 */
struct NodeExportCache {
  struct Frame {
    SubFrame frame;
    std::string path;
    bke::SocketValueVariant data;
    std::unique_ptr<NodeDataExporter> exporter;
  };

  std::unique_ptr<Frame> current_frame;

  void reset();
};

struct ExportNodeCache {
  NodeExportCache export_cache;

  void reset();
};

struct ExportCache {
  mutable Mutex mutex;
  /**
   * Set of nested node IDs (see #bNestedNodeRef) that is expected to be exported in the next
   * evaluation. This is filled and cleared by the export operator.
   */
  Set<int> requested_exports;
  Map<int, std::unique_ptr<ExportNodeCache>> export_cache_by_id;

  ExportNodeCache *get_export_node_cache(const int id);
  NodeExportCache *get_node_export_cache(const int id);

  void reset_cache(int id);
};

}  // namespace blender::nodes
