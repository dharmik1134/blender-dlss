/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup spfile
 */

#include "BLI_path_utils.hh"
#include "BLI_rect.hh"
#include "BLI_string.hh"
#include "BLI_string_ref.hh"

#include <string>

#include "BKE_blendfile.hh"
#include "BKE_virtual_file_system.hh"

#include "DNA_screen_types.h"

#include "ED_fileselect.hh"

#include "file_intern.hh"

namespace blender {

void file_tile_boundbox(const ARegion *region, FileLayout *layout, const int file, rcti *r_bounds)
{
  int xmin, ymax;

  ED_fileselect_layout_tilepos(layout, file, &xmin, &ymax);
  ymax = int(region->v2d.tot.ymax) - ymax; /* real, view space ymax */
  BLI_rcti_init(r_bounds,
                xmin,
                xmin + layout->tile_w + layout->tile_border_x,
                ymax - layout->tile_h - layout->tile_border_y,
                ymax);
}

void file_path_to_ui_path(const char *path, MutableCStr r_path)
{
  char tmp_path[FILE_MAX_LIBEXTRA];
  STRNCPY(tmp_path, path);
  BLI_path_slash_rstrip(tmp_path);
  STRNCPY(r_path, BKE_blendfile_extension_check(tmp_path) ? tmp_path : path);
}

bool file_path_is_url(StringRef path)
{
  return path.startswith("http://") || path.startswith("https://") || path.startswith("file:");
}

bool file_path_join_dir(char *dst, size_t dst_size, const char *dir, const char *name)
{
  if (!file_path_is_url(dir)) {
    BLI_path_join(MutableCStr(dst, dst_size), dir, name);
    return true;
  }

  vfs::Result<vfs::Entry> entry = vfs::entry_from_user_path(dir);
  if (!entry.success || !entry.value.has_value()) {
    return false;
  }
  vfs::Result<vfs::Entry> child = entry.value->join_relative(name);
  if (!child.success || !child.value.has_value()) {
    return false;
  }
  const std::string path = vfs::path_to_ui_string(*child.value);
  if (path.size() >= dst_size) {
    return false;
  }
  BLI_strncpy(dst, path.c_str(), dst_size);
  return true;
}

}  // namespace blender
