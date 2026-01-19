/**
 * GPU kernel for reversing CIGAR array
 * This file is compiled with hipcc and provides a C-callable wrapper
 */

#include <hip/hip_runtime.h>
#include <stdint.h>

// GPU kernel to reverse CIGAR array in parallel
__global__ void backtrack_cigar_gpu_kernel(uint32_t *cigar, int n_cigar)
{
    int idx = blockIdx.x * blockDim.x + threadIdx.x;
    if (idx < n_cigar / 2) {
        uint32_t tmp = cigar[idx];
        cigar[idx] = cigar[n_cigar - 1 - idx];
        cigar[n_cigar - 1 - idx] = tmp;
    }
}

// C-callable wrapper function
extern "C" void reverse_cigar_gpu(uint32_t *cigar, int n_cigar)
{
    uint32_t *d_cigar = nullptr;
    
    // Allocate device memory
    hipMalloc(&d_cigar, n_cigar * sizeof(uint32_t));
    
    // Copy CIGAR to device
    hipMemcpy(d_cigar, cigar, n_cigar * sizeof(uint32_t), hipMemcpyHostToDevice);
    
    // Launch kernel
    int blockSize = 256;
    int gridSize = (n_cigar + blockSize - 1) / blockSize;
    backtrack_cigar_gpu_kernel<<<gridSize, blockSize>>>(d_cigar, n_cigar);
    
    // Copy result back to host
    hipMemcpy(cigar, d_cigar, n_cigar * sizeof(uint32_t), hipMemcpyDeviceToHost);
    
    // Free device memory
    hipFree(d_cigar);
}
