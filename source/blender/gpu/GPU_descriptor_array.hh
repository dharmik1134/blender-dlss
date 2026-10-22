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

namespace blender {

namespace gpu {
class StorageBuf;
class VertBuf;
class IndexBuf;
class BufferDescriptorArray;
/* class TextureDescriptorArray; TODO */
}  // namespace gpu

gpu::BufferDescriptorArray *GPU_buffer_descriptor_array_create(const char *name, size_t size);

void GPU_buffer_descriptor_array_resize(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                        size_t new_size);

void GPU_buffer_descriptor_array_set(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                     size_t index,
                                     gpu::StorageBuf *storage_buffer);
void GPU_buffer_descriptor_array_set(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                     size_t index,
                                     gpu::VertBuf *vertex_buffer);
void GPU_buffer_descriptor_array_set(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                     size_t index,
                                     gpu::IndexBuf *index_buffer);

void GPU_buffer_descriptor_array_bind(gpu::BufferDescriptorArray *buffer_descriptor_array,
                                      int slot);

void GPU_buffer_descriptor_array_unbind(gpu::BufferDescriptorArray *buffer_descriptor_array);

void GPU_buffer_descriptor_array_clear(gpu::BufferDescriptorArray *buffer_descriptor_array);

void GPU_buffer_descriptor_array_free(gpu::BufferDescriptorArray *&buffer_descriptor_array);

}  // namespace blender
