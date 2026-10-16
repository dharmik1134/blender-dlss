/* SPDX-FileCopyrightText: 2023 Intel Corporation
 *
 * SPDX-License-Identifier: Apache-2.0 */

#if defined(WITH_EMBREE_GPU)
#  undef ccl_gpu_kernel_signature
#  define ccl_gpu_kernel_signature(name, ...) \
    void oneapi_kernel_##name( \
        size_t kernel_global_size, size_t kernel_local_size, sycl::handler &cgh, __VA_ARGS__) \
    { \
      cgh.parallel_for( \
          sycl::nd_range<1>(kernel_global_size, kernel_local_size), \
          [=](sycl::nd_item<1> item, sycl::kernel_handler oneapi_kernel_handler) { \
            KernelParamsOneAPI *ccl_restrict kg = &kernel_params.get(); \
            KernelGlobalsGPU oneapi_kg{oneapi_kernel_handler};

/* The functions read the specialization constants through the kernel handler of their kg. */
#  undef ccl_gpu_kernel_kg
#  define ccl_gpu_kernel_kg (&oneapi_kg)
#endif
