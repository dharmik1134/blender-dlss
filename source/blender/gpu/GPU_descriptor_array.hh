/* SPDX-FileCopyrightText: 2026 Blender Authors.
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 *
 * GPU Descriptor Arrays
 */

#pragma once

#include "BLI_sys_types.hh"
#include "BLI_vector.hh"

#include <variant>

namespace blender {

namespace gpu {
class StorageBuf;
class VertBuf;
class IndexBuf;
class BufferDescriptorArray;
}  // namespace gpu

gpu::BufferDescriptorArray *GPU_buffer_descriptor_array_create(const char *name, size_t size);

void GPU_buffer_descriptor_array_free(gpu::BufferDescriptorArray *&buffer_descriptor_array);

namespace gpu {

/**
 * Implementation of Storage Descriptor Arrays.
 * Base class which is then specialized for each implementation (VK, Metal).
 */
class BufferDescriptorArray {
 public:
  using Buffer = std::variant<std::monostate, StorageBuf *, VertBuf *, IndexBuf *>;

 protected:
  Vector<Buffer> buffers_;
  const char *debug_name_;
  bool needs_update_ = false;

  BufferDescriptorArray(size_t size, const char *name);

  virtual ~BufferDescriptorArray();
  friend void blender::GPU_buffer_descriptor_array_free(gpu::BufferDescriptorArray *&);

 public:
  virtual void resize(size_t new_size);
  virtual void set(size_t index, Buffer buffer);
  virtual void clear();

  virtual void bind(int slot) = 0;
  virtual void unbind() = 0;
};

class BufferDescriptorArrayDeleter {
 public:
  void operator()(BufferDescriptorArray *buffer_descriptor_array)
  {
    GPU_buffer_descriptor_array_free(buffer_descriptor_array);
  }
};

using BufferDescriptorArrayPtr =
    std::unique_ptr<BufferDescriptorArray, BufferDescriptorArrayDeleter>;

}  // namespace gpu
}  // namespace blender
