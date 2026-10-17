/* SPDX-FileCopyrightText: 2011-2022 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "DNA_image_types.h"

#include "scene/image_loader.h"
#include "scene/image_vdb.h"

#include "util/types.h"

struct Image;
struct ImageUser;

CCL_NAMESPACE_BEGIN

class BlenderImageLoader : public ImageLoader {
 public:
  BlenderImageLoader(blender::Image *b_image,
                     blender::ImageUser *b_iuser,
                     const int frame,
                     const int tile_number,
                     const bool is_preview_render);

  bool load_metadata(ImageMetaData &metadata,
                     const ImageLoaderParams &params,
                     Progress &progress) override;
  bool load_pixels(const ImageMetaData &metadata, void *pixels) override;
  string name() const override;
  bool equals(const ImageLoader &other) const override;

  int get_tile_number() const override;

  blender::Image *b_image;
  blender::ImageUser b_iuser;
  bool free_cache;
  uint64_t cached_update_count;
  string image_name;

  /* Identity of the packed file contents, used to share one texture between different image
   * datablocks that pack the same file (common with duplicated appended assets). Zero when the
   * image is not a plain, unmodified single packed file, and always on platforms other than
   * macOS. */
  uint64_t packed_size = 0;
  uint64_t packed_hash = 0;

 private:
  bool load_metadata_from_packed_header(ImageMetaData &metadata);
};

CCL_NAMESPACE_END
