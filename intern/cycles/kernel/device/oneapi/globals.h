/* SPDX-FileCopyrightText: 2021-2022 Intel Corporation
 *
 * SPDX-License-Identifier: Apache-2.0 */

/* Constant Globals */

#pragma once

#include "kernel/types.h"

#include "kernel/integrator/state.h"
#include "kernel/util/profiler.h"

#include "util/color.h"
#include "util/types_image.h"

CCL_NAMESPACE_BEGIN

/* Passed to the functions as kg: the kernel handler of the kernels that read specialization
 * constants (see context_intersect_begin.h), nullptr for the other kernels. */
struct KernelGlobalsGPU {
  sycl::kernel_handler kernel_handler;
};
using KernelGlobals = ccl_global KernelGlobalsGPU *ccl_restrict;

/* The scene data, as the kernel parameters of CUDA. SYCL has no constant memory: they are in a
 * device global, set by the host with oneapi_set_kernel_params(). The kernels call the functions
 * of ONEAPIKernelContext on it, so that the functions read it through `this`, a pointer the
 * kernels load once. */
struct KernelParamsOneAPI {
#define KERNEL_DATA_ARRAY(type, name) const type *__##name;
#define KERNEL_DATA_ARRAY_WRITABLE(type, name) type *__##name;
#include "kernel/data_arrays.h"
  IntegratorStateGPU __integrator_state;
  KernelData __data;
};

sycl::ext::oneapi::experimental::device_global<KernelParamsOneAPI> kernel_params;

#define kernel_data (__data)
#define kernel_integrator_state (__integrator_state)

/* data lookup defines */

#define kernel_data_fetch(name, index) __##name[(index)]
#define kernel_data_write(name, index, value) __##name[(index)] = (value)
#define kernel_data_array(name) __##name

CCL_NAMESPACE_END
