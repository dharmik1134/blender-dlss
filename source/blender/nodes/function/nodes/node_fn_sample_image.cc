/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

#include "geometry/node_geometry_util.hh"
#include "node_function_util.hh"
#include "node_shader_util.hh"

#include "BKE_image.hh"

#include "BLI_math_vector_types.hh"
#include "BLI_threads.hh"

#include "IMB_colormanagement.hh"
#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

#include "UI_interface_layout.hh"
#include "UI_resources.hh"

#include "../../../render/RE_pipeline.h"

namespace blender::nodes::node_fn_sample_image_cc {

enum eImage_Interpolation : short {
  SHD_INTERP_LINEAR = 0,
  SHD_INTERP_CLOSEST = 1,
  SHD_INTERP_CUBIC = 2,
};

enum eImage_Extension : short {
  SHD_IMAGE_EXTENSION_REPEAT = 0,
  SHD_IMAGE_EXTENSION_EXTEND = 1,
  SHD_IMAGE_EXTENSION_CLIP = 2,
  SHD_IMAGE_EXTENSION_MIRROR = 3,
};

static const EnumPropertyItem image_interpolation_items[] = {
    {SHD_INTERP_LINEAR, "Linear", 0, "Linear", "Linear interpolation"},
    {SHD_INTERP_CLOSEST, "Closest", 0, "Closest", "No interpolation (sample closest texel)"},
    {SHD_INTERP_CUBIC, "Cubic", 0, "Cubic", "Cubic interpolation"},
    {0, nullptr, 0, nullptr, nullptr},
};

static const EnumPropertyItem image_extension_items[] = {
    {SHD_IMAGE_EXTENSION_REPEAT,
     "REPEAT",
     0,
     "Repeat",
     "Cause the image to repeat horizontally and vertically"},
    {SHD_IMAGE_EXTENSION_EXTEND,
     "EXTEND",
     0,
     "Extend",
     "Extend by repeating edge pixels of the image"},
    {SHD_IMAGE_EXTENSION_CLIP,
     "CLIP",
     0,
     "Clip",
     "Clip to image size and set exterior pixels as transparent"},
    {SHD_IMAGE_EXTENSION_MIRROR,
     "MIRROR",
     0,
     "Mirror",
     "Repeatedly flip the image horizontally and vertically"},
    {0, nullptr, 0, nullptr, nullptr},
};

static void node_declare(NodeDeclarationBuilder &b)
{
  b.add_input<decl::Image>("Image"_ustr).optional_label();
  b.add_input<decl::Vector>("Vector"_ustr)
      .structure_type(StructureType::Dynamic)
      .default_input_type(NODE_DEFAULT_INPUT_POSITION_FIELD)
      .description("Texture coordinates from 0 to 1");

  b.add_input<decl::Menu>("Interpolation"_ustr)
      .static_items(image_interpolation_items)
      .optional_label();
  b.add_input<decl::Menu>("Extension"_ustr).static_items(image_extension_items).optional_label();

  b.add_input<decl::Int>("Frame"_ustr).min(0).max(MAXFRAMEF);

  //  b.add_input<decl::Int>("Multi-layer Index"_ustr);
  //  b.add_input<decl::Int>("View Index"_ustr);
  // b.add_input<decl::Int>("Layer Index"_ustr);

  b.add_input<decl::String>("Layer Name"_ustr).optional_label();
  b.add_input<decl::String>("Pass Name"_ustr).optional_label();
  b.add_input<decl::String>("View Name"_ustr).optional_label();

  b.add_output<decl::Color>("Color"_ustr)
      .no_muted_links()
      .inferred_structure_type()
      .propagate_references();
}

class ImageFieldsFunction : public mf::MultiFunction {
 private:
  const int8_t interpolation_;
  const int8_t extension_;
  Image &image_;
  ImageUser image_user_;
  void *image_lock_;
  ImBuf *image_buffer_;

  struct TileBuffer {
    int tile_number;
    ImBuf *tile_image_buffer = nullptr;
    void *tile_image_lock = nullptr;
  };
  Vector<TileBuffer> tile_image_buffers_;

 public:
  ImageFieldsFunction(const int8_t interpolation,
                      const int8_t extension,
                      Image &image,
                      ImageUser image_user)
      : interpolation_(interpolation),
        extension_(extension),
        image_(image),
        image_user_(image_user)
  {
    static const mf::Signature signature = []() {
      mf::Signature signature;
      mf::SignatureBuilder builder{"ImageFunction", signature};
      builder.single_input<float3>("Vector");
      builder.single_output<ColorGeometry4f>("Color");
      builder.single_output<float>("Alpha", mf::ParamFlag::SupportsUnusedOutput);
      return signature;
    }();
    this->set_signature(&signature);

    image_buffer_ = BKE_image_acquire_ibuf(&image_, &image_user_, &image_lock_);
    if (image_buffer_ == nullptr) {
      throw std::runtime_error("cannot acquire image buffer");
    }

    if (image_.source == IMA_SRC_TILED) {
      for (ImageTile &tile : image_.tiles) {
        ImageUser tile_image_user = image_user_;
        tile_image_user.tile = tile.tile_number;
        void *tile_image_lock;

        ImBuf *tile_image_buffer_ = BKE_image_acquire_ibuf(
            &image_, &tile_image_user, &tile_image_lock);

        if (tile_image_buffer_ == nullptr) {
          BKE_image_release_ibuf(&image_, tile_image_buffer_, tile_image_lock);
          continue;
        }

        tile_image_buffers_.append({tile.tile_number, tile_image_buffer_, tile_image_lock});
      }
      if (tile_image_buffers_.is_empty()) {
        throw std::runtime_error("cannot acquire image buffer");
      }
    }
  }

  ~ImageFieldsFunction() override
  {
    for (const TileBuffer &tile_buffer : tile_image_buffers_) {
      BKE_image_release_ibuf(&image_, tile_buffer.tile_image_buffer, tile_buffer.tile_image_lock);
    }
    if (image_buffer_) {
      BKE_image_release_ibuf(&image_, image_buffer_, image_lock_);
    }
  }

  static int wrap_periodic(int x, const int width)
  {
    x %= width;
    if (x < 0) {
      x += width;
    }
    return x;
  }

  static int wrap_clamp(const int x, const int width)
  {
    return std::clamp(x, 0, width - 1);
  }

  static int wrap_mirror(const int x, const int width)
  {
    const int m = std::abs(x + (x < 0)) % (2 * width);
    if (m >= width) {
      return 2 * width - m - 1;
    }
    return m;
  }

  static float4 image_pixel_lookup(
      const float *buffer, const int width, const int height, const int px, const int py)
  {
    if (px < 0 || py < 0 || px >= width || py >= height) {
      return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    return ((const float4 *)buffer)[size_t(px) + size_t(py) * size_t(width)];
  }

  static float4 image_pixel_lookup(
      const uint8_t *buffer, const int width, const int height, const int px, const int py)
  {
    if (px < 0 || py < 0 || px >= width || py >= height) {
      return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
    float4 float_array;
    const uint8_t *pixel_start = &buffer[(size_t(px) + size_t(py) * size_t(width)) * 4];
    rgba_uchar_to_float(float_array, pixel_start);
    return float_array;
  }

  static float frac(const float x, int *ix)
  {
    const int i = int(x) - ((x < 0.0f) ? 1 : 0);
    *ix = i;
    return x - float(i);
  }

  template<typename BufferT>
  static float4 image_cubic_texture_lookup(const BufferT *buffer,
                                           const int width,
                                           const int height,
                                           const float2 coord,
                                           const int extension)
  {
    int pix, piy, nix, niy;
    const float tx = frac(coord.x * float(width) - 0.5f, &pix);
    const float ty = frac(coord.y * float(height) - 0.5f, &piy);
    int ppix, ppiy, nnix, nniy;

    switch (extension) {
      case SHD_IMAGE_EXTENSION_REPEAT: {
        pix = wrap_periodic(pix, width);
        piy = wrap_periodic(piy, height);
        ppix = wrap_periodic(pix - 1, width);
        ppiy = wrap_periodic(piy - 1, height);
        nix = wrap_periodic(pix + 1, width);
        niy = wrap_periodic(piy + 1, height);
        nnix = wrap_periodic(pix + 2, width);
        nniy = wrap_periodic(piy + 2, height);
        break;
      }
      case SHD_IMAGE_EXTENSION_CLIP: {
        ppix = pix - 1;
        ppiy = piy - 1;
        nix = pix + 1;
        niy = piy + 1;
        nnix = pix + 2;
        nniy = piy + 2;
        break;
      }
      case SHD_IMAGE_EXTENSION_EXTEND: {
        ppix = wrap_clamp(pix - 1, width);
        ppiy = wrap_clamp(piy - 1, height);
        nix = wrap_clamp(pix + 1, width);
        niy = wrap_clamp(piy + 1, height);
        nnix = wrap_clamp(pix + 2, width);
        nniy = wrap_clamp(piy + 2, height);
        pix = wrap_clamp(pix, width);
        piy = wrap_clamp(piy, height);
        break;
      }
      case SHD_IMAGE_EXTENSION_MIRROR: {
        ppix = wrap_mirror(pix - 1, width);
        ppiy = wrap_mirror(piy - 1, height);
        nix = wrap_mirror(pix + 1, width);
        niy = wrap_mirror(piy + 1, height);
        nnix = wrap_mirror(pix + 2, width);
        nniy = wrap_mirror(piy + 2, height);
        pix = wrap_mirror(pix, width);
        piy = wrap_mirror(piy, height);
        break;
      }
      default:
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }

    const int xc[4] = {ppix, pix, nix, nnix};
    const int yc[4] = {ppiy, piy, niy, nniy};
    float u[4], v[4];

    u[0] = (((-1.0f / 6.0f) * tx + 0.5f) * tx - 0.5f) * tx + (1.0f / 6.0f);
    u[1] = ((0.5f * tx - 1.0f) * tx) * tx + (2.0f / 3.0f);
    u[2] = ((-0.5f * tx + 0.5f) * tx + 0.5f) * tx + (1.0f / 6.0f);
    u[3] = (1.0f / 6.0f) * tx * tx * tx;

    v[0] = (((-1.0f / 6.0f) * ty + 0.5f) * ty - 0.5f) * ty + (1.0f / 6.0f);
    v[1] = ((0.5f * ty - 1.0f) * ty) * ty + (2.0f / 3.0f);
    v[2] = ((-0.5f * ty + 0.5f) * ty + 0.5f) * ty + (1.0f / 6.0f);
    v[3] = (1.0f / 6.0f) * ty * ty * ty;

    return (v[0] * (u[0] * image_pixel_lookup(buffer, width, height, xc[0], yc[0]) +
                    u[1] * image_pixel_lookup(buffer, width, height, xc[1], yc[0]) +
                    u[2] * image_pixel_lookup(buffer, width, height, xc[2], yc[0]) +
                    u[3] * image_pixel_lookup(buffer, width, height, xc[3], yc[0]))) +
           (v[1] * (u[0] * image_pixel_lookup(buffer, width, height, xc[0], yc[1]) +
                    u[1] * image_pixel_lookup(buffer, width, height, xc[1], yc[1]) +
                    u[2] * image_pixel_lookup(buffer, width, height, xc[2], yc[1]) +
                    u[3] * image_pixel_lookup(buffer, width, height, xc[3], yc[1]))) +
           (v[2] * (u[0] * image_pixel_lookup(buffer, width, height, xc[0], yc[2]) +
                    u[1] * image_pixel_lookup(buffer, width, height, xc[1], yc[2]) +
                    u[2] * image_pixel_lookup(buffer, width, height, xc[2], yc[2]) +
                    u[3] * image_pixel_lookup(buffer, width, height, xc[3], yc[2]))) +
           (v[3] * (u[0] * image_pixel_lookup(buffer, width, height, xc[0], yc[3]) +
                    u[1] * image_pixel_lookup(buffer, width, height, xc[1], yc[3]) +
                    u[2] * image_pixel_lookup(buffer, width, height, xc[2], yc[3]) +
                    u[3] * image_pixel_lookup(buffer, width, height, xc[3], yc[3])));
  }

  template<typename BufferT>
  static float4 image_linear_texture_lookup(const BufferT *buffer,
                                            const int width,
                                            const int height,
                                            const float2 coord,
                                            const int8_t extension)
  {
    int pix, piy, nix, niy;
    const float nfx = frac(coord.x * float(width) - 0.5f, &pix);
    const float nfy = frac(coord.y * float(height) - 0.5f, &piy);

    switch (extension) {
      case SHD_IMAGE_EXTENSION_CLIP: {
        nix = pix + 1;
        niy = piy + 1;
        break;
      }
      case SHD_IMAGE_EXTENSION_EXTEND: {
        nix = wrap_clamp(pix + 1, width);
        niy = wrap_clamp(piy + 1, height);
        pix = wrap_clamp(pix, width);
        piy = wrap_clamp(piy, height);
        break;
      }
      case SHD_IMAGE_EXTENSION_MIRROR:
        nix = wrap_mirror(pix + 1, width);
        niy = wrap_mirror(piy + 1, height);
        pix = wrap_mirror(pix, width);
        piy = wrap_mirror(piy, height);
        break;
      default:
      case SHD_IMAGE_EXTENSION_REPEAT:
        pix = wrap_periodic(pix, width);
        piy = wrap_periodic(piy, height);
        nix = wrap_periodic(pix + 1, width);
        niy = wrap_periodic(piy + 1, height);
        break;
    }

    const float ptx = 1.0f - nfx;
    const float pty = 1.0f - nfy;

    return image_pixel_lookup(buffer, width, height, pix, piy) * ptx * pty +
           image_pixel_lookup(buffer, width, height, nix, piy) * nfx * pty +
           image_pixel_lookup(buffer, width, height, pix, niy) * ptx * nfy +
           image_pixel_lookup(buffer, width, height, nix, niy) * nfx * nfy;
  }

  template<typename BufferT>
  static float4 image_closest_texture_lookup(const BufferT *buffer,
                                             const int width,
                                             const int height,
                                             const float2 coord,
                                             const int extension)
  {
    int ix, iy;
    const float tx = frac(coord.x * float(width), &ix);
    const float ty = frac(coord.y * float(height), &iy);

    switch (extension) {
      case SHD_IMAGE_EXTENSION_REPEAT: {
        ix = wrap_periodic(ix, width);
        iy = wrap_periodic(iy, height);
        return image_pixel_lookup(buffer, width, height, ix, iy);
      }
      case SHD_IMAGE_EXTENSION_CLIP: {
        if (tx < 0.0f || ty < 0.0f || tx > 1.0f || ty > 1.0f) {
          return float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        if (ix < 0 || iy < 0 || ix > width || iy > height) {
          return float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
        ATTR_FALLTHROUGH;
      }
      case SHD_IMAGE_EXTENSION_EXTEND: {
        ix = wrap_clamp(ix, width);
        iy = wrap_clamp(iy, height);
        return image_pixel_lookup(buffer, width, height, ix, iy);
      }
      case SHD_IMAGE_EXTENSION_MIRROR: {
        ix = wrap_mirror(ix, width);
        iy = wrap_mirror(iy, height);
        return image_pixel_lookup(buffer, width, height, ix, iy);
      }
      default:
        return float4(0.0f, 0.0f, 0.0f, 0.0f);
    }
  }

  template<typename BufferT>
  void sample_buffer(const BufferT *buffer,
                     const IndexMask &mask,
                     const VArray<float3> &vectors,
                     int width,
                     int height,
                     MutableSpan<float4> &color_data) const
  {
    /* Sample image texture. */
    switch (interpolation_) {
      case SHD_INTERP_LINEAR:
        mask.foreach_index([&](const int64_t i) {
          const float3 p = vectors[i];
          color_data[i] = image_linear_texture_lookup(buffer, width, height, p.xy(), extension_);
        });
        break;
      case SHD_INTERP_CLOSEST:
        mask.foreach_index([&](const int64_t i) {
          const float3 p = vectors[i];
          color_data[i] = image_closest_texture_lookup(buffer, width, height, p.xy(), extension_);
        });
        break;
      case SHD_INTERP_CUBIC:
      case SHD_INTERP_SMART:
        mask.foreach_index([&](const int64_t i) {
          const float3 p = vectors[i];
          color_data[i] = image_cubic_texture_lookup(buffer, width, height, p.xy(), extension_);
        });
        break;
    }
  }

  void call(const IndexMask &mask, mf::Params params, mf::Context /*context*/) const override
  {
    const VArray<float3> &vectors = params.readonly_single_input<float3>(0, "Vector");
    MutableSpan<ColorGeometry4f> r_color = params.uninitialized_single_output<ColorGeometry4f>(
        1, "Color");
    MutableSpan<float> r_alpha = params.uninitialized_single_output_if_required<float>(2, "Alpha");

    MutableSpan<float4> color_data{reinterpret_cast<float4 *>(r_color.data()), r_color.size()};

    const auto sample_buffer_data = [&](const ImBuf &image_buffer,
                                        const IndexMask &mask,
                                        const VArray<float3> &vectors) {
      if (image_buffer.float_data()) {
        sample_buffer(
            image_buffer.float_data(), mask, vectors, image_buffer.x, image_buffer.y, color_data);
      }
      else if (image_buffer.byte_data()) {
        sample_buffer(
            image_buffer.byte_data(), mask, vectors, image_buffer.x, image_buffer.y, color_data);
      }
      else {
        BLI_assert_unreachable();
      }
    };

    if (image_.source == IMA_SRC_TILED) {
      Array<int> tile_numbers(vectors.size());
      Array<float3> local_vectors(vectors.size());

      mask.foreach_index([&](const int64_t i) {
        const float3 vector = vectors[i];
        float2 tile_uv;
        tile_numbers[i] = BKE_image_get_tile_from_pos(&image_, vector.xy(), tile_uv, nullptr);
        local_vectors[i] = float3(tile_uv.x, tile_uv.y, vector.z);
        if (tile_numbers[i] == 0) {
          color_data[i] = float4(0.0f, 0.0f, 0.0f, 0.0f);
        }
      });

      const VArray<float3> tile_vectors = VArray<float3>::from_span(local_vectors);

      IndexMaskMemory memory;
      const Vector<IndexMask, 4> tile_masks = IndexMask::from_group_ids(
          mask, VArray<int>::from_span(tile_numbers), memory);

      for (const IndexMask &tile_mask : tile_masks) {
        const int tile_number = tile_numbers[tile_mask.first()];
        for (const TileBuffer &tile_buffer : tile_image_buffers_) {
          if (tile_buffer.tile_number == tile_number) {
            sample_buffer_data(*tile_buffer.tile_image_buffer, tile_mask, tile_vectors);
            break;
          }
        }
      }
    }
    else {
      sample_buffer_data(*image_buffer_, mask, vectors);
    }

    int alpha_mode = image_.alpha_mode;
    if (IMB_colormanagement_space_name_is_data(image_.colorspace_settings.name)) {
      alpha_mode = IMA_ALPHA_CHANNEL_PACKED;
    }

    switch (alpha_mode) {
      case IMA_ALPHA_STRAIGHT: {
        /* #ColorGeometry expects premultiplied alpha, so convert from straight to that. */
        mask.foreach_index([&](const int64_t i) { straight_to_premul_v4(color_data[i]); });
        break;
      }
      case IMA_ALPHA_PREMUL: {
        /* Alpha is premultiplied already, nothing to do. */
        break;
      }
      case IMA_ALPHA_CHANNEL_PACKED: {
        /* Color and alpha channels shouldn't interact with each other, nothing to do. */
        break;
      }
      case IMA_ALPHA_IGNORE: {
        /* The image should be treated as being opaque. */
        mask.foreach_index_optimized<int64_t>([&](const int64_t i) { color_data[i].w = 1.0f; });
        break;
      }
    }

    if (!r_alpha.is_empty()) {
      mask.foreach_index_optimized<int64_t>([&](const int64_t i) { r_alpha[i] = r_color[i].a; });
    }
  }
};

static void node_geo_exec(GeoNodeExecParams params)
{
  Image *image = params.extract_input<Image *>("Image"_ustr);
  if (image == nullptr) {
    params.set_default_remaining_outputs();
    return;
  }

  const auto interpolation = params.extract_input<eImage_Interpolation>("Interpolation"_ustr);
  const auto extension = params.extract_input<eImage_Extension>("Extension"_ustr);

  // const int multilayer_index = params.extract_input<int>("Multi-layer Index"_ustr);
  // const int view_index = params.extract_input<int>("View Index"_ustr);
  // const int layer_index = params.extract_input<int>("Layer Index"_ustr);

  const std::string layer_name = params.extract_input<std::string>("Layer Name"_ustr);
  const std::string pass_name = params.extract_input<std::string>("Pass Name"_ustr);
  const std::string view_name = params.extract_input<std::string>("View Name"_ustr);

  ImageUser image_user;
  BKE_imageuser_default(&image_user);
  image_user.cycl = false;
  image_user.frames = INT_MAX;
  image_user.sfra = 1;
  image_user.framenr = BKE_image_is_animated(image) ? params.extract_input<int>("Frame"_ustr) : 0;

  if (BKE_image_is_multilayer(image)) {
    ImBuf *ibuf2 = BKE_image_acquire_ibuf(
        image, &image_user, nullptr);  // test buffer for rr, remove later

    if (RenderResult *rr = image->rr) {
      for (RenderView &view : rr->views) {
        printf("view.name: %s\n", view.name);
      }

      for (RenderLayer &layer : rr->layers) {
        printf("layer.name: %s\n", layer.name);

        for (RenderPass &pass : layer.passes) {
          printf("pass.name: %s\n", pass.name);
          printf("pass.view: %s\n", pass.view);
        }
      }

      int layer_id = BLI_findstringindex(
          &rr->layers, layer_name.c_str(), offsetof(RenderLayer, name));
      if (layer_id != -1) {
        image_user.layer = layer_id;

        RenderLayer *rl = static_cast<RenderLayer *>(BLI_findlink(&rr->layers, layer_id));

        int pass_id = BLI_findstringindex(
            &rl->passes, pass_name.c_str(), offsetof(RenderPass, name));
        if (pass_id != -1) {
          image_user.pass = pass_id;
        }
        printf("layer_id: %d\n", layer_id);
        printf("pass_id: %d\n", pass_id);
      }

      int view_id = BLI_findstringindex(&rr->views, view_name.c_str(), offsetof(RenderView, name));
      if (view_id != -1) {
        image_user.view = view_id;
      }

      printf("view_id: %d\n", view_id);

      BKE_image_multilayer_index(rr, &image_user);
      BKE_image_multiview_index(image, &image_user);
    };

    BKE_image_release_ibuf(image, ibuf2, nullptr);
  }

  std::unique_ptr<ImageFieldsFunction> image_fn;
  try {
    image_fn = std::make_unique<ImageFieldsFunction>(interpolation, extension, *image, image_user);
  }
  catch (const std::runtime_error &) {
    params.set_default_remaining_outputs();
    return;
  }

  auto sample_uv = params.extract_input<bke::SocketValueVariant>("Vector"_ustr);

  std::string error_message;
  bke::SocketValueVariant color;
  bke::SocketValueVariant alpha;
  if (!execute_multi_function_on_value_variant(
          std::move(image_fn), {&sample_uv}, {&color, &alpha}, params.user_data(), error_message))
  {
    params.set_default_remaining_outputs();
    params.error_message_add(NodeWarningType::Error, std::move(error_message));
    return;
  }

  params.set_output("Color"_ustr, std::move(color));
}

static void node_register()
{
  static bke::bNodeType ntype;

  common_node_type_base(&ntype, "FunctionNodeSampleImage"_ustr);
  ntype.ui_name = "Sample Image";
  ntype.ui_description = "Sample values from an image texture";
  ntype.nclass = NODE_CLASS_TEXTURE;
  ntype.declare = node_declare;
  ntype.default_width = bke::NodeWidth::_240;
  ntype.geometry_node_execute = node_geo_exec;

  bke::node_register_type(ntype);
}
NOD_REGISTER_NODE(node_register)

}  // namespace blender::nodes::node_fn_sample_image_cc
