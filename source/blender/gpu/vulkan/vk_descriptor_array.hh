/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#pragma once

#include "GPU_descriptor_array.hh"

#include "vk_common.hh"

namespace blender::gpu {

class VKBufferDescriptorArray : public BufferDescriptorArray {
 public:
  StorageBuf *storage_buffer;
  Vector<uint64_t> bdas;

  VKBufferDescriptorArray(size_t size, const char *name);
  ~VKBufferDescriptorArray() override;

  void bind(int slot) override;
  void unbind() override;

  struct BufferInfo {
    VKResourceWithHandle<VkBuffer> resource;
    VkDeviceAddress device_address = 0;
  };
  static BufferInfo buffer_info_get(const Buffer &buffer);

  Span<Buffer> buffers() const
  {
    return buffers_.as_span();
  }
};

}  // namespace blender::gpu
