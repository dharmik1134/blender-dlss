/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#include "gpu_backend.hh"
#include "gpu_descriptor_array_private.hh"

namespace blender {

/* -------------------------------------------------------------------- */
/** \name Creation & Deletion
 * \{ */

namespace gpu {

BufferDescriptorArray::BufferDescriptorArray(size_t size, const char *name)
    : buffers(size), debug_name(name)
{
}

BufferDescriptorArray::~BufferDescriptorArray() = default;

void BufferDescriptorArray::resize(size_t new_size)
{
  buffers.resize(new_size);

  needs_update_ = true;
}

void BufferDescriptorArray::set(size_t index, Buffer buffer)
{
  if (index >= size_t(buffers.size())) {
    buffers.resize(std::max(index + 1, size_t(buffers.size()) * 2));
  }
  buffers[index] = buffer;

  needs_update_ = true;
}

void BufferDescriptorArray::clear()
{
  buffers.fill({});

  needs_update_ = true;
}

}  // namespace gpu

/** \} */

/* -------------------------------------------------------------------- */
/** \name Public API
 * \{ */

using namespace blender::gpu;

gpu::BufferDescriptorArray *GPU_buffer_descriptor_array_create(const char *name, size_t size)
{
  return GPUBackend::get()->buffer_descriptor_array_alloc(size, name);
}

void GPU_buffer_descriptor_array_resize(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                        size_t new_size)
{
  buffer_descriptor_array->resize(new_size);
}

void GPU_buffer_descriptor_array_set(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                     size_t index,
                                     gpu::StorageBuf *storage_buffer)
{
  buffer_descriptor_array->set(index, storage_buffer);
}

void GPU_buffer_descriptor_array_set(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                     size_t index,
                                     gpu::VertBuf *vertex_buffer)
{
  buffer_descriptor_array->set(index, vertex_buffer);
}

void GPU_buffer_descriptor_array_set(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                     size_t index,
                                     gpu::IndexBuf *index_buffer)
{
  buffer_descriptor_array->set(index, index_buffer);
}

void GPU_buffer_descriptor_array_bind(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                      int slot)
{
  buffer_descriptor_array->bind(slot);
}

void GPU_buffer_descriptor_array_unbind(gpu::BufferDescriptorArray *buffer_descriptor_array)
{
  buffer_descriptor_array->unbind();
}

void GPU_buffer_descriptor_array_clear(gpu::BufferDescriptorArray *buffer_descriptor_array)
{
  buffer_descriptor_array->clear();
}

void GPU_buffer_descriptor_array_free(gpu::BufferDescriptorArray *&buffer_descriptor_array)
{
  if (buffer_descriptor_array) {
    delete buffer_descriptor_array;
    buffer_descriptor_array = nullptr;
  }
}

/** \} */

}  // namespace blender
