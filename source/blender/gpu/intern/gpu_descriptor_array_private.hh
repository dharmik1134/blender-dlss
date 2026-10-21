/* SPDX-FileCopyrightText: 2022 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#pragma once

#include "BLI_sys_types.hh"
#include "BLI_vector.hh"

namespace blender::gpu {

class StorageBuf;

/**
 * Implementation of Storage Descriptor Arrays.
 * Base class which is then specialized for each implementation (VK, Metal).
 */
class BufferDescriptorArray {
 public:
  Vector<StorageBuf *> buffers;
  const char *debug_name;
  bool needs_update_ = false;

  BufferDescriptorArray(size_t size, const char *name);
  virtual ~BufferDescriptorArray();

  virtual void resize(size_t new_size);
  virtual void set(size_t index, gpu::StorageBuf *storage_buffer);
  virtual void clear();

  virtual void bind(int slot) = 0;
  virtual void unbind() = 0;
};

}  // namespace blender::gpu
