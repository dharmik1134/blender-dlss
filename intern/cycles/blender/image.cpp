/* SPDX-FileCopyrightText: 2011-2022 Blender Foundation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#include <algorithm>

#include "DNA_image_types.h"

#include "DNA_packedFile_types.h"

#include "IMB_colormanagement.hh"
#include "IMB_imbuf_types.hh"

#include "BKE_image.hh"

#include "xxhash.h"

#include "blender/image.h"
#include "blender/session.h"

#include "util/half.h"
#include "util/types_float4.h"

CCL_NAMESPACE_BEGIN

/* Packed Images */

/* The packed file of a plain single-view, non-tiled image that has not been modified in memory,
 * or null otherwise. Only for such images do the packed bytes fully define the pixels. */
static const blender::PackedFile *image_single_packed_file(blender::Image *b_image)
{
  if (b_image->source != blender::IMA_SRC_FILE || (b_image->flag & blender::IMA_USE_VIEWS) ||
      !b_image->packedfiles.is_single() || BKE_image_is_dirty(b_image))
  {
    return nullptr;
  }
  const blender::PackedFile *pf = b_image->packedfiles.first()->packedfile;
  if (pf == nullptr || pf->data == nullptr || pf->size <= 0) {
    return nullptr;
  }
  return pf;
}

BlenderImageLoader::BlenderImageLoader(blender::Image *b_image,
                                       blender::ImageUser *b_iuser,
                                       const int frame,
                                       const int tile_number,
                                       const bool is_preview_render)
    : b_image(b_image),
      b_iuser(*b_iuser),
      /* Don't free cache for preview render to avoid race condition from #93560, to be fixed
       * properly later as we are close to release. */
      free_cache(!is_preview_render && !BKE_image_has_loaded_ibuf(b_image)),
      cached_update_count(b_image->runtime->update_count)
{
  this->b_iuser.framenr = frame;
  if (b_image->source != blender::IMA_SRC_TILED) {
    /* Image sequences currently not supported by this image loader. */
    assert(b_image->source != blender::IMA_SRC_SEQUENCE);
  }
  else {
    /* Set UDIM tile, each can have different resolution. */
    this->b_iuser.tile = tile_number;
  }

  image_name = b_image->id.name + 2;

#ifdef __APPLE__
  if (const blender::PackedFile *pf = image_single_packed_file(b_image)) {
    /* Hashing is fast compared to decoding, and only done for images of synced shaders. */
    packed_size = uint64_t(pf->size);
    packed_hash = XXH3_64bits(pf->data, size_t(pf->size));
  }
#endif
}

/* Read width, height and channel layout from a packed PNG or 8-bit JPEG header, matching what
 * ImBuf will produce when decoding it. This avoids decoding every packed image during shader
 * compilation just to know its size, which keeps all decoded images in memory at once. */
static bool packed_header_info(
    const uchar *data, const size_t size, int &r_width, int &r_height, bool &r_grayscale)
{
  auto be32 = [](const uchar *p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) |
           uint32_t(p[3]);
  };

  static const uchar png_signature[8] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1A, '\n'};
  if (size >= 33 && memcmp(data, png_signature, 8) == 0 && memcmp(data + 12, "IHDR", 4) == 0) {
    r_width = int(be32(data + 16));
    r_height = int(be32(data + 20));
    const int bit_depth = data[24];
    const int color_type = data[25];
    /* 16-bit images decode to float buffers, let the regular path handle those. */
    if (bit_depth > 8 || r_width <= 0 || r_height <= 0) {
      return false;
    }
    /* Grayscale without transparency decodes to a single channel image. Scan the chunks before
     * the image data for a tRNS chunk, which adds alpha. */
    r_grayscale = false;
    if (color_type == 0) {
      r_grayscale = true;
      size_t offset = 8;
      while (offset + 8 <= size) {
        const uint32_t length = be32(data + offset);
        const uchar *type = data + offset + 4;
        if (memcmp(type, "IDAT", 4) == 0 || memcmp(type, "IEND", 4) == 0) {
          break;
        }
        if (memcmp(type, "tRNS", 4) == 0) {
          r_grayscale = false;
          break;
        }
        offset += size_t(length) + 12;
      }
    }
    return true;
  }

  if (size >= 4 && data[0] == 0xFF && data[1] == 0xD8) {
    size_t offset = 2;
    while (offset + 4 <= size) {
      if (data[offset] != 0xFF) {
        return false;
      }
      const uchar marker = data[offset + 1];
      if (marker == 0xFF) {
        offset++;
        continue;
      }
      if (marker == 0xD8 || marker == 0x01 || (marker >= 0xD0 && marker <= 0xD7)) {
        offset += 2;
        continue;
      }
      const size_t length = (size_t(data[offset + 2]) << 8) | data[offset + 3];
      /* Start of frame markers, excluding DHT, JPG and DAC. */
      if (marker >= 0xC0 && marker <= 0xCF && marker != 0xC4 && marker != 0xC8 && marker != 0xCC) {
        if (offset + 9 > size || data[offset + 4] != 8) {
          return false;
        }
        r_height = (int(data[offset + 5]) << 8) | data[offset + 6];
        r_width = (int(data[offset + 7]) << 8) | data[offset + 8];
        r_grayscale = false;
        return r_width > 0 && r_height > 0;
      }
      if (marker == 0xDA || marker == 0xD9) {
        return false;
      }
      offset += 2 + length;
    }
  }

  return false;
}

bool BlenderImageLoader::load_metadata_from_packed_header(ImageMetaData &metadata)
{
  /* Already decoded images are cheap to query directly. */
  if (packed_size == 0 || BKE_image_has_loaded_ibuf(b_image)) {
    return false;
  }
  const blender::PackedFile *pf = image_single_packed_file(b_image);
  const char *colorspace = b_image->colorspace_settings.name;
  if (pf == nullptr || uint64_t(pf->size) != packed_size ||
      blender::IMB_colormanagement_space_get_named(colorspace) == nullptr)
  {
    return false;
  }

  int width = 0;
  int height = 0;
  bool grayscale = false;
  if (!packed_header_info(
          static_cast<const uchar *>(pf->data), size_t(pf->size), width, height, grayscale))
  {
    return false;
  }

  metadata.width = width;
  metadata.height = height;
  metadata.channels = grayscale ? 1 : 4;
  metadata.type = grayscale ? IMAGE_DATA_TYPE_BYTE : IMAGE_DATA_TYPE_BYTE4;
  metadata.is_unassociated_alpha = true;
  metadata.colorspace = blender::IMB_colormanagement_space_name_is_data(colorspace) ?
                            u_colorspace_data :
                            ustring(colorspace);
  return true;
}

bool BlenderImageLoader::load_metadata(ImageMetaData &metadata,
                                       const ImageLoaderParams & /*params*/,
                                       Progress & /*progress*/)
{
  if (load_metadata_from_packed_header(metadata)) {
    return true;
  }

  bool is_float = false;
  bool is_data = false;
  bool is_grayscale = false;

  {
    void *lock;
    blender::ImBuf *ibuf = BKE_image_acquire_ibuf(b_image, &b_iuser, &lock);
    if (ibuf) {
      is_float = ibuf->float_data() != nullptr;
      is_data = ibuf->colorspace_is_data();
#ifdef __APPLE__
      is_grayscale = !is_float && ibuf->color_mode == blender::ImColorMode::BW;
#endif
      metadata.width = ibuf->x;
      metadata.height = ibuf->y;
      metadata.channels = (is_float) ? ibuf->channels : (is_grayscale ? 1 : 4);
      metadata.is_unassociated_alpha = !is_float;
    }
    else {
      metadata.width = 0;
      metadata.height = 0;
      metadata.channels = 0;
    }
    BKE_image_release_ibuf(b_image, ibuf, lock);
  }

  /* Metadata of all images is queried during shader compilation, long before pixels are loaded.
   * Free the decoded buffer again so that not all images are held in memory at the same time,
   * it will be decoded again when loading pixels. */
#ifdef __APPLE__
  if (free_cache) {
    BKE_image_free_buffers_ex(b_image, true);
  }
#endif

  if (is_float) {
    if (metadata.channels == 1) {
      metadata.type = IMAGE_DATA_TYPE_FLOAT;
    }
    else {
      metadata.channels = 4;
      metadata.type = IMAGE_DATA_TYPE_FLOAT4;
    }

    /* Float images are already converted on the Blender side,
     * no need to do anything in Cycles. */
    metadata.colorspace = (is_data) ? u_colorspace_data : u_colorspace_scene_linear;
  }
  else {
    /* In some cases (e.g. #94135), the colorspace setting in Blender gets updated as part of the
     * metadata queries in this function, so update the colorspace setting here. */
    metadata.colorspace = (is_data) ? u_colorspace_data :
                                      ustring(b_image->colorspace_settings.name);
    metadata.type = (is_grayscale) ? IMAGE_DATA_TYPE_BYTE : IMAGE_DATA_TYPE_BYTE4;
  }

  return true;
}

static void load_float_pixels(const blender::ImBuf *ibuf,
                              const ImageMetaData &metadata,
                              float *out_pixels)
{
  const size_t num_pixels = ((size_t)metadata.width) * metadata.height;
  const int out_channels = metadata.channels;
  const int in_channels = ibuf->channels;
  const float *in_pixels = ibuf->float_data();

  if (in_pixels && out_channels == in_channels) {
    /* Straight copy pixel data. */
    memcpy(out_pixels, in_pixels, num_pixels * out_channels * sizeof(float));
  }
  else if (in_pixels && out_channels == 4) {
    /* Fill channels to 4. */
    float *out_pixel = out_pixels;
    const float *in_pixel = in_pixels;
    for (size_t i = 0; i < num_pixels; i++) {
      out_pixel[0] = in_pixel[0];
      out_pixel[1] = (in_channels >= 2) ? in_pixel[1] : 0.0f;
      out_pixel[2] = (in_channels >= 3) ? in_pixel[2] : 0.0f;
      out_pixel[3] = (in_channels >= 4) ? in_pixel[3] : 1.0f;
      out_pixel += out_channels;
      in_pixel += in_channels;
    }
  }
  else {
    /* Missing or invalid pixel data. */
    if (out_channels == 1) {
      std::fill(out_pixels, out_pixels + num_pixels, 0.0f);
    }
    else {
      std::fill((float4 *)out_pixels,
                (float4 *)out_pixels + num_pixels,
                make_float4(1.0f, 0.0f, 1.0f, 1.0f));
    }
  }
}

static void load_half_pixels(const blender::ImBuf *ibuf,
                             const ImageMetaData &metadata,
                             half *out_pixels)
{
  /* Half float. Blender does not have a half type, but in some cases
   * we up-sample byte to half to avoid precision loss for colorspace
   * conversion. */
  const size_t num_pixels = ((size_t)metadata.width) * metadata.height;
  const int out_channels = metadata.channels;
  const uchar *in_pixels = ibuf->byte_data();

  if (in_pixels) {
    /* Convert uchar to half. The byte buffer always has 4 channels, single channel images
     * take the first. */
    const uchar *in_pixel = in_pixels;
    half *out_pixel = out_pixels;
    for (size_t i = 0; i < num_pixels; i++, in_pixel += 4) {
      for (int c = 0; c < out_channels; c++, out_pixel++) {
        *out_pixel = float_to_half_image(util_image_cast_to_float(in_pixel[c]));
      }
    }
  }
  else {
    /* Missing or invalid pixel data. */
    if (out_channels == 1) {
      std::fill(out_pixels, out_pixels + num_pixels, float_to_half_image(0.0f));
    }
    else {
      std::fill((half4 *)out_pixels,
                (half4 *)out_pixels + num_pixels,
                float4_to_half4_display(make_float4(1.0f, 0.0f, 1.0f, 1.0f)));
    }
  }
}

static void load_byte_pixels(const blender::ImBuf *ibuf,
                             const ImageMetaData &metadata,
                             uchar *out_pixels)
{
  const size_t num_pixels = ((size_t)metadata.width) * metadata.height;
  const int out_channels = metadata.channels;
  const int in_channels = 4;
  const uchar *in_pixels = ibuf->byte_data();

  if (in_pixels && out_channels == 1) {
    /* Grayscale image, take the first channel. */
    for (size_t i = 0; i < num_pixels; i++) {
      out_pixels[i] = in_pixels[i * in_channels];
    }
  }
  else if (in_pixels) {
    /* Straight copy pixel data. */
    memcpy(out_pixels, in_pixels, num_pixels * in_channels * sizeof(unsigned char));
  }
  else {
    /* Missing or invalid pixel data. */
    if (out_channels == 1) {
      std::fill(out_pixels, out_pixels + num_pixels, 0.0f);
    }
    else {
      std::fill(
          (uchar4 *)out_pixels, (uchar4 *)out_pixels + num_pixels, make_uchar4(255, 0, 255, 255));
    }
  }
}

bool BlenderImageLoader::load_pixels(const ImageMetaData &metadata, void *out_pixels)
{
  void *lock;
  blender::ImBuf *ibuf = BKE_image_acquire_ibuf(b_image, &b_iuser, &lock);

  /* Image changed since we requested metadata, assume we'll get a signal to reload it later. */
  const bool mismatch = (ibuf == nullptr || ibuf->x != metadata.width ||
                         ibuf->y != metadata.height);

  if (!mismatch) {
    if (metadata.type == IMAGE_DATA_TYPE_FLOAT || metadata.type == IMAGE_DATA_TYPE_FLOAT4) {
      load_float_pixels(ibuf, metadata, (float *)out_pixels);
    }
    else if (metadata.type == IMAGE_DATA_TYPE_HALF || metadata.type == IMAGE_DATA_TYPE_HALF4) {
      load_half_pixels(ibuf, metadata, (half *)out_pixels);
    }
    else {
      load_byte_pixels(ibuf, metadata, (uchar *)out_pixels);
    }
  }

  BKE_image_release_ibuf(b_image, ibuf, lock);

  /* Free image buffers to save memory during render. */
  if (free_cache) {
    BKE_image_free_buffers_ex(b_image, true);
  }

  if (!mismatch) {
    metadata.conform_pixels(out_pixels);
  }

  return !mismatch;
}

string BlenderImageLoader::name() const
{
  return image_name;
}

bool BlenderImageLoader::equals(const ImageLoader &other) const
{
  const BlenderImageLoader &other_loader = (const BlenderImageLoader &)other;
  if (b_iuser.framenr != other_loader.b_iuser.framenr || b_iuser.tile != other_loader.b_iuser.tile)
  {
    return false;
  }
  if (b_image == other_loader.b_image) {
    return cached_update_count == other_loader.cached_update_count;
  }
  /* Different image datablocks packing identical files share one texture. Only compare the
   * values stored at construction, the other image datablock may have been freed since. */
  return packed_size != 0 && packed_size == other_loader.packed_size &&
         packed_hash == other_loader.packed_hash;
}

int BlenderImageLoader::get_tile_number() const
{
  return b_iuser.tile;
}

void BlenderSession::builtin_images_load()
{
  /* Force builtin images to be loaded along with Blender data sync. This
   * is needed because we may be reading from depsgraph evaluated data which
   * can be freed by Blender before Cycles reads it.
   *
   * TODO: the assumption that no further access to builtin image data will
   * happen is really weak, and likely to break in the future. We should find
   * a better solution to hand over the data directly to the image manager
   * instead of through callbacks whose timing is difficult to control. */
  ImageManager *manager = session->scene->image_manager.get();
  Device *device = session->device.get();
  manager->device_load_builtin(device, session->scene.get(), session->progress);
}

CCL_NAMESPACE_END
