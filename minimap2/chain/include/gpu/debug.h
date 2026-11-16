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

#ifndef __DEBUG_H__
#define __DEBUG_H__
#include "plutils.h"
#include "chain_priv.h"

#ifdef __cplusplus
extern "C" {
#endif

const char debug_folder[] = "debug";

#ifdef DEBUG_VERBOSE
void debug_print_chain(mm128_t* a, uint64_t* u, int32_t n_u, const char* qname);
void debug_print_backtrack_params(const char* qname, int64_t n, int32_t* f, int64_t* p, int32_t min_cnt, int64_t min_score, float max_drop);
#endif // DEBUG_VERBOSE

#ifdef __cplusplus
}
#endif

#endif // __DEBUG_H__
