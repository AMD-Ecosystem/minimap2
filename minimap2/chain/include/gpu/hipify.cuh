// MIT License
//
// Copyright (c) 2023-2025 Advanced Micro Devices, Inc. All rights reserved.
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

#ifndef __HIPIFY_CUH__
#define __HIPIFY_CUH__

#ifdef USEHIP
#include "hip/hip_runtime.h"
#include "roctracer/roctx.h"
#define     cudaDeviceProp                  hipDeviceProp_t
#define     cudaGetDeviceProperties         hipGetDeviceProperties
#define     cudaMalloc                      hipMalloc
#define     cudaMallocAsync                 hipMallocAsync
#define     cudaMemcpy                      hipMemcpy
#define     cudaMemcpyAsync                 hipMemcpyAsync
#define     cudaMemcpyToSymbolAsync         hipMemcpyToSymbolAsync
#define     cudaMemcpyHostToDevice          hipMemcpyHostToDevice
#define     cudaMemcpyDeviceToHost          hipMemcpyDeviceToHost
#define     cudaDeviceSynchronize           hipDeviceSynchronize
#define     cudaFree                        hipFree
#define     cudaFreeAsync                   hipFreeAsync
#define     cudaMemcpyToSymbol              hipMemcpyToSymbol
#define     cudaMemset                      hipMemset
#define     cudaMemsetAsync                 hipMemsetAsync
#define     cudaStream_t                    hipStream_t
#define     cudaStreamCreate                hipStreamCreate
#define     cudaStreamSynchronize           hipStreamSynchronize
#define     cudaStreamDestroy               hipStreamDestroy
#define     cudaMallocHost                  hipHostMalloc
#define     cudaFreeHost                    hipHostFree
#define     cudaEvent_t                     hipEvent_t
#define     cudaEventCreate                 hipEventCreate
#define     cudaEventRecord                 hipEventRecord
#define     cudaEventQuery                  hipEventQuery
#define     cudaEventDestroy                hipEventDestroy
#define     cudaEventElapsedTime            hipEventElapsedTime
#define     cudaStreamWaitEvent             hipStreamWaitEvent
#define     cudaMemGetInfo                  hipMemGetInfo
#define cudaCheck() {                                                       \
    hipError_t err = hipGetLastError();                                     \
    if (hipSuccess != err) {                                                \
        fprintf(stderr, "Error in %s:%i %s(): %s.\n", __FILE__, __LINE__,   \
                __func__, hipGetErrorString(err));                          \
        fflush(stderr);                                                     \
        exit(EXIT_FAILURE);                                                 \
    }                                                                       \
}
#define     cudaWarpSize                    64
#else
#define cudaCheck() {                                                   \
    cudaError_t err = cudaGetLastError();                               \
    if (cudaSuccess != err) {                                           \
        fprintf(stderr, "Error in %s:%i %s(): %s.\n", __FILE__, __LINE__,\
                __func__, cudaGetErrorString(err));                     \
        fflush(stderr);                                                 \
        exit(EXIT_FAILURE);                                             \
    }                                                                   \
}
#include <cuda.h>

#endif


#endif // __HIPIFY_CUH__
