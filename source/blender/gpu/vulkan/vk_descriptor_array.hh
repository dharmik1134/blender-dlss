/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#pragma once

#include "gpu_descriptor_array_private.hh"

namespace blender::gpu {

class VKBufferDescriptorArray : public BufferDescriptorArray {
 public:
  VKBufferDescriptorArray(size_t size, const char *name);
  ~VKBufferDescriptorArray();

  void bind(int slot) override;
  void unbind() override;
};

}  // namespace blender::gpu
