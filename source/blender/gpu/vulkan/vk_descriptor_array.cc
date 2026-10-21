/* SPDX-FileCopyrightText: 2026 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#include "vk_descriptor_array.hh"

namespace blender::gpu {

VKBufferDescriptorArray::VKBufferDescriptorArray(size_t size, const char *name)
    : BufferDescriptorArray(size, name)
{
}

VKBufferDescriptorArray::~VKBufferDescriptorArray() = default;

void VKBufferDescriptorArray::bind(int /*slot*/)
{
  /* TODO: Bind to the state manager. */
}

void VKBufferDescriptorArray::unbind()
{
  /* TODO: Unbind from the state manager. */
}

}  // namespace blender::gpu
