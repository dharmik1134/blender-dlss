/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#include <bit>

#include "vk_backend.hh"
#include "vk_context.hh"
#include "vk_resource_pool.hh"
#include "vk_staging_buffer.hh"

namespace blender::gpu {

static size_t staging_bucket_size(const size_t size)
{
  const size_t clamped = std::max(size, VKStagingBufferPool::min_pooled_size);
  if (clamped >= VKStagingBufferPool::max_pooled_size) {
    return VKStagingBufferPool::max_pooled_size;
  }
  return std::bit_ceil(clamped);
}

void VKStagingBufferPool::destroy_entry(VKDevice &device, const VKStagingBufferEntry &entry)
{
  if (entry.allocation == VK_NULL_HANDLE) {
    return;
  }
  VmaAllocator allocator = device.mem_allocator_get();
  if (entry.mapped_memory != nullptr) {
    vmaUnmapMemory(allocator, entry.allocation);
  }
  VkBuffer vk_buffer = entry.resource.vk_handle;
  if (entry.resource.resource_handle != 0) {
    vk_buffer = device.resources.remove_owned_buffer(entry.resource.resource_handle);
  }
  vmaDestroyBuffer(allocator, vk_buffer, entry.allocation);
}

std::optional<VKStagingBufferEntry> VKStagingBufferPool::try_pop_ready(
    const bool is_host_to_device, const size_t min_size, const size_t max_size)
{
  std::scoped_lock lock(mutex_);
  int64_t best_index = -1;
  size_t best_size = SIZE_MAX;
  for (const int64_t i : ready_buffers_.index_range()) {
    const VKStagingBufferEntry &entry = ready_buffers_[i];
    if (entry.is_host_to_device != is_host_to_device) {
      continue;
    }
    if (entry.alloc_size < min_size || entry.alloc_size > max_size) {
      continue;
    }
    if (entry.alloc_size < best_size) {
      best_size = entry.alloc_size;
      best_index = i;
      if (best_size == min_size) {
        break;
      }
    }
  }
  if (best_index < 0) {
    return std::nullopt;
  }
  VKStagingBufferEntry entry = ready_buffers_[best_index];
  ready_buffers_.remove_and_reorder(best_index);
  total_bytes_ -= entry.alloc_size;
  return entry;
}

std::optional<VKStagingBufferEntry> VKStagingBufferPool::acquire(VKDevice &device,
                                                                 const bool is_host_to_device,
                                                                 const size_t min_size)
{
  if (min_size == 0 || min_size > max_pooled_size) {
    return std::nullopt;
  }
  const size_t bucket_size = staging_bucket_size(min_size);
  const size_t max_accept_size = std::min(bucket_size * 2, max_pooled_size);

  if (std::optional<VKStagingBufferEntry> hit = try_pop_ready(
          is_host_to_device, min_size, max_accept_size))
  {
    return hit;
  }

  /* Reclaim any staging buffers whose GPU timeline and render-graph deref have completed. */
  device.reclaim_completed_staging_buffers();

  return try_pop_ready(is_host_to_device, min_size, max_accept_size);
}

void VKStagingBufferPool::recycle(VKDevice &device, VKStagingBufferEntry entry)
{
  if (entry.allocation == VK_NULL_HANDLE) {
    return;
  }
  Vector<VKStagingBufferEntry> evicted;
  {
    std::scoped_lock lock(mutex_);
    if (entry.alloc_size > max_pooled_size) {
      evicted.append(entry);
    }
    else {
      ready_buffers_.append(entry);
      total_bytes_ += entry.alloc_size;
      while (total_bytes_ > max_total_bytes && !ready_buffers_.is_empty()) {
        VKStagingBufferEntry oldest = ready_buffers_.first();
        ready_buffers_.remove(0);
        total_bytes_ -= oldest.alloc_size;
        evicted.append(oldest);
      }
    }
  }
  for (const VKStagingBufferEntry &evicted_entry : evicted) {
    destroy_entry(device, evicted_entry);
  }
}

void VKStagingBufferPool::deinit(VKDevice &device)
{
  Vector<VKStagingBufferEntry> to_destroy;
  {
    std::scoped_lock lock(mutex_);
    to_destroy = std::move(ready_buffers_);
    ready_buffers_.clear();
    total_bytes_ = 0;
  }
  for (const VKStagingBufferEntry &entry : to_destroy) {
    destroy_entry(device, entry);
  }
}

VKStagingBuffer::VKStagingBuffer(const VKBuffer &device_buffer,
                                 Direction direction,
                                 VkDeviceSize device_buffer_offset,
                                 VkDeviceSize region_size)
    : device_buffer_(device_buffer),
      device_buffer_offset_(device_buffer_offset),
      region_size_(region_size == UINT64_MAX ? device_buffer.size_in_bytes() : region_size),
      direction_(direction)
{
  const bool is_h2d = (direction == Direction::HostToDevice);
  VKDevice &device = VKBackend::get().device;

  if (region_size_ > 0 && region_size_ <= VKStagingBufferPool::max_pooled_size) {
    poolable_ = true;
    if (std::optional<VKStagingBufferEntry> pooled = device.staging_buffers.acquire(
            device, is_h2d, size_t(region_size_)))
    {
      host_buffer_.init_from_pooled(pooled->resource,
                                    pooled->allocation,
                                    pooled->mapped_memory,
                                    size_t(region_size_),
                                    pooled->alloc_size);
      return;
    }
  }

  VkBufferUsageFlags usage;
  VmaMemoryUsage vma_memory_usage;
  VmaAllocationCreateFlags vma_allocation_flags = VMA_ALLOCATION_CREATE_MAPPED_BIT;
  switch (direction) {
    case Direction::HostToDevice:
      usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
      vma_memory_usage = VMA_MEMORY_USAGE_AUTO_PREFER_DEVICE;
      vma_allocation_flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_SEQUENTIAL_WRITE_BIT;
      break;
    case Direction::DeviceToHost:
      usage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;
      /* Prefer host cached memory for readback, as uncached memory can be very slow to read on the
       * host. VMA falls back to compatible host visible memory when no cached type is available.
       */
      vma_memory_usage = VMA_MEMORY_USAGE_AUTO_PREFER_HOST;
      vma_allocation_flags |= VMA_ALLOCATION_CREATE_HOST_ACCESS_RANDOM_BIT;
      break;
  }

  const size_t alloc_size = poolable_ ? staging_bucket_size(size_t(region_size_)) :
                                        size_t(region_size_);
  if (host_buffer_.create(
          alloc_size, usage, vma_memory_usage, vma_allocation_flags, 0.4f, false, "StagingBuffer"))
  {
    host_buffer_.set_size_in_bytes(size_t(region_size_));
  }
}

VKStagingBuffer::~VKStagingBuffer()
{
  free();
}

void VKStagingBuffer::copy_to_device(VKContext &context)
{
  BLI_assert(host_buffer_.is_allocated() && host_buffer_.is_mapped());
  /* Ensure host writes are visible to the device on non-coherent memory types; VMA makes this a
   * no-op when the allocation is already host-coherent. */
  host_buffer_.flush();
  render_graph::VKCopyBufferNode::CreateInfo copy_buffer = {};
  copy_buffer.src_buffer = host_buffer_.resource();
  copy_buffer.dst_buffer = device_buffer_.resource();
  copy_buffer.region.dstOffset = device_buffer_offset_;
  copy_buffer.region.size = region_size_;

  context.render_graph().add_node(copy_buffer);
  used_in_render_graph_ = true;
}

void VKStagingBuffer::copy_from_device(VKContext &context)
{
  BLI_assert(host_buffer_.is_allocated() && host_buffer_.is_mapped());
  render_graph::VKCopyBufferNode::CreateInfo copy_buffer = {};
  copy_buffer.src_buffer = device_buffer_.resource();
  copy_buffer.dst_buffer = host_buffer_.resource();
  copy_buffer.region.srcOffset = device_buffer_offset_;
  copy_buffer.region.size = region_size_;

  context.render_graph().add_node(copy_buffer);
  used_in_render_graph_ = true;
}

void VKStagingBuffer::free()
{
  if (!host_buffer_.is_allocated()) {
    return;
  }
  if (poolable_ && host_buffer_.is_mapped()) {
    VKStagingBufferEntry entry;
    entry.resource = host_buffer_.resource();
    entry.allocation = host_buffer_.allocation_get();
    entry.mapped_memory = host_buffer_.mapped_memory_get();
    entry.alloc_size = size_t(host_buffer_.allocated_size_in_bytes());
    entry.is_host_to_device = (direction_ == Direction::HostToDevice);
    host_buffer_.release_to_pool();

    if (used_in_render_graph_) {
      VKDiscardPool::discard_pool_get().discard_staging_buffer_for_reuse(entry);
    }
    else {
      VKDevice &device = VKBackend::get().device;
      device.staging_buffers.recycle(device, entry);
    }
    return;
  }
  host_buffer_.free();
}

}  // namespace blender::gpu
