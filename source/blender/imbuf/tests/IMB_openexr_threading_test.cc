/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/**
 * Stress tests for concurrent OpenEXR reads.
 *
 * OpenEXR decodes the chunks of one file on its own thread pool, reading each chunk at an explicit
 * offset. These tests load the same encoded data from many threads at once, through every input
 * stream ImBuf uses, and require each result to be bit-identical to a reference load. A read at a
 * wrong offset, or one that races with another read, shows up as different pixels.
 */

#include "testing/testing.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string>

#include "BLI_array.hh"
#include "BLI_fileops.hh"
#include "BLI_hash_c.hh"
#include "BLI_math_half.hh"
#include "BLI_path_utils.hh"
#include "BLI_task.hh"
#include "BLI_vector.hh"

#include "BKE_appdir.hh"
#include "BKE_gtest_base.hh"

#include "DNA_scene_types.h"

#include "IMB_imbuf.hh"
#include "IMB_imbuf_types.hh"

namespace blender::imbuf::tests {

/* Tall images give many chunks: 128 for ZIP, 64 for PIZ and DWAA, 8 for DWAB. */
static constexpr int WIDTH = 1024;
static constexpr int HEIGHT = 2048;
static constexpr int CONCURRENT_LOADS = 48;
/* Leave alpha alone: by default float RGB would be premultiplied by alpha after loading. */
static constexpr ImBufFlags LOAD_FLAGS = ImBufFlags::FloatData | ImBufFlags::NoColorspaceConvert |
                                         ImBufFlags::AlphaChannelPacked;

struct Codec {
  const char *name;
  int codec;
  bool lossless;
};

static constexpr Codec CODECS[] = {
    {"zip", R_IMF_EXR_CODEC_ZIP, true},
    {"piz", R_IMF_EXR_CODEC_PIZ, true},
    {"dwaa", R_IMF_EXR_CODEC_DWAA, false},
    {"dwab", R_IMF_EXR_CODEC_DWAB, false},
};

class ImBufOpenEXRThreadingTest : public bke::BlenderGTestBase {
 protected:
  std::string temp_dir_;

  void SetUp() override
  {
    BKE_tempdir_init(nullptr);
    temp_dir_ = std::string(BKE_tempdir_session()) + "openexr_threading_test" + SEP_STR;
    BLI_dir_create_recursive(temp_dir_.c_str());
  }

  void TearDown() override
  {
    BLI_delete(temp_dir_.c_str(), true, true);
  }

  std::string write_file(const char *name, const Span<uint8_t> data) const
  {
    const std::string filepath = temp_dir_ + name;
    FILE *file = BLI_fopen(filepath.c_str(), "wb");
    EXPECT_NE(file, nullptr);
    if (file) {
      EXPECT_EQ(fwrite(data.data(), 1, data.size(), file), size_t(data.size()));
      fclose(file);
    }
    return filepath;
  }
};

/**
 * Deterministic content that differs in every chunk, so a chunk read from the wrong offset or
 * decoded into the wrong rows changes the result. Noise keeps chunks from compressing to nearly
 * nothing; the gradient gives the lossy codecs smooth areas too. Values go above 1.0, as is
 * common in EXR files.
 */
static float pixel_value(const uint x, const uint y, const uint channel)
{
  const float noise = BLI_hash_int_3d_to_float(x, y, channel);
  const float gradient = float(x + y) / float(WIDTH + HEIGHT);
  return 4.0f * (0.5f * gradient + 0.5f * noise);
}

static ImBuf *create_source_image()
{
  ImBuf *ibuf = IMB_allocImBuf(WIDTH, HEIGHT, ImBufFlags::FloatData);
  float *pixels = ibuf->float_data_for_write();
  for (int y = 0; y < HEIGHT; y++) {
    for (int x = 0; x < WIDTH; x++) {
      for (int c = 0; c < 4; c++) {
        pixels[(int64_t(y) * WIDTH + x) * 4 + c] = pixel_value(x, y, c);
      }
    }
  }
  return ibuf;
}

static Vector<uint8_t> encode(ImBuf *source, const int codec)
{
  source->ftype = IMB_FTYPE_OPENEXR;
  source->foptions.flag = OPENEXR_HALF | codec;
  return IMB_save_image_to_buffer(source, ImBufFlags::FloatData);
}

static bool images_identical(const ImBuf *a, const ImBuf *b)
{
  if (a == nullptr || b == nullptr) {
    return a == b;
  }
  if (a->x != b->x || a->y != b->y || a->channels != b->channels) {
    return false;
  }
  const size_t pixels = size_t(a->x) * size_t(a->y);
  if ((a->float_data() == nullptr) != (b->float_data() == nullptr) ||
      (a->byte_data() == nullptr) != (b->byte_data() == nullptr))
  {
    return false;
  }
  if (a->float_data() &&
      memcmp(a->float_data(), b->float_data(), pixels * a->channels * sizeof(float)) != 0)
  {
    return false;
  }
  if (a->byte_data() && memcmp(a->byte_data(), b->byte_data(), pixels * 4) != 0) {
    return false;
  }
  return true;
}

/**
 * Check a decoded image against the source. All channels are checked for lossless codecs. DWA
 * codecs only compress RGB lossily and store alpha losslessly, so alpha is still checked for
 * them: it catches chunks decoded into the wrong rows.
 */
static void expect_matches_source(const ImBuf *loaded, const ImBuf *source, const Codec &codec)
{
  ASSERT_NE(loaded, nullptr);
  ASSERT_EQ(loaded->x, source->x);
  ASSERT_EQ(loaded->y, source->y);
  ASSERT_NE(loaded->float_data(), nullptr);
  const float *loaded_pixels = loaded->float_data();
  const float *source_pixels = source->float_data();
  int64_t mismatches = 0;
  for (int64_t i = 0; i < int64_t(WIDTH) * HEIGHT * 4; i++) {
    if (!codec.lossless && i % 4 != 3) {
      continue;
    }
    const float expected = math::half_to_float(math::float_to_half(source_pixels[i]));
    if (std::abs(loaded_pixels[i] - expected) > 1e-3f * std::max(1.0f, std::abs(expected))) {
      mismatches++;
    }
  }
  EXPECT_EQ(mismatches, 0) << codec.name;
}

/** Run `load` concurrently and require every result to be identical to `reference`. */
template<typename LoadFn>
static void expect_concurrent_loads_identical(const ImBuf *reference,
                                              const char *description,
                                              const LoadFn &load)
{
  Array<ImBuf *> results(CONCURRENT_LOADS, nullptr);
  threading::parallel_for(IndexRange(CONCURRENT_LOADS), 1, [&](const IndexRange range) {
    for (const int64_t i : range) {
      results[i] = load(i);
    }
  });
  int differing = 0;
  for (ImBuf *result : results) {
    if (!images_identical(reference, result)) {
      differing++;
    }
    IMB_freeImBuf(result);
  }
  EXPECT_EQ(differing, 0) << description;
}

TEST_F(ImBufOpenEXRThreadingTest, concurrent_loads_match_reference)
{
  ImBuf *source = create_source_image();

  for (const Codec &codec : CODECS) {
    const Vector<uint8_t> encoded = encode(source, codec.codec);
    ASSERT_FALSE(encoded.is_empty()) << codec.name;
    const std::string filepath = write_file((std::string(codec.name) + ".exr").c_str(), encoded);

    /* Reference: one load on its own. OpenEXR still decodes its chunks in parallel. */
    ImBuf *reference = IMB_load_image_from_memory(
        encoded.data(), encoded.size(), LOAD_FLAGS, codec.name);
    expect_matches_source(reference, source, codec);

    /* Many threads decoding the same shared buffer (IMemStream). */
    expect_concurrent_loads_identical(reference, codec.name, [&](int64_t /*i*/) {
      return IMB_load_image_from_memory(encoded.data(), encoded.size(), LOAD_FLAGS, codec.name);
    });

    /* Many threads loading the same file (memory mapped, then IMemStream). */
    expect_concurrent_loads_identical(reference, codec.name, [&](int64_t /*i*/) {
      return IMB_load_image_from_filepath(filepath.c_str(), LOAD_FLAGS);
    });

    /* Both paths at once. */
    expect_concurrent_loads_identical(reference, codec.name, [&](int64_t i) {
      return (i % 2) ? IMB_load_image_from_filepath(filepath.c_str(), LOAD_FLAGS) :
                       IMB_load_image_from_memory(
                           encoded.data(), encoded.size(), LOAD_FLAGS, codec.name);
    });

    /* Thumbnails of the same file (IMMapStream). */
    ImBuf *thumbnail = IMB_thumb_load_image(filepath.c_str(), 256, nullptr);
    ASSERT_NE(thumbnail, nullptr) << codec.name;
    expect_concurrent_loads_identical(thumbnail, codec.name, [&](int64_t /*i*/) {
      return IMB_thumb_load_image(filepath.c_str(), 256, nullptr);
    });

    IMB_freeImBuf(thumbnail);
    IMB_freeImBuf(reference);
  }

  IMB_freeImBuf(source);
}

/**
 * Damaged files must not crash or hang when read concurrently, and every thread must get the same
 * outcome. Depending on the damage and the OpenEXR version, the load either fails or returns an
 * image with missing chunks filled in; either way it has to be deterministic.
 */
TEST_F(ImBufOpenEXRThreadingTest, concurrent_damaged_loads_are_consistent)
{
  ImBuf *source = create_source_image();

  for (const Codec &codec : CODECS) {
    const Vector<uint8_t> encoded = encode(source, codec.codec);
    ASSERT_FALSE(encoded.is_empty()) << codec.name;

    Vector<uint8_t> truncated(encoded.as_span().take_front(encoded.size() * 3 / 5));

    /* Overwrite chunk data in the middle of the file, keeping the header and offset table. */
    Vector<uint8_t> corrupted = encoded;
    for (int64_t i = corrupted.size() / 2; i < corrupted.size() * 2 / 3; i += 7) {
      corrupted[i] ^= 0x5a;
    }

    for (const Vector<uint8_t> *damaged : {&truncated, &corrupted}) {
      const std::string name = std::string(codec.name) +
                               (damaged == &truncated ? "_truncated" : "_corrupted");
      const std::string filepath = write_file((name + ".exr").c_str(), *damaged);

      ImBuf *reference = IMB_load_image_from_memory(
          damaged->data(), damaged->size(), LOAD_FLAGS, name.c_str());
      expect_concurrent_loads_identical(reference, name.c_str(), [&](int64_t i) {
        return (i % 2) ? IMB_load_image_from_filepath(filepath.c_str(), LOAD_FLAGS) :
                         IMB_load_image_from_memory(
                             damaged->data(), damaged->size(), LOAD_FLAGS, name.c_str());
      });
      IMB_freeImBuf(reference);

      /* Thumbnails must not crash either; their result is compared among themselves. */
      ImBuf *thumbnail = IMB_thumb_load_image(filepath.c_str(), 256, nullptr);
      expect_concurrent_loads_identical(thumbnail, name.c_str(), [&](int64_t /*i*/) {
        return IMB_thumb_load_image(filepath.c_str(), 256, nullptr);
      });
      IMB_freeImBuf(thumbnail);
    }
  }

  IMB_freeImBuf(source);
}

}  // namespace blender::imbuf::tests
