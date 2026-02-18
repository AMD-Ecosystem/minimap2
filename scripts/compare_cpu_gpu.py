#!/usr/bin/env python3

# MIT License
#
# Copyright (c) 2023-2025 Advanced Micro Devices, Inc. All rights reserved.
#
# Permission is hereby granted, free of charge, to any person obtaining a copy
# of this software and associated documentation files (the "Software"), to deal
# in the Software without restriction, including without limitation the rights
# to use, copy, modify, merge, publish, distribute, sublicense, and/or sell
# copies of the Software, and to permit persons to whom the Software is
# furnished to do so, subject to the following conditions:
#
# The above copyright notice and this permission notice shall be included in all
# copies or substantial portions of the Software.
#
# THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND, EXPRESS OR
# IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF MERCHANTABILITY,
# FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. IN NO EVENT SHALL THE
# AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY CLAIM, DAMAGES OR OTHER
# LIABILITY, WHETHER IN AN ACTION OF CONTRACT, TORT OR OTHERWISE, ARISING FROM,
# OUT OF OR IN CONNECTION WITH THE SOFTWARE OR THE USE OR OTHER DEALINGS IN THE
# SOFTWARE.

"""
Compare CPU-only vs GPU profiling results from analyze_stages.py.

Prints a comparison showing:
- All CPU functions in each mode
- GPU kernels in GPU mode
- Functions replaced by GPU
- Speedup analysis

Usage:
    python3 compare_cpu_gpu.py <cpu_analysis.json> <gpu_analysis.json>

Example:
    python3 compare_cpu_gpu.py /tmp/mm2_cpu/analysis.json /tmp/mm2_gpu/analysis.json
"""

import argparse
import json
import sys
from pathlib import Path
from typing import Dict
from datetime import datetime


def format_duration(us: float) -> str:
    """Format duration in human-readable form."""
    if us == 0:
        return "-"
    if abs(us) < 1000:
        return f"{us:.2f}µs"
    elif abs(us) < 1_000_000:
        return f"{us/1000:.2f}ms"
    else:
        return f"{us/1_000_000:.2f}s"


def load_analysis(path: Path) -> dict:
    """Load analysis.json file."""
    with open(path) as f:
        return json.load(f)


def extract_trace_functions(data: dict) -> Dict[str, dict]:
    """Extract all trace functions from analysis data."""
    funcs = {}
    for stage, sdata in data.get('stages', {}).items():
        for func in sdata.get('trace_functions', []):
            name = func.get('name', '')
            if name:
                if name not in funcs:
                    funcs[name] = {
                        'time_us': 0,
                        'count': 0,
                        'file': func.get('file', ''),
                        'stage': stage
                    }
                funcs[name]['time_us'] += func.get('duration_us', 0)
                funcs[name]['count'] += func.get('count', 0)
    return funcs


def extract_gpu_kernels(data: dict) -> Dict[str, dict]:
    """Extract all GPU kernels from analysis data."""
    kernels = {}
    for stage, sdata in data.get('stages', {}).items():
        for kernel in sdata.get('gpu_kernels', []):
            name = kernel.get('name', '')
            if name:
                # Shorten kernel name for display
                short_name = name.split('(')[0] if '(' in name else name
                if short_name not in kernels:
                    kernels[short_name] = {
                        'full_name': name,
                        'time_us': 0,
                        'count': 0,
                        'stage': stage
                    }
                kernels[short_name]['time_us'] += kernel.get('duration_us', 0)
                kernels[short_name]['count'] += kernel.get('count', 0)
    return kernels


def print_comparison(cpu_path: Path, gpu_path: Path):
    """Print comparison report to stdout."""
    cpu_data = load_analysis(cpu_path)
    gpu_data = load_analysis(gpu_path)
    
    # Extract functions and kernels
    cpu_funcs = extract_trace_functions(cpu_data)
    gpu_funcs = extract_trace_functions(gpu_data)
    gpu_kernels = extract_gpu_kernels(gpu_data)
    
    # Reclassify gpu_chain_* functions to chaining stage
    for name, info in gpu_funcs.items():
        if 'gpu_chain' in name.lower() and info.get('stage') == 'gpu_other':
            info['stage'] = 'chaining'
    
    # Get summary data
    cpu_summary = cpu_data.get('summary', {})
    gpu_summary = gpu_data.get('summary', {})
    
    cpu_total = cpu_summary.get('total_trace_time_us', 0)
    gpu_total = gpu_summary.get('total_trace_time_us', 0)
    gpu_kernel_total = gpu_summary.get('total_gpu_time_us', 0)
    
    # Header
    print("=" * 100)
    print("MINIMAP2 CPU vs GPU PROFILING COMPARISON")
    print("=" * 100)
    print(f"Generated: {datetime.now().strftime('%Y-%m-%d %H:%M:%S')}")
    print(f"CPU Analysis: {cpu_path}")
    print(f"GPU Analysis: {gpu_path}")
    print()
    
    # Overall Summary
    print("=" * 100)
    print("SECTION 1: OVERALL SUMMARY")
    print("=" * 100)
    print()
    print(f"{'Metric':<40} {'CPU Mode':>20} {'GPU Mode':>20} {'Difference':>15}")
    print("-" * 100)
    print(f"{'Total Trace Time':<40} {format_duration(cpu_total):>20} {format_duration(gpu_total):>20} {format_duration(cpu_total - gpu_total):>15}")
    print(f"{'GPU Kernel Time':<40} {'-':>20} {format_duration(gpu_kernel_total):>20} {'-':>15}")
    
    if gpu_total > 0:
        speedup = cpu_total / gpu_total
        if speedup >= 1:
            print(f"{'Overall Speedup':<40} {'-':>20} {'-':>20} {speedup:>14.2f}x")
        else:
            print(f"{'Overall Slowdown':<40} {'-':>20} {'-':>20} {1/speedup:>14.2f}x")
    print()
    
    # Per-stage summary
    print("Per-Stage Timing:")
    print(f"{'Stage':<20} {'CPU Time':>15} {'GPU Time':>15} {'GPU Kernel':>15} {'Speedup':>10}")
    print("-" * 80)
    
    for stage in ['seeding', 'chaining', 'alignment', 'io', 'gpu_other', 'other']:
        cpu_stage = cpu_data.get('stages', {}).get(stage, {})
        gpu_stage = gpu_data.get('stages', {}).get(stage, {})
        
        cpu_time = cpu_stage.get('trace_time_us', 0)
        gpu_time = gpu_stage.get('trace_time_us', 0)
        gpu_kernel = gpu_stage.get('gpu_time_us', 0)
        
        if cpu_time == 0 and gpu_time == 0:
            continue
        
        speedup = cpu_time / gpu_time if gpu_time > 0 else 0
        speedup_str = f"{speedup:.2f}x" if speedup > 0 else "-"
        
        print(f"{stage.upper():<20} {format_duration(cpu_time):>15} {format_duration(gpu_time):>15} {format_duration(gpu_kernel):>15} {speedup_str:>10}")
    print()
    
    # Section 2: CPU-Only Functions
    print("=" * 100)
    print("SECTION 2: CPU-ONLY MODE - ALL TRACED FUNCTIONS")
    print("=" * 100)
    print()
    
    stages_cpu = {}
    for name, info in cpu_funcs.items():
        stage = info['stage']
        if stage not in stages_cpu:
            stages_cpu[stage] = []
        stages_cpu[stage].append((name, info))
    
    for stage in ['seeding', 'chaining', 'alignment', 'io', 'gpu_other', 'other']:
        if stage not in stages_cpu:
            continue
        funcs = stages_cpu[stage]
        funcs.sort(key=lambda x: -x[1]['time_us'])
        
        total_time = sum(f[1]['time_us'] for f in funcs)
        print(f"--- {stage.upper()} ({format_duration(total_time)} total, {len(funcs)} functions) ---")
        print(f"{'Function':<40} {'Time':>15} {'Calls':>10} {'File':<30}")
        print("-" * 100)
        
        for name, info in funcs:
            print(f"{name:<40} {format_duration(info['time_us']):>15} {info['count']:>10} {info['file']:<30}")
        print()
    
    # Section 3: GPU Mode Functions
    print("=" * 100)
    print("SECTION 3: GPU MODE - ALL TRACED FUNCTIONS")
    print("=" * 100)
    print()
    
    stages_gpu = {}
    for name, info in gpu_funcs.items():
        stage = info['stage']
        if stage not in stages_gpu:
            stages_gpu[stage] = []
        stages_gpu[stage].append((name, info))
    
    for stage in ['seeding', 'chaining', 'alignment', 'io', 'gpu_other', 'other']:
        if stage not in stages_gpu:
            continue
        funcs = stages_gpu[stage]
        funcs.sort(key=lambda x: -x[1]['time_us'])
        
        total_time = sum(f[1]['time_us'] for f in funcs)
        print(f"--- {stage.upper()} ({format_duration(total_time)} total, {len(funcs)} functions) ---")
        print(f"{'Function':<40} {'Time':>15} {'Calls':>10} {'File':<30}")
        print("-" * 100)
        
        for name, info in funcs:
            print(f"{name:<40} {format_duration(info['time_us']):>15} {info['count']:>10} {info['file']:<30}")
        print()
    
    # Section 4: GPU Kernels
    print("=" * 100)
    print("SECTION 4: GPU MODE - GPU KERNELS")
    print("=" * 100)
    print()
    
    if gpu_kernels:
        kernels_by_stage = {}
        for name, info in gpu_kernels.items():
            stage = info['stage']
            if stage not in kernels_by_stage:
                kernels_by_stage[stage] = []
            kernels_by_stage[stage].append((name, info))
        
        for stage in ['seeding', 'chaining', 'alignment', 'io', 'gpu_other', 'other']:
            if stage not in kernels_by_stage:
                continue
            kernels = kernels_by_stage[stage]
            kernels.sort(key=lambda x: -x[1]['time_us'])
            
            total_time = sum(k[1]['time_us'] for k in kernels)
            print(f"--- {stage.upper()} ({format_duration(total_time)} total, {len(kernels)} kernels) ---")
            print(f"{'Kernel':<60} {'Time':>15} {'Calls':>10}")
            print("-" * 90)
            
            for name, info in kernels:
                display_name = name[:57] + "..." if len(name) > 60 else name
                print(f"{display_name:<60} {format_duration(info['time_us']):>15} {info['count']:>10}")
            print()
    else:
        print("No GPU kernels found.")
        print()
    
    # Section 5: Function Comparison
    print("=" * 100)
    print("SECTION 5: FUNCTION COMPARISON (CPU vs GPU)")
    print("=" * 100)
    print()
    
    all_funcs = set(cpu_funcs.keys()) | set(gpu_funcs.keys())
    
    replaced = []
    increased = []
    new_gpu = []
    
    for name in all_funcs:
        cpu_info = cpu_funcs.get(name)
        gpu_info = gpu_funcs.get(name)
        
        if cpu_info and not gpu_info:
            replaced.append((name, cpu_info, None))
        elif gpu_info and not cpu_info:
            new_gpu.append((name, None, gpu_info))
        else:
            cpu_time = cpu_info['time_us']
            gpu_time = gpu_info['time_us']
            if cpu_time > 0 and gpu_time / cpu_time > 10:
                increased.append((name, cpu_info, gpu_info))
    
    # Functions replaced by GPU
    print("### 5.1 CPU FUNCTIONS REPLACED BY GPU")
    print()
    if replaced:
        replaced.sort(key=lambda x: -x[1]['time_us'])
        print(f"{'Function':<40} {'CPU Time':>15} {'Stage':<15} {'File':<25}")
        print("-" * 100)
        total_replaced = 0
        for name, cpu_info, _ in replaced:
            print(f"{name:<40} {format_duration(cpu_info['time_us']):>15} {cpu_info['stage']:<15} {cpu_info['file']:<25}")
            total_replaced += cpu_info['time_us']
        print("-" * 100)
        print(f"{'TOTAL REPLACED':<40} {format_duration(total_replaced):>15}")
    else:
        print("(No functions completely replaced)")
    print()
    
    # Functions with GPU overhead
    print("### 5.2 FUNCTIONS WITH GPU OVERHEAD")
    print()
    if increased:
        increased.sort(key=lambda x: -(x[2]['time_us'] - x[1]['time_us']))
        print(f"{'Function':<35} {'CPU Time':>12} {'GPU Time':>12} {'Overhead':>12} {'Stage':<12}")
        print("-" * 90)
        for name, cpu_info, gpu_info in increased[:15]:
            overhead = gpu_info['time_us'] - cpu_info['time_us']
            print(f"{name:<35} {format_duration(cpu_info['time_us']):>12} {format_duration(gpu_info['time_us']):>12} {format_duration(overhead):>12} {cpu_info['stage']:<12}")
    else:
        print("(No functions with significant overhead)")
    print()
    
    # New GPU-only functions
    print("### 5.3 NEW FUNCTIONS IN GPU MODE")
    print()
    if new_gpu:
        new_gpu.sort(key=lambda x: -x[2]['time_us'])
        print(f"{'Function':<40} {'GPU Time':>15} {'Stage':<15} {'File':<25}")
        print("-" * 100)
        for name, _, gpu_info in new_gpu:
            print(f"{name:<40} {format_duration(gpu_info['time_us']):>15} {gpu_info['stage']:<15} {gpu_info['file']:<25}")
    else:
        print("(No new GPU-only functions)")
    print()
    
    # Section 6: Summary
    print("=" * 100)
    print("SECTION 6: SUMMARY")
    print("=" * 100)
    print()
    
    total_replaced_time = sum(cpu_funcs.get(name, {}).get('time_us', 0) for name, _, _ in replaced)
    total_kernel_time = sum(k['time_us'] for k in gpu_kernels.values())
    
    print(f"  • CPU functions replaced by GPU: {len(replaced)}")
    print(f"  • Total CPU compute time replaced: {format_duration(total_replaced_time)}")
    print(f"  • Total GPU kernel time: {format_duration(total_kernel_time)}")
    print()
    
    if cpu_total > gpu_total:
        print(f"  ✓ GPU mode is {cpu_total/gpu_total:.2f}x FASTER overall")
    else:
        print(f"  ✗ GPU mode is {gpu_total/cpu_total:.2f}x SLOWER overall")
    print()
    print("=" * 100)


def main():
    parser = argparse.ArgumentParser(
        description="Compare CPU vs GPU profiling results",
        formatter_class=argparse.RawDescriptionHelpFormatter
    )
    
    parser.add_argument('cpu_analysis', type=Path, help='Path to CPU-only analysis.json')
    parser.add_argument('gpu_analysis', type=Path, help='Path to GPU analysis.json')
    
    args = parser.parse_args()
    
    # Validate inputs
    if not args.cpu_analysis.exists():
        print(f"Error: CPU analysis file not found: {args.cpu_analysis}", file=sys.stderr)
        sys.exit(1)
    if not args.gpu_analysis.exists():
        print(f"Error: GPU analysis file not found: {args.gpu_analysis}", file=sys.stderr)
        sys.exit(1)
    
    # Print comparison
    print_comparison(args.cpu_analysis, args.gpu_analysis)


if __name__ == '__main__':
    main()
