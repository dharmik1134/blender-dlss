/* SPDX-FileCopyrightText: 2024 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup imbuf
 */

#include "oiio/openimageio_support.hh"

#include "IMB_colormanagement.hh"
#include "IMB_filetype.hh"
#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

namespace blender {

const char *imb_file_extensions_jxl[] = {".jxl", nullptr};

OIIO_NAMESPACE_USING
using namespace imbuf;

bool imb_is_a_jxl(const unsigned char *mem, size_t size)
{
  return imb_oiio_check(mem, size, "jpegxl");
}

ImBuf *imb_load_jxl(const unsigned char *mem,
                    size_t size,
                    ImBufFlags flags,
                    ImFileColorSpace &r_colorspace)
{
  ImageSpec config, spec;
  config.attribute("oiio:UnassociatedAlpha", 1);

  ReadContext ctx{.mem_start = mem,
                  .mem_size = size,
                  .file_format = "jpegxl",
                  .file_type = IMB_FTYPE_JXL,
                  .flags = flags};

  ImBuf *ibuf = imb_oiio_read(ctx, config, r_colorspace, spec);
  if (!ibuf) {
    return nullptr;
  }

  if (ibuf) {
    const int bits_per_sample = spec.get_int_attribute("oiio:BitsPerSample", 8);
    if (bits_per_sample == 10) {
      ibuf->foptions.flag |= JXL_10BIT;
    }
    else if (bits_per_sample == 12) {
      ibuf->foptions.flag |= JXL_12BIT;
    }
    else if (bits_per_sample == 16) {
      ibuf->foptions.flag |= JXL_16BIT;
    }
    else if (bits_per_sample == 32) {
      ibuf->foptions.flag |= JXL_32BIT;
    }
  }

  r_colorspace.is_hdr_float = spec.format.is_floating_point();

  return ibuf;
}

static std::tuple<WriteContext, ImageSpec, bool> prepare_save_jxl(ImBuf *ibuf, ImBufFlags flags)
{
  int bits_per_sample = 8;
  TypeDesc data_format = TypeDesc::UINT8;

  if (ibuf->foptions.flag & JXL_10BIT) {
    bits_per_sample = 10;
    data_format = TypeDesc::UINT16;
  }
  else if (ibuf->foptions.flag & JXL_12BIT) {
    bits_per_sample = 12;
    data_format = TypeDesc::UINT16;
  }
  else if (ibuf->foptions.flag & JXL_16BIT) {
    bits_per_sample = 16;
    data_format = TypeDesc::UINT16;
  }
  else if (ibuf->foptions.flag & JXL_32BIT) {
    bits_per_sample = 32;
    data_format = TypeDesc::FLOAT;
  }

  const bool use_float = (bits_per_sample > 8);
  const int file_channels = ibuf->color_mode_channels_get();

  WriteContext ctx = imb_create_write_context("jpegxl", ibuf, flags, use_float);
  ImageSpec file_spec = imb_create_write_spec(ctx, file_channels, data_format);

  if (use_float && (ibuf->float_buffer.colorspace || ibuf->colorspace_is_data())) {
    file_spec.attribute("oiio:UnassociatedAlpha", 0);
  }
  else {
    file_spec.attribute("oiio:UnassociatedAlpha", 1);
  }

  file_spec.attribute("CompressionQuality", int(ibuf->foptions.quality));
  file_spec.attribute("oiio:BitsPerSample", bits_per_sample);

  return {ctx, file_spec, use_float};
}

bool imb_save_jxl(ImBuf *ibuf, const char *filepath, ImBufFlags flags)
{
  auto [ctx, file_spec, _] = prepare_save_jxl(ibuf, flags);
  return imb_oiio_write(ctx, filepath, file_spec);
}

Vector<uint8_t> imb_save_buffer_jxl(ImBuf *ibuf, ImBufFlags flags)
{
  auto [ctx, file_spec, _] = prepare_save_jxl(ibuf, flags);
  return imb_oiio_write_buffer(ctx, file_spec);
}

}  // namespace blender
