/* SPDX-FileCopyrightText: 2025 Blender Authors
 *
 * SPDX-License-Identifier: GPL-2.0-or-later */

/** \file
 * \ingroup bke
 */

#include "CLG_log.h"

#include "BLI_generic_array.hh"
#include "BLI_memory_counter.hh"

#include "BKE_list.hh"

#include "GPU_vertex_buffer.hh"

namespace blender::bke {

static CLG_LogRef LOG = {"geom.list"};

/** Create array data that owns the array's buffer. */
static GList::ArrayData array_data_from_garray(GArray<> array)
{
  auto *sharing_info = new ImplicitSharedValue<GArray<>>(std::move(array));
  GList::ArrayData data;
  data.data = sharing_info->data.data();
  data.sharing_info = ImplicitSharingPtr<>(sharing_info);
  return data;
}

GList::ArrayData GList::ArrayData::ForValue(const GPointer &value, const int64_t size)
{
  const CPPType &type = *value.type();
  const void *value_ptr = value.get();

  /* Prefer `calloc` to zeroing after allocation since it is faster. */
  if (memory_is_zero(value_ptr, type.size)) {
    void *buffer = MEM_new_array_zeroed_aligned(size, type.size, type.alignment, __func__);
    return array_data_from_garray(GArray<>(type, buffer, size));
  }
  GArray<> array(type, size, NoInitialization());
  type.fill_construct_n(value_ptr, array.data(), size);
  return array_data_from_garray(std::move(array));
}

GList::ArrayData GList::ArrayData::ForDefaultValue(const CPPType &type, const int64_t size)
{
  return ForValue(GPointer(type, type.default_value()), size);
}

GList::ArrayData GList::ArrayData::ForConstructed(const CPPType &type, const int64_t size)
{
  return array_data_from_garray(GArray<>(type, size));
}

GList::ArrayData GList::ArrayData::ForUninitialized(const CPPType &type, const int64_t size)
{
  return array_data_from_garray(GArray<>(type, size, NoInitialization()));
}

GList::SingleData GList::SingleData::ForValue(const GPointer &value)
{
  const CPPType &type = *value.type();
  /* Use an array with a single element to store the value. */
  GArray<> array(type, 1, NoInitialization());
  type.copy_construct(value.get(), array.data());
  auto *sharing_info = new ImplicitSharedValue<GArray<>>(std::move(array));
  GList::SingleData data;
  data.value = sharing_info->data.data();
  data.sharing_info = ImplicitSharingPtr<>(sharing_info);
  return data;
}

GList::SingleData GList::SingleData::ForDefaultValue(const CPPType &type)
{
  return ForValue(GPointer(type, type.default_value()));
}

GList::GPUArrayOwner::GPUArrayOwner(std::unique_ptr<gpu::VertBuf, gpu::VertBufDeleter> buffer,
                                    const CPPType &type)
    : buffer_(buffer.release()), cpp_type_(&type)
{
#ifndef NDEBUG
  BLI_assert(buffer_ != nullptr);
  BLI_assert(type.is_trivial);
  const GPUVertFormat &format = *GPU_vertbuf_get_format(buffer_);
  BLI_assert(format.packed && !format.deinterleaved);
  BLI_assert(format.stride == type.size);
  int64_t attributes_size = 0;
  for (const int i : IndexRange(format.attr_len)) {
    attributes_size += format.attrs[i].type.size();
  }
  BLI_assert(attributes_size == format.stride);
  BLI_assert(GPU_vertbuf_get_vertex_len(buffer_) > 0);
  BLI_assert(GPU_vertbuf_get_vertex_alloc(buffer_) == GPU_vertbuf_get_vertex_len(buffer_));
#endif
}

GList::GPUArrayOwner::~GPUArrayOwner()
{
  GPU_vertbuf_discard(buffer_);
}

void GList::GPUArrayOwner::delete_self()
{
  MEM_delete(this);
}

const GList::ArrayData &GList::GPUArrayOwner::ensure_cpu_array(
    const FunctionRef<void(GMutableSpan values)> read_values) const
{
  cpu_array_mutex_.ensure([&]() {
    GArray<> values(*cpp_type_, GPU_vertbuf_get_vertex_len(buffer_), NoInitialization());
    read_values(values);
    cpu_array_ = array_data_from_garray(std::move(values));
  });
  return cpu_array_;
}

void GList::resize(const int64_t new_size)
{
  if (std::holds_alternative<GPUData>(data_)) {
    CLOG_FATAL(&LOG, "Lists stored on the GPU can't be resized");
    return;
  }
  if (const auto *array_data = std::get_if<ArrayData>(&data_)) {
    const CPPType &type = *cpp_type_;
    GArray<> new_array(type, new_size, NoInitialization());
    type.copy_construct_n(array_data->data, new_array.data(), std::min(size_, new_size));
    if (size_ < new_size) {
      type.default_construct_n(new_array[size_], new_size - size_);
    }
    data_ = array_data_from_garray(std::move(new_array));
  }
  size_ = new_size;
}

void GList::ensure_array_storage()
{
  if (std::holds_alternative<GPUData>(data_)) {
    CLOG_FATAL(&LOG, "Values stored on the GPU can't be accessed on the CPU");
    return;
  }
  if (const auto *single_data = std::get_if<SingleData>(&data_)) {
    data_ = ArrayData::ForValue(GPointer(*cpp_type_, single_data->value), size_);
  }
}

GVArray GList::varray() const
{
  if (const auto *array_data = std::get_if<ArrayData>(&data_)) {
    return GVArray::from_span(GSpan(*cpp_type_, array_data->data, size_));
  }
  if (const auto *single_data = std::get_if<SingleData>(&data_)) {
    return GVArray::from_single_ref(*cpp_type_, size_, single_data->value);
  }
  CLOG_FATAL(&LOG, "Values stored on the GPU can't be accessed on the CPU");
  return {};
}

void GList::count_memory(MemoryCounter &memory) const
{
  if (const auto *array_data = std::get_if<ArrayData>(&data_)) {
    array_data->count_memory(memory, *cpp_type_, size_);
    return;
  }
  if (const auto *single_data = std::get_if<SingleData>(&data_)) {
    single_data->count_memory(memory, *cpp_type_);
    return;
  }
}

void GList::ArrayData::count_memory(MemoryCounter &memory,
                                    const CPPType &type,
                                    const int64_t size) const
{
  memory.add_shared(this->sharing_info.get(), type.size * size);
}

void GList::SingleData::count_memory(MemoryCounter &memory, const CPPType &type) const
{
  memory.add(type.size);
}

GMutableSpan GList::ArrayData::span_for_write(const CPPType &type, int64_t size)
{
  if (this->sharing_info && !this->sharing_info->is_mutable()) {
    GArray<> new_array(type, size, NoInitialization());
    type.copy_construct_n(this->data, new_array.data(), size);
    *this = array_data_from_garray(std::move(new_array));
  }
  if (this->sharing_info) {
    this->sharing_info->tag_ensured_mutable();
  }
  return {type, const_cast<void *>(this->data), size};
}

GMutablePointer GList::SingleData::value_for_write(const CPPType &type)
{
  if (this->sharing_info && !this->sharing_info->is_mutable()) {
    *this = SingleData::ForValue(GPointer(type, this->value));
  }
  if (this->sharing_info) {
    this->sharing_info->tag_ensured_mutable();
  }
  return GMutablePointer{type, const_cast<void *>(this->value)};
}

std::variant<GSpan, GPointer> GList::values() const
{
  if (const auto *array_data = std::get_if<ArrayData>(&data_)) {
    return GSpan(*cpp_type_, array_data->data, size_);
  }
  if (const auto *single_data = std::get_if<SingleData>(&data_)) {
    return GPointer(*cpp_type_, single_data->value);
  }
  CLOG_FATAL(&LOG, "Values stored on the GPU can't be accessed on the CPU");
  return {};
}

std::variant<GMutableSpan, GMutablePointer> GList::values_for_write()
{
  if (auto *array_data = std::get_if<ArrayData>(&data_)) {
    return array_data->span_for_write(*cpp_type_, size_);
  }
  if (auto *single_data = std::get_if<SingleData>(&data_)) {
    return single_data->value_for_write(*cpp_type_);
  }
  CLOG_FATAL(&LOG, "Values stored on the GPU can't be accessed on the CPU");
  return {};
}

GList::GList(const CPPType &type, DataVariant data, const int64_t size)
    : cpp_type_(&type), data_(std::move(data)), size_(size)
{
#ifndef NDEBUG
  if (const auto *gpu_data = std::get_if<GPUData>(&data_)) {
    BLI_assert(gpu_data->sharing_info);
    BLI_assert(gpu_data->buffer == &gpu_data->sharing_info->buffer());
    BLI_assert(&gpu_data->sharing_info->cpp_type() == &type);
    BLI_assert(GPU_vertbuf_get_vertex_len(gpu_data->buffer) == size);
  }
#endif
}

GList::GList(GList &&other) noexcept
    : cpp_type_(other.cpp_type_),
      data_(std::exchange(other.data_, {})),
      size_(std::exchange(other.size_, 0))
{
}

GList::GList(GArray<> array) : GList(array.type())
{
  size_ = array.size();
  data_ = array_data_from_garray(std::move(array));
}

GList &GList::operator=(GList &&other) noexcept
{
  return move_assign_container(*this, std::move(other));
}

GListPtr GList::create(const CPPType &type, DataVariant data, const int64_t size)
{
  return GListPtr(GList(type, std::move(data), size));
}

GListPtr GList::from_garray(GArray<> array)
{
  return GListPtr(GList(std::move(array)));
}

GListPtr GList::from_single(const GPointer value, const int64_t size)
{
  const CPPType &type = *value.type();
  return GListPtr{GList(type, SingleData::ForValue(value), size)};
}

}  // namespace blender::bke
