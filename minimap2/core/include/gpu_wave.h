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

#ifndef MM_GPU_WAVE_H
#define MM_GPU_WAVE_H

/* Wavefront width of the target being compiled for.
 *
 * DEVICE CODE ONLY. The __GFX<n>__ macros are compiler predefines that exist
 * only in a device compilation pass, so the host pass of a HIP build resolves
 * this to the fallback and the value is meaningless there. Host code must ask
 * the runtime instead (hipDeviceAttributeWarpSize).
 *
 * GCN and CDNA (gfx8/gfx9) are 64 lanes; RDNA (gfx10 and later) is 32, as is an
 * NVIDIA warp, which is where the fallback lands under nvcc. */
#if defined(__GFX8__) || defined(__GFX9__)
#define MM_GPU_WAVE_SIZE 64
#else
#define MM_GPU_WAVE_SIZE 32
#endif

/* Narrowest wavefront any supported target can have. A count that scales as
 * blockDim/waveSize is LARGEST on the narrowest wavefront, so arrays indexed by
 * wavefront id must be sized with this bound rather than MM_GPU_WAVE_SIZE. */
#define MM_GPU_MIN_WAVE_SIZE 32

/* Block width of the extd2 multialign kernel. Shared with the launch site so
 * the per-wavefront arrays and the launch cannot drift apart. Must stay a
 * multiple of 64 so it divides evenly on either wavefront width. */
#define MM_GPU_EXTD2_BLOCK 512

#endif /* MM_GPU_WAVE_H */
