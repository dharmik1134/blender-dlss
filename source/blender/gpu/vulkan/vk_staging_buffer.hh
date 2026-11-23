/* SPDX-FileCopyrightText: 2023 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup gpu
 */

#pragma once

#include <optional>

#include "BLI_mutex.hh"
#include "BLI_utility_mixins.hh"
#include "BLI_vector.hh"

#include "vk_buffer.hh"
#include "vk_common.hh"

namespace blender::gpu {

class VKContext;
class VKDevice;

/**
 * Pooled host-visible staging allocation retained across uploads/readbacks until evicted or
 * destroyed at device shutdown.
 */
struct VKStagingBufferEntry {
  VKResourceWithHandle<VkBuffer> resource = {};
  VmaAllocation allocation = VK_NULL_HANDLE;
  void *mapped_memory = nullptr;
  size_t alloc_size = 0;
  bool is_host_to_device = true;
};

/**
 * Device-wide bounded pool of reusable mapped staging buffers.
 *
 * Staging buffers used in a render graph are returned through #VKDiscardPool so they are only
 * recycled after the GPU timeline and render-graph deref for their last submission have completed.
 */
class VKStagingBufferPool {
 public:
  static constexpr size_t min_pooled_size = 64 * 1024;
  static constexpr size_t max_pooled_size = 32 * 1024 * 1024;
  static constexpr size_t max_total_bytes = 128 * 1024 * 1024;

 private:
  Mutex mutex_;
  Vector<VKStagingBufferEntry> ready_buffers_;
  size_t total_bytes_ = 0;

 public:
  /**
   * Acquire an idle pooled staging buffer of at least `min_size` bytes for the requested transfer
   * direction, reclaiming any completed buffers from the device discard pool if needed.
   */
  std::optional<VKStagingBufferEntry> acquire(VKDevice &device,
                                              bool is_host_to_device,
                                              size_t min_size);

  /**
   * Return an idle staging buffer to the pool, evicting oldest entries if the memory budget is
   * exceeded.
   */
  void recycle(VKDevice &device, VKStagingBufferEntry entry);

  /**
   * Destroy all pooled staging buffers during device shutdown.
   */
  void deinit(VKDevice &device);

 private:
  std::optional<VKStagingBufferEntry> try_pop_ready(bool is_host_to_device,
                                                    size_t min_size,
                                                    size_t max_size);
  static void destroy_entry(VKDevice &device, const VKStagingBufferEntry &entry);
};

/**
 * Utility class to copy data from host to device and vise versa.
 *
 * This is a common as buffers on device are more performant than when located inside host memory.
 */
class VKStagingBuffer : public NonCopyable {
 public:
  /**
   * Direction of the transfer.
   */
  enum class Direction {
    /**
     * Transferring data from host to device.
     */
    HostToDevice,
    /**
     * Transferring data from device to host.
     */
    DeviceToHost,
  };

 private:
  /**
   * Reference to the device buffer.
   */
  const VKBuffer &device_buffer_;

  /**
   * The temporary buffer on host for the transfer. Also called the staging buffer.
   */
  VKBuffer host_buffer_;

  VkDeviceSize device_buffer_offset_;
  VkDeviceSize region_size_;
  Direction direction_;
  bool poolable_ = false;
  bool used_in_render_graph_ = false;

 public:
  VKStagingBuffer(const VKBuffer &device_buffer,
                  Direction direction,
                  VkDeviceSize device_buffer_offset = 0,
                  VkDeviceSize region_size = UINT64_MAX);
  ~VKStagingBuffer();

  /**
   * Copy the content of the host buffer to the device buffer.
   */
  void copy_to_device(VKContext &context);

  /**
   * Copy the content of the device buffer to the host buffer.
   */
  void copy_from_device(VKContext &context);

  /**
   * Get the reference to the host buffer to update/load the data.
   */
  VKBuffer &host_buffer_get()
  {
    return host_buffer_;
  }

  /**
   * Free the host memory (or return it to the device staging pool).
   *
   * In case a reference of the staging buffer is kept, but the host resource isn't needed anymore.
   */
  void free();

  VkDeviceSize size_in_bytes_get() const
  {
    return region_size_;
  }
};
}  // namespace blender::gpu
