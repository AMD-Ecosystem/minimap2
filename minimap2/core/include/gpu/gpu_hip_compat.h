// MIT License
//
// Copyright (c) 2023-2026 Advanced Micro Devices, Inc. All rights reserved.
//
// Permission is hereby granted, free of charge, to any person obtaining a copy
// of this software and associated documentation files (the "Software"), to deal
// in the Software without restriction, including without limitation the rights
// to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
// copies of the Software, and to permit persons to whom the Software is
// furnished to do so, subject to the following conditions:
//
// The above copyright notice and this permission notice shall be included in all
// copies or substantial portions of the Software.
//
// THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
// IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
// FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
// AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
// LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
// OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
// SOFTWARE.

// Single shared HIP/CUDA naming-compatibility layer. Chain's GPU sources call
// cuda*-named APIs directly; align's GPU sources (and hip_raii.h) call
// hip*-named APIs directly. This header makes both compile under either
// backend: USEHIP defined -> real HIP, with cuda*-named aliases added; USEHIP
// undefined -> real CUDA Runtime API, with hip*-named aliases added.
//
// Include this instead of <hip/hip_runtime.h> in any GPU source/header that
// needs device/runtime calls.

#ifndef MM_GPU_HIP_COMPAT_H
#define MM_GPU_HIP_COMPAT_H

#include "mm_log.h"

#ifdef USEHIP
#include "hip/hip_runtime.h"

// ---- cuda*-named aliases onto real HIP, for chain's GPU sources ----
#define cudaDeviceProp hipDeviceProp_t
#define cudaGetDeviceProperties hipGetDeviceProperties
#define cudaGetDevice hipGetDevice
#define cudaMalloc hipMalloc
#define cudaMallocAsync hipMallocAsync
#define cudaMemcpy hipMemcpy
#define cudaMemcpyAsync hipMemcpyAsync
#define cudaMemcpyToSymbolAsync hipMemcpyToSymbolAsync
#define cudaMemcpyHostToDevice hipMemcpyHostToDevice
#define cudaMemcpyDeviceToHost hipMemcpyDeviceToHost
#define cudaDeviceSynchronize hipDeviceSynchronize
#define cudaFree hipFree
#define cudaFreeAsync hipFreeAsync
#define cudaMemcpyToSymbol hipMemcpyToSymbol
#define cudaMemset hipMemset
#define cudaMemsetAsync hipMemsetAsync
#define cudaStream_t hipStream_t
#define cudaStreamCreate hipStreamCreate
#define cudaStreamSynchronize hipStreamSynchronize
#define cudaStreamDestroy hipStreamDestroy
#define cudaMallocHost hipHostMalloc
#define cudaFreeHost hipHostFree
#define cudaStreamWaitEvent hipStreamWaitEvent
#define cudaMemGetInfo hipMemGetInfo
#define cudaMemPoolCreate hipMemPoolCreate
#define cudaMemPoolDestroy hipMemPoolDestroy
#define cudaMemPoolProps hipMemPoolProps
#define cudaMallocFromPoolAsync hipMallocFromPoolAsync
#define cudaMemPoolAttr hipMemPoolAttr
#define cudaMemPoolSetAttribute hipMemPoolSetAttribute
#define cudaMemPoolAttrReleaseThreshold hipMemPoolAttrReleaseThreshold
#define cudaDeviceGetDefaultMemPool hipDeviceGetDefaultMemPool
#define cudaWarpSize 64

#else
#include <cuda_runtime.h>

// ---- hip*-named aliases onto real CUDA Runtime API, for align's GPU
// sources, hip_raii.h and chain's gpu_device_descriptor.h ----
typedef cudaError_t hipError_t;
typedef cudaStream_t hipStream_t;
typedef cudaEvent_t hipEvent_t;
typedef cudaMemPool_t hipMemPool_t;
typedef cudaDeviceProp hipDeviceProp_t;
typedef cudaMemPoolProps hipMemPoolProps;
typedef cudaMemPoolAttr hipMemPoolAttr;

#define hipSuccess cudaSuccess
#define hipGetLastError cudaGetLastError
#define hipGetErrorString cudaGetErrorString
#define hipMalloc cudaMalloc
#define hipFree cudaFree
#define hipMallocAsync cudaMallocAsync
#define hipFreeAsync cudaFreeAsync
#define hipMallocFromPoolAsync cudaMallocFromPoolAsync
#define hipHostMalloc cudaHostAlloc
#define hipHostMallocDefault cudaHostAllocDefault
#define hipHostFree cudaFreeHost
#define hipMemcpy cudaMemcpy
#define hipMemcpyAsync cudaMemcpyAsync
#define hipMemcpyHostToDevice cudaMemcpyHostToDevice
#define hipMemcpyDeviceToHost cudaMemcpyDeviceToHost
#define hipMemcpyToSymbol cudaMemcpyToSymbol
#define hipMemcpyToSymbolAsync cudaMemcpyToSymbolAsync
#define hipMemset cudaMemset
#define hipMemsetAsync cudaMemsetAsync
#define hipMemGetInfo cudaMemGetInfo
#define hipDeviceSynchronize cudaDeviceSynchronize
#define hipSetDevice cudaSetDevice
#define hipGetDevice cudaGetDevice
#define hipGetDeviceCount cudaGetDeviceCount
#define hipGetDeviceProperties cudaGetDeviceProperties
#define hipStreamCreate cudaStreamCreate
#define hipStreamSynchronize cudaStreamSynchronize
#define hipStreamDestroy cudaStreamDestroy
#define hipStreamWaitEvent cudaStreamWaitEvent
#define hipEventCreate cudaEventCreate
#define hipEventRecord cudaEventRecord
#define hipEventSynchronize cudaEventSynchronize
#define hipEventElapsedTime cudaEventElapsedTime
#define hipEventDestroy cudaEventDestroy
#define hipMemPoolCreate cudaMemPoolCreate
#define hipMemPoolDestroy cudaMemPoolDestroy
#define hipMemPoolSetAttribute cudaMemPoolSetAttribute
#define hipMemPoolAttrReleaseThreshold cudaMemPoolAttrReleaseThreshold
#define hipDeviceGetDefaultMemPool cudaDeviceGetDefaultMemPool
#define hipDeviceGetAttribute cudaDeviceGetAttribute
#define hipDeviceAttributeWarpSize cudaDevAttrWarpSize
#define hipDeviceAttributePageableMemoryAccess cudaDevAttrPageableMemoryAccess
// AMD-only concept (compute-die count); no CUDA analog. The sentinel makes
// cudaDeviceGetAttribute(..., hipDeviceAttributeNumberOfXccs, ...) fail with
// cudaErrorInvalidValue, which call sites already treat as "attribute
// unavailable, fall back".
#define hipDeviceAttributeNumberOfXccs ((cudaDeviceAttr)-1)

// CUDA (SM 7.0+) requires an explicit active-lane mask on warp shuffles;
// HIP's unmasked form implies "all active lanes", so an all-ones mask is
// the equivalent here.
#define __shfl(var, srcLane) __shfl_sync(0xffffffffu, var, srcLane)
#define __shfl_up(var, delta) __shfl_up_sync(0xffffffffu, var, delta)
#define __shfl_down(var, delta) __shfl_down_sync(0xffffffffu, var, delta)
#define __shfl_xor(var, laneMask) __shfl_xor_sync(0xffffffffu, var, laneMask)

#define cudaWarpSize 32

#endif // USEHIP

#include "mm_gpu_error.h" // shared graceful HIP_OK (gpu_hip_ok)

#endif // MM_GPU_HIP_COMPAT_H
