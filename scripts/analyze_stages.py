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
Minimap2 Stage Analyzer

Profiles the minimap2 pipeline by classifying CPU and GPU functions into
6 stages: seeding, chaining, alignment, I/O, gpu_other, and other.
Uses up to 3 profiling backends (each independently skippable):

  - Intel VTune (ITT): CPU hotspot functions with time attribution
  - rocprofv3: GPU kernels, HIP API calls, ROCTX markers
  - Trace logs: Lightweight timing from spdlog trace output

Pipeline stage classification is auto-discovered by scanning minimap2
source code for MM_PROFILE_SEED/CHAIN/ALIGN/IO/GPU macros at runtime.

Arguments:
  -m, --minimap2 PATH    Path to minimap2 (auto-detected if omitted)
  -o, --output DIR       Output directory for results
  -f, --format FMT       Output format: text or json (default: text)
  --no-vtune             Skip VTune profiling
  --no-rocprof           Skip rocprofv3 GPU profiling
  --no-trace             Skip trace log timing
  --reuse-data           Reuse existing profiles from output dir (no re-run)
  --min-duration US      Filter functions below this duration in us (default: 0)
  mm_args                Minimap2 arguments (placed after -- separator)

Prerequisites:
  - Intel VTune (vtune) on PATH -- skipped gracefully if absent
  - rocprofv3 on PATH -- skipped gracefully if absent
  - minimap2 built with profile preset for trace logs
  - ptrace capability required in containers (for VTune/rocprof)

Output:
  {output_dir}/analysis.json     Structured analysis (always saved)
  {output_dir}/vtune_*/           VTune raw data
  {output_dir}/rocprof_*/         rocprofv3 raw data
  {output_dir}/trace.log          Trace timing log
  stdout                          Text summary (if --format text)

Key behaviors:
  - Forces -t 1 and -a flags for reproducible single-threaded profiling
  - Gracefully falls back if VTune or rocprofv3 are not installed
  - Classifies GPU kernels by ROCTX marker context + name patterns
  - Aggregates call counts and durations per function
  - Filters out external library functions (spdlog, STL, system)

Usage:
    python analyze_stages.py [options] -- <minimap2 args>

Examples:
    # CPU-only analysis
    python analyze_stages.py -- -ax map-ont ref.fa reads.fa

    # With GPU chaining
    python analyze_stages.py -- -ax map-ont --gpu-chain --gpu-cfg gpu/gpu_config.json --gpu-align ref.fa reads.fa

    # Skip VTune (rocprof + trace only)
    python analyze_stages.py --no-vtune -- -ax map-ont --gpu-chain --gpu-cfg gpu/gpu_config.json --gpu-align ref.fa reads.fa

    # Reuse saved profiles, just regenerate analysis
    python analyze_stages.py --reuse-data -o /tmp/mm2_analysis
"""

import argparse
import json
import os
import re
import subprocess
import sys
import tempfile
from dataclasses import dataclass, field
from datetime import datetime
from pathlib import Path
from typing import Any, Dict, List, Optional, Set, Tuple

from stage_defs import PIPELINE_STAGES, PROFILE_MACRO_TO_STAGE

# =============================================================================
# Constants
# =============================================================================

# Cache for discovered task-to-stage mapping
_task_to_stage_cache: Optional[Dict[str, str]] = None


def _discover_task_to_stage() -> Dict[str, str]:
    """Discover task-to-stage mapping by scanning source code for MM_PROFILE_* macros."""
    global _task_to_stage_cache
    if _task_to_stage_cache is not None:
        return _task_to_stage_cache
    
    # Find the minimap2 source directory
    script_dir = Path(__file__).parent
    workspace_root = script_dir.parent
    minimap2_dir = workspace_root / 'minimap2'
    
    # Pattern to match MM_PROFILE_SEED("name"), MM_PROFILE_CHAIN("name"), etc.
    pattern = re.compile(r'MM_PROFILE_(SEED|CHAIN|ALIGN|IO|GPU)\s*\(\s*"([^"]+)"\s*\)')
    
    mapping: Dict[str, str] = {}
    
    if minimap2_dir.exists():
        # Scan all .c and .cpp files
        for ext in ['*.c', '*.cpp']:
            for src_file in minimap2_dir.glob(f'**/{ext}'):
                try:
                    content = src_file.read_text(errors='ignore')
                    for match in pattern.finditer(content):
                        macro_type = match.group(1)  # SEED, CHAIN, ALIGN, IO, GPU
                        task_name = match.group(2)   # The task name in quotes
                        
                        macro_name = f'MM_PROFILE_{macro_type}'
                        stage = PROFILE_MACRO_TO_STAGE.get(macro_name, 'other')
                        mapping[task_name] = stage
                except Exception:
                    pass
    
    # Add worker_* tasks based on their suffix
    mapping['worker_seed'] = 'seeding'
    mapping['worker_chain'] = 'chaining'
    mapping['worker_align'] = 'alignment'
    
    # Add I/O tasks
    mapping['bseq_read'] = 'io'
    mapping['bseq_write'] = 'io'
    
    # Fallback if scanning failed
    if not mapping:
        mapping = {
            'worker_seed': 'seeding', 'worker_chain': 'chaining', 'worker_align': 'alignment',
            'bseq_read': 'io', 'bseq_write': 'io',
        }
    
    _task_to_stage_cache = mapping
    return mapping


def get_task_to_stage() -> Dict[str, str]:
    """Get the task-to-stage mapping (cached after first call)."""
    return _discover_task_to_stage()



# Minimum duration threshold (microseconds) - filter out noise below this
# Set to 0 to show all functions regardless of duration
MIN_DURATION_US = 0


# =============================================================================
# Data Classes
# =============================================================================

@dataclass
class TraceEvent:
    """Trace log event for timing."""
    timestamp: datetime
    event_type: str  # 'enter' or 'exit'
    function: str
    file: str
    line: int
    duration_us: float = 0.0  # Duration in microseconds (for exit events)


@dataclass
class FunctionTiming:
    """Function timing from trace logs."""
    name: str
    file: str
    line: int
    duration_us: float
    call_count: int = 1
    children: List['FunctionTiming'] = field(default_factory=list)


@dataclass
class CPUFunction:
    """CPU function identified by VTune."""
    name: str
    module: str
    cpu_time_ms: float
    cpu_time_pct: float
    source_file: str = ''
    source_line: int = 0


@dataclass
class GPUFunction:
    """GPU function/kernel identified by rocprofv3."""
    name: str
    category: str  # 'kernel', 'hip_api', 'marker', 'memory'
    duration_ns: int
    call_count: int = 1
    extra: Dict[str, Any] = field(default_factory=dict)


@dataclass
class StageInfo:
    """Pipeline stage information."""
    name: str
    # Timing from trace logs
    trace_functions: List[FunctionTiming] = field(default_factory=list)
    total_trace_time_us: float = 0.0
    # CPU functions from VTune
    vtune_functions: List[CPUFunction] = field(default_factory=list)
    # GPU functions from rocprofv3
    gpu_kernels: List[GPUFunction] = field(default_factory=list)
    gpu_api_calls: List[GPUFunction] = field(default_factory=list)
    gpu_markers: List[GPUFunction] = field(default_factory=list)
    total_gpu_time_us: float = 0.0


# =============================================================================
# Trace Log Parser (for timing)
# =============================================================================

class TraceLogParser:
    """Parses minimap2 trace logs for timing information.
    
    Supports trace formats (spdlog pattern: [timestamp] [trace] [file:line] msg):
    - Enter: [timestamp] [trace] [file.c:line] >> func_name
    - Exit:  [timestamp] [trace] [file.c:line] << func_name [duration]
    
    Duration formats: 165.306us, 4.661ms, 1.234s, 801ns
    """
    
    @staticmethod
    def parse_duration_to_us(duration_str: str) -> float:
        """Parse duration string like '165.306us', '4.661ms', '1.234s', '801ns' to microseconds."""
        if not duration_str:
            return 0.0
        
        duration_str = duration_str.strip()
        
        # Try to extract number and unit
        match = re.match(r'([\d.]+)\s*(ns|us|µs|ms|s)', duration_str, re.IGNORECASE)
        if not match:
            return 0.0
        
        value = float(match.group(1))
        unit = match.group(2).lower()
        
        if unit == 'ns':
            return value / 1000.0
        elif unit in ('us', 'µs'):
            return value
        elif unit == 'ms':
            return value * 1000.0
        elif unit == 's':
            return value * 1_000_000.0
        else:
            return 0.0
    
    # Pattern for enter events: [timestamp] [trace] [file:line] >> func_name
    ENTER_PATTERN = re.compile(
        r'\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\] \[trace\] '
        r'\[(\w+\.\w+):(\d+)\]\s*'
        r'>>\s*(\w+)'
    )
    
    # Pattern for exit events: [timestamp] [trace] [file:line] << func_name [duration]
    # Duration formats: [165.306us], [4.661ms], [1.234s], [801ns]
    EXIT_PATTERN = re.compile(
        r'\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\] \[trace\] '
        r'\[(\w+\.\w+):(\d+)\]\s*'
        r'<<\s*'
        r'(?:(\w*)\s*)?'           # Optional function name (may be empty)
        r'\[([^\]]+)\]'            # Duration in brackets (required)
    )
    
    # Fallback pattern for exit without duration
    EXIT_PATTERN_NO_DURATION = re.compile(
        r'\[(\d{4}-\d{2}-\d{2} \d{2}:\d{2}:\d{2}\.\d{3})\] \[trace\] '
        r'\[(\w+\.\w+):(\d+)\]\s*'
        r'<<'
    )
    
    def __init__(self):
        self.events: List[TraceEvent] = []
    
    def reset(self):
        """Reset parser state for reuse."""
        self.events = []
    
    
    def parse_output(self, output: str) -> List[FunctionTiming]:
        """Parse trace output and build function timing hierarchy."""
        self.reset()  # Clear any previous state
        lines = output.split('\n')
        
        # Collect events
        for line in lines:
            # Skip lines without trace level
            if '[trace]' not in line:
                continue
            
            # Try enter pattern first
            match = self.ENTER_PATTERN.search(line)
            if match:
                timestamp_str, file_name, line_num, func_name = match.groups()
                timestamp = datetime.strptime(timestamp_str, '%Y-%m-%d %H:%M:%S.%f')
                self.events.append(TraceEvent(
                    timestamp=timestamp,
                    event_type='enter',
                    function=func_name,
                    file=file_name,
                    line=int(line_num)
                ))
                continue
            
            # Try exit pattern with duration
            match = self.EXIT_PATTERN.search(line)
            if match:
                timestamp_str, file_name, line_num, func_name, duration_str = match.groups()
                timestamp = datetime.strptime(timestamp_str, '%Y-%m-%d %H:%M:%S.%f')
                duration_us = self.parse_duration_to_us(duration_str)
                self.events.append(TraceEvent(
                    timestamp=timestamp,
                    event_type='exit',
                    function=func_name or '',
                    file=file_name,
                    line=int(line_num),
                    duration_us=duration_us
                ))
                continue
            
            # Try fallback pattern without duration (old format)
            match = self.EXIT_PATTERN_NO_DURATION.search(line)
            if match:
                timestamp_str, file_name, line_num = match.groups()
                timestamp = datetime.strptime(timestamp_str, '%Y-%m-%d %H:%M:%S.%f')
                self.events.append(TraceEvent(
                    timestamp=timestamp,
                    event_type='exit',
                    function='',
                    file=file_name,
                    line=int(line_num),
                    duration_us=0.0
                ))
        
        # Match enter/exit and set durations
        # call_stack tracks (enter_event, FunctionTiming placeholder)
        call_stack: List[Tuple[TraceEvent, FunctionTiming]] = []
        root_calls: List[FunctionTiming] = []
        
        for event in self.events:
            if event.event_type == 'enter':
                # Create a placeholder FunctionTiming
                func_timing = FunctionTiming(
                    name=event.function,
                    file=event.file,
                    line=event.line,
                    duration_us=0  # Will be set on exit
                )
                
                # If we have a parent on the stack, add this as a child
                if call_stack:
                    call_stack[-1][1].children.append(func_timing)
                else:
                    # This is a root-level function
                    root_calls.append(func_timing)
                
                # Push onto stack
                call_stack.append((event, func_timing))
                
            elif event.event_type == 'exit' and call_stack:
                # Pop from stack and use parsed duration from trace log
                enter_event, func_timing = call_stack.pop()
                # Use the duration from the exit event (parsed from trace log)
                # This is more accurate than calculating from timestamps
                if event.duration_us > 0:
                    func_timing.duration_us = event.duration_us
                else:
                    # Fallback to timestamp-based calculation (less accurate)
                    func_timing.duration_us = (event.timestamp - enter_event.timestamp).total_seconds() * 1_000_000
        
        return root_calls


# =============================================================================
# VTune Parser (for CPU function identification)
# =============================================================================

@dataclass
class TaskTiming:
    """ITT task timing from VTune."""
    name: str
    stage: str
    duration_s: float
    call_count: int
    
    
class VTuneParser:
    """Parses Intel VTune results for CPU function identification."""
    
    def __init__(self, result_dir: str):
        self.result_dir = Path(result_dir)
        self.functions: List[CPUFunction] = []
        self.task_timing: List[TaskTiming] = []
    
    def _get_cpu_freq(self, cursor=None) -> float:
        """Get CPU frequency in Hz. Tries VTune metadata, /proc/cpuinfo, then defaults."""
        # Try VTune metadata if cursor provided
        if cursor:
            try:
                cursor.execute("SELECT * FROM dd_core_frequency LIMIT 1")
                row = cursor.fetchone()
                if row:
                    # VTune stores frequency in various formats
                    return float(row[0]) * 1e6 if row[0] < 1e6 else float(row[0])
            except Exception:
                pass
        
        # Try /proc/cpuinfo on Linux
        try:
            with open('/proc/cpuinfo', 'r') as f:
                for line in f:
                    if 'cpu MHz' in line:
                        mhz = float(line.split(':')[1].strip())
                        return mhz * 1e6
        except Exception:
            pass
        
        # Default to 2.4 GHz
        return 2.4e9
        
    def parse_sqlite_tasks(self) -> List[TaskTiming]:
        """Parse task timing directly from VTune SQLite database (most accurate)."""
        try:
            import sqlite3
        except ImportError:
            return []
        
        # Find the SQLite database
        db_path = self.result_dir / 'sqlite-db' / 'dicer.db'
        if not db_path.exists():
            # Try to find it
            for db_file in self.result_dir.glob('**/*.db'):
                db_path = db_file
                break
        
        if not db_path.exists():
            return []
        
        try:
            conn = sqlite3.connect(str(db_path))
            cursor = conn.cursor()
            
            # Get task types (ITT task names)
            cursor.execute('SELECT rowid, name FROM dd_task_type')
            task_types = {row[0]: row[1] for row in cursor.fetchall()}
            
            if not task_types:
                conn.close()
                return []
            
            # Aggregate task_data by task type (attr field maps to task type)
            cursor.execute('''
                SELECT attr, 
                       COUNT(*) as count,
                       SUM(end_tsc - start_tsc) as total_tsc
                FROM task_data
                GROUP BY attr
            ''')
            
            # Try to get CPU frequency from VTune metadata, fallback to /proc/cpuinfo, then default
            CPU_FREQ = self._get_cpu_freq(cursor)
            
            tasks = []
            for row in cursor.fetchall():
                attr, count, total_tsc = row
                task_name = task_types.get(attr, f'unknown_{attr}')
                stage = get_task_to_stage().get(task_name, 'other')
                duration_s = total_tsc / CPU_FREQ if total_tsc else 0
                
                tasks.append(TaskTiming(
                    name=task_name,
                    stage=stage,
                    duration_s=duration_s,
                    call_count=count
                ))
            
            conn.close()
            self.task_timing = sorted(tasks, key=lambda t: -t.duration_s)
            return self.task_timing
            
        except Exception as e:
            print(f"Warning: Error parsing VTune SQLite database: {e}")
            return []
    
    def parse_functions_by_task_timestamp(self) -> Dict[str, List[CPUFunction]]:
        """Correlate CPU functions with ITT tasks using timestamp data from SQLite.
        
        Returns dict of task_name -> list of CPUFunction that executed within that task's time range.
        This eliminates the need for hardcoded pattern matching.
        """
        try:
            import sqlite3
        except ImportError:
            return {}
        
        db_path = self.result_dir / 'sqlite-db' / 'dicer.db'
        if not db_path.exists():
            for db_file in self.result_dir.glob('**/*.db'):
                db_path = db_file
                break
        
        if not db_path.exists():
            return {}
        
        try:
            conn = sqlite3.connect(str(db_path))
            cursor = conn.cursor()
            
            # Get task types (ITT task names)
            cursor.execute('SELECT rowid, name FROM dd_task_type')
            task_types = {row[0]: row[1] for row in cursor.fetchall()}
            
            if not task_types:
                conn.close()
                return {}
            
            # Get all task time ranges, sorted by start time
            cursor.execute('''
                SELECT tt.name, td.start_tsc, td.end_tsc
                FROM task_data td
                JOIN dd_task_type tt ON td.attr = tt.rowid
                ORDER BY td.start_tsc
            ''')
            task_intervals = [(start, end, name) for name, start, end in cursor.fetchall()]
            
            if not task_intervals:
                conn.close()
                return {}
            
            # Stage priority for tie-breaking (higher = more specific, wins)
            stage_priority = {'alignment': 3, 'chaining': 2, 'seeding': 1, 'io': 0, 'other': -1}
            
            def find_tasks_for_band(band_start, band_end):
                """Find the best matching task for a band's time range.
                
                Returns list with single (task_name, 1.0) tuple for the best match.
                Only attributes to ONE task to avoid incorrect stage assignments.
                Prefers tasks from more specific stages (alignment > chaining > seeding).
                """
                best_task = None
                best_overlap = 0
                best_priority = -2
                
                for task_start, task_end, task_name in task_intervals:
                    # Check for any overlap
                    overlap_start = max(band_start, task_start)
                    overlap_end = min(band_end, task_end)
                    
                    if overlap_start < overlap_end:
                        overlap_duration = overlap_end - overlap_start
                        
                        # Get stage priority (alignment > chaining > seeding)
                        stage = get_task_to_stage().get(task_name, 'other')
                        priority = stage_priority.get(stage, -1)
                        
                        # Prefer higher priority stage, then larger overlap
                        if priority > best_priority or (priority == best_priority and overlap_duration > best_overlap):
                            best_task = task_name
                            best_overlap = overlap_duration
                            best_priority = priority
                
                if best_task:
                    return [(best_task, 1.0)]
                return [('__unassigned__', 1.0)]
            
            # Get function info
            cursor.execute('''
                SELECT rowid, name FROM dd_function
            ''')
            func_names = {row[0]: row[1] for row in cursor.fetchall()}
            
            cursor.execute('''
                SELECT rowid, name FROM dd_source_file
            ''')
            source_files = {row[0]: row[1] for row in cursor.fetchall()}
            
            cursor.execute('''
                SELECT rowid, src_file FROM dd_function
            ''')
            func_source = {row[0]: source_files.get(row[1], '') for row in cursor.fetchall()}
            
            # Get bands with their timestamps and function data
            # Each band has a time range and links to cpu_data_agg_data via rowid
            cursor.execute('''
                SELECT 
                    b.start_tsc,
                    b.end_tsc,
                    d.attr as func_id,
                    d.duration
                FROM cpu_data_agg_band b
                JOIN cpu_data_agg_data d ON d.rowid BETWEEN b.data_start_rowid AND b.data_end_rowid
                WHERE d.duration > 0
            ''')
            
            # Aggregate: task -> func_name -> {duration_ns, source_file}
            task_func_data: Dict[str, Dict[str, Dict]] = {}
            
            for start_tsc, end_tsc, func_id, duration in cursor.fetchall():
                # Find all overlapping tasks and distribute duration proportionally
                task_overlaps = find_tasks_for_band(start_tsc, end_tsc)
                
                func_name = func_names.get(func_id, f'func_{func_id}')
                source_file = func_source.get(func_id, '')
                
                for task_name, fraction in task_overlaps:
                    allocated_duration = duration * fraction
                    
                    if task_name not in task_func_data:
                        task_func_data[task_name] = {}
                    
                    if func_name not in task_func_data[task_name]:
                        task_func_data[task_name][func_name] = {
                            'duration_ns': 0,
                            'source_file': source_file
                        }
                    
                    task_func_data[task_name][func_name]['duration_ns'] += allocated_duration
            
            conn.close()
            
            # Convert to CPUFunction objects
            result: Dict[str, List[CPUFunction]] = {}
            for task_name, funcs in task_func_data.items():
                result[task_name] = []
                for func_name, data in funcs.items():
                    result[task_name].append(CPUFunction(
                        name=func_name,
                        module='',
                        cpu_time_ms=data['duration_ns'] / 1_000_000,  # ns to ms
                        cpu_time_pct=0.0,
                        source_file=data['source_file'],
                        source_line=0
                    ))
                # Sort by CPU time descending
                result[task_name].sort(key=lambda f: -f.cpu_time_ms)
            
            return result
            
        except Exception as e:
            print(f"Warning: Error correlating functions with tasks: {e}")
            import traceback
            traceback.print_exc()
            return {}
        
    def generate_report(self) -> bool:
        """Generate CSV report from VTune results."""
        csv_path = self.result_dir / 'hotspots.csv'
        cmd = [
            'vtune', '-report', 'hotspots',
            '-result-dir', str(self.result_dir),
            '-format', 'csv',
            '-report-output', str(csv_path)
        ]
        try:
            result = subprocess.run(cmd, capture_output=True, text=True, timeout=120)
            return result.returncode == 0 and csv_path.exists()
        except (subprocess.TimeoutExpired, FileNotFoundError):
            return False
    
    def parse_csv(self, csv_path: Path) -> List[CPUFunction]:
        """Parse VTune CSV report."""
        functions = []
        if not csv_path.exists():
            return functions
            
        with open(csv_path, 'r') as f:
            lines = f.readlines()
        
        # Find header
        header_idx = 0
        for i, line in enumerate(lines):
            if 'Function' in line or 'function' in line.lower():
                header_idx = i
                break
        
        if header_idx >= len(lines) - 1:
            return functions
        
        # Auto-detect delimiter (VTune uses tabs, not commas)
        header_line = lines[header_idx].strip()
        delimiter = '\t' if '\t' in header_line else ','
        header = header_line.split(delimiter)
        
        for line in lines[header_idx + 1:]:
            if not line.strip():
                continue
            values = line.strip().split(delimiter)
            if len(values) < len(header):
                continue
            row = dict(zip(header, values))
            
            try:
                name = row.get('Function', row.get('function', 'unknown'))
                module = row.get('Module', row.get('module', ''))
                
                cpu_time_str = row.get('CPU Time', row.get('Self CPU Time', '0'))
                cpu_time_ms = float(cpu_time_str.replace('s', '').replace('m', '').strip()) * 1000
                
                cpu_pct_str = row.get('CPU Time:Self', row.get('% CPU Time', '0'))
                cpu_pct = float(cpu_pct_str.replace('%', '').strip())
                
                functions.append(CPUFunction(
                    name=name,
                    module=module,
                    cpu_time_ms=cpu_time_ms,
                    cpu_time_pct=cpu_pct,
                    source_file=row.get('Source File', ''),
                    source_line=int(row.get('Source Line', 0) or 0)
                ))
            except (ValueError, KeyError):
                continue
                
        return functions
    
    
    def parse_all(self) -> List[CPUFunction]:
        """Parse all VTune results."""
        if self.generate_report():
            csv_path = self.result_dir / 'hotspots.csv'
            self.functions = self.parse_csv(csv_path)
        
        if not self.functions:
            for csv_file in self.result_dir.glob('**/*.csv'):
                self.functions.extend(self.parse_csv(csv_file))
        
        self.functions.sort(key=lambda f: -f.cpu_time_ms)
        return self.functions
    


# =============================================================================
# rocprofv3 Parser (for GPU function identification)
# =============================================================================

class RocprofParser:
    """Parses rocprofv3 results for GPU function identification."""
    
    def __init__(self, output_dir: str):
        self.output_dir = Path(output_dir)
        self.functions: List[GPUFunction] = []
        
    def parse_sqlite(self, db_path: Path) -> List[GPUFunction]:
        """Parse rocprofv3 SQLite database."""
        functions = []
        
        try:
            import sqlite3
        except ImportError:
            return functions
            
        if not db_path.exists():
            return functions
            
        try:
            conn = sqlite3.connect(str(db_path))
            conn.row_factory = sqlite3.Row
            cursor = conn.cursor()
            
            cursor.execute("SELECT name FROM sqlite_master WHERE type='table'")
            tables = [row[0] for row in cursor.fetchall()]
            
            def find_table(patterns):
                for table in tables:
                    for pattern in patterns:
                        if pattern.lower() in table.lower():
                            return table
                return None
            
            # Get string table
            string_map = {}
            string_table = find_table(['rocpd_string', 'string'])
            if string_table:
                try:
                    cursor.execute(f'SELECT id, string FROM "{string_table}"')
                    for row in cursor.fetchall():
                        string_map[row['id']] = row['string']
                except (sqlite3.Error, KeyError, IndexError):
                    pass
            
            # Get kernel symbol info for name resolution
            # kernel_symbol table has: id, kernel_name, display_name
            kernel_symbols = {}
            symbol_table = find_table(['rocpd_info_kernel_symbol', 'kernel_symbol'])
            if symbol_table:
                try:
                    cursor.execute(f'SELECT * FROM "{symbol_table}"')
                    cols = [desc[0] for desc in cursor.description]
                    for row in cursor.fetchall():
                        row_dict = dict(zip(cols, row))
                        kid = row_dict.get('id')
                        # Prefer display_name, fallback to kernel_name
                        name = row_dict.get('display_name') or row_dict.get('kernel_name', f"kernel_{kid}")
                        if kid:
                            kernel_symbols[kid] = name
                except (sqlite3.Error, KeyError, TypeError):
                    pass
            
            # Parse kernel dispatches
            # kernel_dispatch table has: kernel_id which maps to kernel_symbol.id
            kernel_table = find_table(['rocpd_kernel_dispatch', 'kernel_dispatch'])
            if kernel_table:
                try:
                    cursor.execute(f'SELECT * FROM "{kernel_table}"')
                    cols = [desc[0] for desc in cursor.description]
                    for row in cursor.fetchall():
                        row_dict = dict(zip(cols, row))
                        
                        # Get kernel name from kernel_symbols map
                        kernel_id = row_dict.get('kernel_id')
                        name = kernel_symbols.get(kernel_id, f"kernel_{kernel_id}")
                        
                        start = row_dict.get('start', row_dict.get('begin', 0))
                        end = row_dict.get('end', start)
                        
                        if start and end:
                            functions.append(GPUFunction(
                                name=str(name),
                                category='kernel',
                                duration_ns=int(end - start),
                                extra=row_dict
                            ))
                except (sqlite3.Error, KeyError, TypeError, ValueError):
                    pass
            
            # Parse regions (HIP API calls with timing)
            # These are API-level calls like hipMemcpy, hipMalloc, etc.
            region_table = find_table(['rocpd_region', 'region'])
            if region_table:
                try:
                    cursor.execute(f'SELECT * FROM "{region_table}"')
                    cols = [desc[0] for desc in cursor.description]
                    for row in cursor.fetchall():
                        row_dict = dict(zip(cols, row))
                        name_id = row_dict.get('name_id', row_dict.get('string_id'))
                        name = string_map.get(name_id, str(name_id)) if name_id else 'unknown'
                        
                        # Skip internal roctx API calls (these are the push/pop, not markers)
                        if name.startswith('roctx'):
                            continue
                        
                        start = row_dict.get('start', row_dict.get('begin', 0))
                        end = row_dict.get('end', start)
                        
                        if start and end:
                            # Categorize: HIP APIs go to hip_api, others to marker
                            if name.startswith('hip') or name.startswith('hsa') or name.startswith('__hip'):
                                category = 'hip_api'
                            else:
                                category = 'marker'
                            
                            functions.append(GPUFunction(
                                name=str(name),
                                category=category,
                                duration_ns=int(end - start),
                                extra=row_dict
                            ))
                except (sqlite3.Error, KeyError, TypeError, ValueError):
                    pass
            
            # Parse HIP API calls
            event_table = find_table(['rocpd_event', 'event'])
            if event_table:
                try:
                    cursor.execute(f'SELECT * FROM "{event_table}"')
                    cols = [desc[0] for desc in cursor.description]
                    for row in cursor.fetchall():
                        row_dict = dict(zip(cols, row))
                        name_id = row_dict.get('name_id', row_dict.get('function_id'))
                        name = string_map.get(name_id, f"api_{name_id}") if name_id else 'unknown'
                        
                        start = row_dict.get('start', row_dict.get('begin', 0))
                        end = row_dict.get('end', start)
                        
                        if start and end:
                            functions.append(GPUFunction(
                                name=str(name),
                                category='hip_api',
                                duration_ns=int(end - start),
                                extra=row_dict
                            ))
                except (sqlite3.Error, KeyError, TypeError, ValueError):
                    pass
            
            # Parse memory copies
            memcpy_table = find_table(['rocpd_memory_copy', 'memory_copy'])
            if memcpy_table:
                try:
                    cursor.execute(f'SELECT * FROM "{memcpy_table}"')
                    cols = [desc[0] for desc in cursor.description]
                    for row in cursor.fetchall():
                        row_dict = dict(zip(cols, row))
                        kind = row_dict.get('direction', row_dict.get('kind', 'memcpy'))
                        
                        start = row_dict.get('start', row_dict.get('begin', 0))
                        end = row_dict.get('end', start)
                        
                        if start and end:
                            functions.append(GPUFunction(
                                name=f"memcpy_{kind}",
                                category='memory',
                                duration_ns=int(end - start),
                                extra=row_dict
                            ))
                except (sqlite3.Error, KeyError, TypeError, ValueError):
                    pass
            
            conn.close()
        except Exception as e:
            print(f"Warning: Error parsing rocprofv3 database: {e}")
            
        return functions
    
    def parse_all(self) -> List[GPUFunction]:
        """Parse all rocprofv3 output."""
        if not self.output_dir.exists():
            return []
        
        for db_file in self.output_dir.glob('**/*.db'):
            self.functions.extend(self.parse_sqlite(db_file))
        
        return self.functions


# =============================================================================
# Stage Analyzer
# =============================================================================

class StageAnalyzer:
    """Categorizes functions into pipeline stages.
    
    Uses get_task_to_stage() for mapping ITT/ROCTX task names to stages.
    The mapping is discovered dynamically from MM_PROFILE_* macros in source code.
    All other functions are classified by timestamp correlation with these tasks.
    """
    
    def __init__(self):
        self.stages: Dict[str, StageInfo] = {}
        for name in PIPELINE_STAGES:
            self.stages[name] = StageInfo(name=name)
    
    def classify_by_task(self, task_name: str) -> str:
        """Classify by ITT/ROCTX task name."""
        task_to_stage = get_task_to_stage()
        if task_name in task_to_stage:
            return task_to_stage[task_name]
        # Try partial match for the main worker tasks
        task_lower = task_name.lower()
        for task, stage in task_to_stage.items():
            if task.lower() in task_lower or task_lower in task.lower():
                return stage
        return 'other'
    
    def classify_gpu_marker(self, name: str) -> str:
        """Classify a ROCTX marker into a stage (used for GPU kernel context)."""
        return self.classify_by_task(name)
    
    def analyze(self, trace_funcs: List[FunctionTiming], 
                vtune_funcs: List[CPUFunction],
                gpu_funcs: List[GPUFunction],
                vtune_tasks: Optional[Dict[str, List[CPUFunction]]] = None):
        """Analyze and categorize all functions.
        
        Args:
            trace_funcs: Function timing from trace logs
            vtune_funcs: CPU functions from VTune (pattern-matched)
            gpu_funcs: GPU functions from rocprofv3
            vtune_tasks: Optional dict of ITT task -> functions (preferred for classification)
        """
        
        # Process trace timing - trace functions inherit stage from parent
        # Only top-level tasks (worker_seed, worker_chain, etc.) define stages
        # Child functions inherit their parent's stage
        def process_trace(funcs: List[FunctionTiming], parent_stage: Optional[str] = None):
            for func in funcs:
                # Try to classify by task name first
                stage = self.classify_by_task(func.name)
                
                # If not a known task and we have a parent stage, inherit it
                if stage == 'other' and parent_stage is not None:
                    stage = parent_stage
                
                self.stages[stage].trace_functions.append(func)
                self.stages[stage].total_trace_time_us += func.duration_us
                
                # Children inherit this function's stage
                if func.children:
                    process_trace(func.children, stage)
        
        process_trace(trace_funcs)
        
        # Process VTune CPU functions
        # vtune_tasks: dict of ITT task name -> list of functions that executed within that task
        # Functions are classified by:
        # 1. Function name/source patterns (most reliable for minimap2 functions)
        # 2. Task timestamp correlation (fallback)
        if vtune_tasks:
            for task_name, funcs in vtune_tasks.items():
                task_stage = 'other' if task_name.startswith('__') else self.classify_by_task(task_name)
                
                for func in funcs:
                    # First try to classify by function name patterns (most reliable)
                    func_stage = get_stage_from_function_name(func.name)
                    
                    # If no match, try source file path
                    if not func_stage:
                        func_stage = get_stage_from_source_path(func.source_file)
                    
                    # If still no match, use task-based classification
                    if not func_stage:
                        func_stage = task_stage
                    
                    self.stages[func_stage].vtune_functions.append(func)
        elif vtune_funcs:
            # No timestamp correlation available - classify by function name/source
            for func in vtune_funcs:
                func_stage = get_stage_from_function_name(func.name)
                if not func_stage:
                    func_stage = get_stage_from_source_path(func.source_file)
                if not func_stage:
                    func_stage = 'other'
                self.stages[func_stage].vtune_functions.append(func)
        
        # Sort GPU functions by start time to track marker context
        gpu_funcs_sorted = sorted(gpu_funcs, key=lambda f: f.extra.get('start', 0))
        
        # Track active marker for context
        active_marker_stage = None
        
        def classify_kernel_by_name(kernel_name: str) -> str:
            """Classify GPU kernel by name pattern (fallback when ROCTX context unavailable).
            
            Kernel names indicate their purpose:
            - score_generation_*, range_selection_* -> chaining (GPU chain algorithm)
            - ksw_extd2_gpu, ksw_extz2_gpu -> alignment (GPU DP alignment)
            - __amd_rocclr_* -> internal (memory ops, not user kernels)
            """
            name_lower = kernel_name.lower()
            
            # Chaining kernels
            if any(p in name_lower for p in ['score_generation', 'range_selection', 'plchain']):
                return 'chaining'
            
            # Alignment kernels
            if any(p in name_lower for p in ['ksw_ext', 'ksw2', 'alignment', 'backtrack', 'cigar']):
                return 'alignment'
            
            # Internal ROCm kernels - don't classify
            if name_lower.startswith('__amd_rocclr'):
                return 'gpu_other'
            
            return 'gpu_other'
        
        # Process GPU functions with ROCTX marker context
        # GPU kernels are classified based on:
        # 1. ROCTX marker context if available (worker_seed, worker_chain, worker_align)
        # 2. Kernel name pattern matching as fallback
        for func in gpu_funcs_sorted:
            if func.category == 'marker':
                # Update active marker stage from ROCTX markers
                marker_stage = self.classify_gpu_marker(func.name)
                if marker_stage != 'other':
                    active_marker_stage = marker_stage
                stage = marker_stage if marker_stage != 'other' else 'gpu_other'
                self.stages[stage].gpu_markers.append(func)
            elif func.category == 'kernel':
                # Use ROCTX marker context for kernel classification, fallback to name pattern
                if active_marker_stage and active_marker_stage != 'other':
                    stage = active_marker_stage
                else:
                    # Fallback: classify by kernel name pattern
                    stage = classify_kernel_by_name(func.name)
                self.stages[stage].gpu_kernels.append(func)
                self.stages[stage].total_gpu_time_us += func.duration_ns / 1000
            else:
                # HIP API calls - use marker context or gpu_other
                if active_marker_stage and active_marker_stage != 'other':
                    stage = active_marker_stage
                else:
                    stage = 'gpu_other'
                self.stages[stage].gpu_api_calls.append(func)


# =============================================================================
# Execution Functions
# =============================================================================

def check_tool(name: str) -> bool:
    """Check if a tool is available."""
    try:
        # For vtune, just check if it exists (--version can be slow)
        if name == 'vtune':
            result = subprocess.run(['which', name], capture_output=True, timeout=5)
            return result.returncode == 0
        result = subprocess.run([name, '--version'], capture_output=True, timeout=5)
        return result.returncode == 0
    except (subprocess.TimeoutExpired, FileNotFoundError, OSError):
        return False


def normalize_args_for_profiling(mm_args: List[str]) -> List[str]:
    """Normalize minimap2 arguments for profiling.
    
    Enforces:
    - Single-threaded mode (-t 1) for accurate profiling:
      - Avoids timing overlaps between threads
      - Provides consistent, reproducible results
      - Simplifies stage timing correlation
    - SAM output (-a) to trigger CIGAR alignment:
      - Without -a, alignment stage is skipped (no CIGAR computation)
      - GPU alignment kernels require -a to be triggered
    """
    args = list(mm_args)  # Copy to avoid modifying original
    
    # Remove any existing -t or --threads arguments
    i = 0
    while i < len(args):
        if args[i] in ('-t', '--threads'):
            # Remove -t and its value
            args.pop(i)
            if i < len(args) and not args[i].startswith('-'):
                args.pop(i)
        elif args[i].startswith('-t') and len(args[i]) > 2:
            # Handle -t4 format
            args.pop(i)
        else:
            i += 1
    
    # Check if -a or -c (CIGAR output) is already present
    has_cigar_output = any(arg in ('-a', '-c', '--sam', '--cs') for arg in args)
    
    # Build normalized args: -t 1 first, then -a if needed
    normalized = ['-t', '1']
    if not has_cigar_output:
        normalized.append('-a')  # SAM output to trigger CIGAR alignment
    
    return normalized + args


def run_minimap2_trace(minimap2_path: str, mm_args: List[str]) -> str:
    """Run minimap2 and capture trace output.
    
    Args:
        minimap2_path: Path to minimap2 executable
        mm_args: Arguments to pass to minimap2
    
    Returns:
        stderr output containing trace logs
    """
    cmd = [minimap2_path] + mm_args
    print(f"[Trace] Running: {' '.join(cmd)}")
    result = subprocess.run(cmd, capture_output=True, text=True)
    return result.stderr


def run_vtune(minimap2_path: str, mm_args: List[str], output_dir: str) -> bool:
    """Run minimap2 under VTune.
    
    Note: VTune requires ptrace access. In containers or restricted environments,
    you may need to set: sudo sysctl kernel.yama.ptrace_scope=0
    """
    import shutil
    
    # Try software sampling (doesn't require hardware PMU access)
    cmd = [
        'vtune', '-collect', 'hotspots',
        '-knob', 'sampling-mode=sw',
        '-knob', 'enable-stack-collection=true',
        '-result-dir', output_dir,
        '--', minimap2_path
    ] + mm_args
    
    print(f"[VTune] Running: vtune -collect hotspots ...")
    try:
        result = subprocess.run(cmd, capture_output=True, text=True)
        
        if result.returncode == 0:
            return True
        
        # Check for ptrace error
        if 'ptrace' in result.stderr.lower():
            print("[VTune] Error: ptrace access denied. In containers, run:")
            print("        sudo sysctl kernel.yama.ptrace_scope=0")
            print("        Or run VTune on a host system without container restrictions.")
        elif result.stderr:
            print(f"[VTune] Error: {result.stderr[:200]}")
        
        # Clean up failed result directory
        if os.path.exists(output_dir):
            shutil.rmtree(output_dir)
        return False
        
    except FileNotFoundError:
        print("[VTune] Not found")
        return False


def run_rocprofv3(minimap2_path: str, mm_args: List[str], output_dir: str) -> bool:
    """Run minimap2 under rocprofv3.
    
    Captures kernel dispatches, HIP API calls, memory operations, and ROCTX markers.
    Returns True only if profiling succeeded and produced output files.
    """
    os.makedirs(output_dir, exist_ok=True)
    
    cmd = [
        'rocprofv3',
        '--kernel-trace',       # GPU kernel dispatches
        '--hip-trace',          # HIP API calls  
        '--memory-copy-trace',  # Memory transfer operations
        '--marker-trace',       # ROCTX markers
        '--kernel-rename',      # Rename kernels with enclosing ROCTX region names
        '-d', output_dir,
        '--', minimap2_path
    ] + mm_args
    
    print(f"[rocprofv3] Running: rocprofv3 --kernel-trace --hip-trace --marker-trace ...")
    try:
        result = subprocess.run(cmd, capture_output=True, text=True)
        
        # Check if any database files were produced
        db_files = list(Path(output_dir).glob('**/*.db'))
        if db_files:
            return True
        
        if result.returncode != 0:
            if result.stderr:
                print(f"[rocprofv3] Warning: {result.stderr[:200]}")
        return False
        
    except FileNotFoundError:
        print("[rocprofv3] Warning: rocprofv3 not found")
        return False


# =============================================================================
# Report Generation
# =============================================================================

def format_duration(us: float) -> str:
    """Format duration in human-readable form."""
    if us < 1000:
        return f"{us:.2f} µs"
    elif us < 1_000_000:
        return f"{us/1000:.2f} ms"
    else:
        return f"{us/1_000_000:.2f} s"


def aggregate_trace(funcs: List[FunctionTiming], min_duration_us: float = MIN_DURATION_US) -> Dict[str, FunctionTiming]:
    """Aggregate trace functions by name, filtering out noise below threshold."""
    agg: Dict[str, FunctionTiming] = {}
    for f in funcs:
        if f.duration_us < min_duration_us:
            continue
        if f.name in agg:
            agg[f.name].duration_us += f.duration_us
            agg[f.name].call_count += 1
        else:
            agg[f.name] = FunctionTiming(
                name=f.name, file=f.file, line=f.line,
                duration_us=f.duration_us, call_count=1
            )
    return agg


def is_named_function(name: str) -> bool:
    """Check if function has proper debug symbol (not system-generated like func@0x... or func_NNN)."""
    if not name:
        return False
    # Filter out unnamed functions from ROCm/system libraries
    if name.startswith('func@0x'):
        return False
    if name.startswith('func_') and name[5:].isdigit():
        return False
    if name.startswith('unknown_attr_'):
        return False
    return True


def get_stage_from_source_path(source_file: str) -> Optional[str]:
    """Determine stage from source file path (fallback when task correlation fails).
    
    Uses directory structure: minimap2/align/src/ -> alignment, minimap2/seed/src/ -> seeding, etc.
    Note: hit.c is in /chain/ but contains both chaining and alignment functions, so we don't use it.
    """
    if not source_file:
        return None
    
    source_lower = source_file.lower()
    
    # Check directory-based stage (alignment first - higher priority)
    if '/align/' in source_lower or 'align.c' in source_lower or 'esterr' in source_lower:
        return 'alignment'
    if '/seed/' in source_lower or 'sketch' in source_lower or 'index' in source_lower:
        return 'seeding'
    # Note: hit.c contains both chaining (hit_sort) and alignment (gen_regs, filter_regs, etc.)
    # So we only use lchain.c and pe.c for chaining detection
    if 'lchain' in source_lower or 'pe.c' in source_lower or 'chain_map' in source_lower:
        return 'chaining'
    if 'bseq' in source_lower:
        return 'io'
    
    # Check function name patterns in source file
    if 'ksw2' in source_lower:  # SSE alignment kernels
        return 'alignment'
    
    return None


def get_stage_from_function_name(func_name: str) -> Optional[str]:
    """Determine stage from function name patterns (fallback when task correlation fails)."""
    if not func_name:
        return None
    
    name_lower = func_name.lower()
    
    # Alignment patterns (check first - higher priority)
    # Includes post-chaining functions that prepare for alignment
    if any(p in name_lower for p in [
        'align', 'ksw', 'cigar', 'zdrop',
        'gen_regs', 'filter_regs', 'set_mapq', 'set_parent',  # post-chain alignment prep
        'mapq', 'est_err'
    ]):
        return 'alignment'
    
    # Chaining patterns
    if any(p in name_lower for p in ['chain', 'lchain', 'rmq', 'hit_sort']):
        return 'chaining'
    
    # Seeding patterns
    if any(p in name_lower for p in ['seed', 'sketch', 'minimizer', 'idx_gen', 'idx_get', 'idx_load']):
        return 'seeding'
    
    # I/O patterns
    if any(p in name_lower for p in ['bseq', 'kseq']):
        return 'io'
    
    return None


# Cache for discovered minimap2 source files
_minimap2_source_cache: Optional[Set[str]] = None


def _discover_minimap2_sources() -> Set[str]:
    """Discover minimap2 source files by scanning the minimap2 directory."""
    global _minimap2_source_cache
    if _minimap2_source_cache is not None:
        return _minimap2_source_cache
    
    sources = set()
    
    # Find the minimap2 source directory relative to this script
    script_dir = Path(__file__).parent
    workspace_root = script_dir.parent
    minimap2_dir = workspace_root / 'minimap2'
    
    if minimap2_dir.exists():
        # Scan for all .c, .cpp, .h files in minimap2/*/src/ and minimap2/src/
        for pattern in ['**/*.c', '**/*.cpp']:
            for src_file in minimap2_dir.glob(pattern):
                # Get just the filename
                sources.add(src_file.name)
        
        # Also add files from lib/ directory (ksw2, etc.)
        lib_dir = workspace_root / 'lib'
        if lib_dir.exists():
            for pattern in ['*.c', '*.cpp']:
                for src_file in lib_dir.glob(pattern):
                    sources.add(src_file.name)
    
    # Fallback: add common minimap2 source files if directory scan fails
    if not sources:
        sources = {
            'align.c', 'seed.c', 'chain.c', 'lchain.c', 'hit.c', 'sketch.c', 'index.c',
            'map.c', 'bseq.c', 'format.c', 'misc.c', 'kalloc.c', 'esterr.c', 'pe.c',
            'seed_map.c', 'chain_map.c', 'kthread.c', 'main.c',
            'mm_log.cpp', 'mm_profiler.cpp',
            'ksw2_ll_sse.c', 'ksw2_extd2_sse.c', 'ksw2_extz2_sse.c', 'ksw2_exts2_sse.c',
        }
    
    _minimap2_source_cache = sources
    return sources


# Known external library patterns to exclude
EXTERNAL_LIB_PATTERNS = [
    'spdlog', 'fmt/', 'std_', 'shared_ptr', 'unique_lock', 'condition_variable',
    'alloc_traits', 'stl_', 'vector.tcc', 'invoke.h', 'gthr-', 'emmintrin.h',
    'smmintrin.h', 'thread_pool', 'async_logger', 'pattern_formatter',
    'mpmc_blocking', 'log_msg_buffer', 'ittnotify', 'new_allocator',
    'atomic', 'mutex', 'functional', 'memory', 'chrono',
]


def is_minimap2_source(source_file: str) -> bool:
    """Check if a source file is from minimap2 codebase (not external libs like spdlog, STL, etc.)."""
    if not source_file:
        return False
    
    # Exclude known external libraries first (fast path)
    for pattern in EXTERNAL_LIB_PATTERNS:
        if pattern in source_file:
            return False
    
    # Extract just the filename from path
    filename = source_file.split('/')[-1].split('\\')[-1]
    
    # Check against discovered minimap2 source files
    minimap2_sources = _discover_minimap2_sources()
    if filename in minimap2_sources:
        return True
    
    # Also match by path pattern (minimap2/*/src/*.c or similar)
    source_lower = source_file.lower()
    if 'minimap2' in source_lower and '/src/' in source_lower:
        return True
    
    return False


def aggregate_vtune(funcs: List[CPUFunction], min_time_ms: float = MIN_DURATION_US / 1000, 
                    filter_unnamed: bool = True) -> Dict[str, Dict]:
    """Aggregate VTune CPU functions by name, filtering out noise.
    
    Args:
        funcs: List of CPU functions to aggregate
        min_time_ms: Minimum time threshold in milliseconds
        filter_unnamed: If True, filter out system-generated function names (func@0x..., func_NNN)
    """
    agg: Dict[str, Dict] = {}
    for f in funcs:
        if f.cpu_time_ms < min_time_ms:
            continue
        # Filter out unnamed/system-generated functions if requested
        if filter_unnamed and not is_named_function(f.name):
            continue
        if f.name in agg:
            agg[f.name]['cpu_time_ms'] += f.cpu_time_ms
            agg[f.name]['count'] += 1
        else:
            agg[f.name] = {
                'cpu_time_ms': f.cpu_time_ms,
                'count': 1,
                'source_file': f.source_file,
                'module': f.module
            }
    return agg


def aggregate_vtune_unnamed(funcs: List[CPUFunction], min_time_ms: float = MIN_DURATION_US / 1000) -> Dict[str, Dict]:
    """Aggregate only unnamed/system-generated VTune CPU functions (for separate reporting)."""
    agg: Dict[str, Dict] = {}
    for f in funcs:
        if f.cpu_time_ms < min_time_ms:
            continue
        # Only include unnamed/system-generated functions
        if is_named_function(f.name):
            continue
        if f.name in agg:
            agg[f.name]['cpu_time_ms'] += f.cpu_time_ms
            agg[f.name]['count'] += 1
        else:
            agg[f.name] = {
                'cpu_time_ms': f.cpu_time_ms,
                'count': 1,
                'source_file': f.source_file,
                'module': f.module
            }
    return agg


def is_loop_entry(name: str) -> bool:
    """Check if function name is a VTune loop entry like '[Loop at line X in func]' or '[Loop@0x...]'."""
    if not name:
        return False
    return name.startswith('[Loop')


def aggregate_vtune_minimap2(funcs: List[CPUFunction], min_time_ms: float = MIN_DURATION_US / 1000,
                              include_loops: bool = False) -> Dict[str, Dict]:
    """Aggregate only minimap2 source functions (from minimap2/*/src).
    
    Args:
        funcs: List of CPU functions
        min_time_ms: Minimum time threshold
        include_loops: If False, filter out VTune loop entries like '[Loop at line X in func]'
    """
    agg: Dict[str, Dict] = {}
    for f in funcs:
        if f.cpu_time_ms < min_time_ms:
            continue
        # Only include named functions from minimap2 sources
        if not is_named_function(f.name):
            continue
        if not is_minimap2_source(f.source_file):
            continue
        # Filter out loop entries if requested
        if not include_loops and is_loop_entry(f.name):
            continue
        if f.name in agg:
            agg[f.name]['cpu_time_ms'] += f.cpu_time_ms
            agg[f.name]['count'] += 1
        else:
            agg[f.name] = {
                'cpu_time_ms': f.cpu_time_ms,
                'count': 1,
                'source_file': f.source_file,
                'module': f.module
            }
    return agg


def aggregate_vtune_external(funcs: List[CPUFunction], min_time_ms: float = MIN_DURATION_US / 1000) -> Dict[str, Dict]:
    """Aggregate named functions NOT from minimap2 sources (external libs like spdlog, STL, etc.)."""
    agg: Dict[str, Dict] = {}
    for f in funcs:
        if f.cpu_time_ms < min_time_ms:
            continue
        # Only include named functions NOT from minimap2 sources
        if not is_named_function(f.name):
            continue
        if is_minimap2_source(f.source_file):
            continue
        if f.name in agg:
            agg[f.name]['cpu_time_ms'] += f.cpu_time_ms
            agg[f.name]['count'] += 1
        else:
            agg[f.name] = {
                'cpu_time_ms': f.cpu_time_ms,
                'count': 1,
                'source_file': f.source_file,
                'module': f.module
            }
    return agg


def aggregate_gpu(funcs: List[GPUFunction], min_duration_ns: float = MIN_DURATION_US * 1000) -> Dict[str, Dict]:
    """Aggregate GPU functions by name, filtering out noise."""
    agg: Dict[str, Dict] = {}
    for f in funcs:
        if f.duration_ns < min_duration_ns:
            continue
        if f.name in agg:
            agg[f.name]['duration_ns'] += f.duration_ns
            agg[f.name]['count'] += 1
        else:
            agg[f.name] = {'duration_ns': f.duration_ns, 'count': 1, 'category': f.category}
    return agg


def print_report(analyzer: StageAnalyzer, output_format: str = 'text'):
    """Print analysis report."""
    
    total_trace = sum(s.total_trace_time_us for s in analyzer.stages.values())
    total_gpu = sum(s.total_gpu_time_us for s in analyzer.stages.values())
    
    if output_format == 'json':
        report = {'stages': {}, 'summary': {
            'total_trace_time_us': total_trace,
            'total_gpu_time_us': total_gpu
        }}
        for name, stage in analyzer.stages.items():
            if not stage.trace_functions and not stage.vtune_functions and not stage.gpu_kernels:
                continue
            # Separate VTune functions by category
            vtune_mm2 = aggregate_vtune_minimap2(stage.vtune_functions)
            vtune_ext = aggregate_vtune_external(stage.vtune_functions)
            vtune_unnamed = aggregate_vtune_unnamed(stage.vtune_functions)
            
            report['stages'][name] = {
                'trace_time_us': stage.total_trace_time_us,
                'gpu_time_us': stage.total_gpu_time_us,
                'trace_functions': [{
                    'name': f.name, 'file': f.file, 'duration_us': f.duration_us, 'count': f.call_count
                } for f in aggregate_trace(stage.trace_functions).values()],
                'vtune_minimap2_functions': [{
                    'name': n, 'cpu_time_ms': d['cpu_time_ms'], 'count': d['count'],
                    'source_file': d['source_file']
                } for n, d in sorted(vtune_mm2.items(), key=lambda x: -x[1]['cpu_time_ms'])],
                'vtune_minimap2_total_ms': sum(d['cpu_time_ms'] for d in vtune_mm2.values()),
                'vtune_external_functions': [{
                    'name': n, 'cpu_time_ms': d['cpu_time_ms'], 'count': d['count'],
                    'source_file': d['source_file']
                } for n, d in sorted(vtune_ext.items(), key=lambda x: -x[1]['cpu_time_ms'])[:20]],
                'vtune_external_total_ms': sum(d['cpu_time_ms'] for d in vtune_ext.values()),
                'vtune_external_count': len(vtune_ext),
                'vtune_unnamed_functions': [{
                    'name': n, 'cpu_time_ms': d['cpu_time_ms'], 'count': d['count']
                } for n, d in sorted(vtune_unnamed.items(), key=lambda x: -x[1]['cpu_time_ms'])[:20]],
                'vtune_unnamed_total_ms': sum(d['cpu_time_ms'] for d in vtune_unnamed.values()),
                'vtune_unnamed_count': len(vtune_unnamed),
                'gpu_kernels': [{
                    'name': n, 'duration_us': d['duration_ns']/1000, 'count': d['count']
                } for n, d in aggregate_gpu(stage.gpu_kernels).items()],
                'gpu_api_calls': [{
                    'name': n, 'duration_us': d['duration_ns']/1000, 'count': d['count']
                } for n, d in aggregate_gpu(stage.gpu_api_calls).items()],
                'gpu_markers': [{
                    'name': n, 'duration_us': d['duration_ns']/1000, 'count': d['count']
                } for n, d in aggregate_gpu(stage.gpu_markers).items()]
            }
        print(json.dumps(report, indent=2))
        return
    
    # Text format
    print("\n" + "=" * 80)
    print("MINIMAP2 PIPELINE STAGE ANALYSIS")
    print("=" * 80)
    print(f"\nTiming (trace logs): {format_duration(total_trace)}")
    print(f"GPU Time: {format_duration(total_gpu)}")
    
    for stage_name in PIPELINE_STAGES:
        stage = analyzer.stages.get(stage_name)
        if not stage:
            continue
        if not stage.trace_functions and not stage.vtune_functions and not stage.gpu_kernels and not stage.gpu_markers:
            continue
        
        print(f"\n{'─' * 80}")
        print(f"STAGE: {stage_name.upper()}")
        print(f"{'─' * 80}")
        
        # Timing from trace logs
        if stage.total_trace_time_us > 0:
            pct = (stage.total_trace_time_us / total_trace * 100) if total_trace > 0 else 0
            print(f"  Time: {format_duration(stage.total_trace_time_us)} ({pct:.1f}%)")
        
        if stage.total_gpu_time_us > 0:
            pct = (stage.total_gpu_time_us / total_gpu * 100) if total_gpu > 0 else 0
            print(f"  GPU Time: {format_duration(stage.total_gpu_time_us)} ({pct:.1f}%)")
        
        # CPU functions from trace (timing)
        if stage.trace_functions:
            agg = aggregate_trace(stage.trace_functions)
            print(f"\n  CPU Functions (timing from trace) - {len(agg)} functions:")
            for f in sorted(agg.values(), key=lambda x: -x.duration_us):
                cnt = f" (x{f.call_count})" if f.call_count > 1 else ""
                print(f"    • {f.name}{cnt}: {format_duration(f.duration_us)} ({f.file}:{f.line})")
        
        # CPU functions from VTune (identification) - aggregated by name
        if stage.vtune_functions:
            # Minimap2 source functions (most relevant - from minimap2/*/src)
            agg_mm2 = aggregate_vtune_minimap2(stage.vtune_functions)
            if agg_mm2:
                total_mm2_ms = sum(info['cpu_time_ms'] for info in agg_mm2.values())
                print(f"\n  Minimap2 Functions (VTune) - {len(agg_mm2)} functions, {format_duration(total_mm2_ms * 1000)} total:")
                for name, info in sorted(agg_mm2.items(), key=lambda x: -x[1]['cpu_time_ms']):
                    src = f" ({info['source_file']})" if info['source_file'] else ""
                    time_str = format_duration(info['cpu_time_ms'] * 1000)
                    cnt = f" (x{info['count']})" if info['count'] > 1 else ""
                    print(f"    • {name}{cnt}: {time_str}{src}")
            
            # External library functions (spdlog, STL, system, etc.) - show condensed
            agg_ext = aggregate_vtune_external(stage.vtune_functions)
            if agg_ext:
                total_ext_ms = sum(info['cpu_time_ms'] for info in agg_ext.values())
                print(f"\n  External Functions (VTune) - {len(agg_ext)} functions, {format_duration(total_ext_ms * 1000)} total:")
                # Show top 5 external functions
                for name, info in sorted(agg_ext.items(), key=lambda x: -x[1]['cpu_time_ms'])[:5]:
                    src = f" ({info['source_file']})" if info['source_file'] else ""
                    time_str = format_duration(info['cpu_time_ms'] * 1000)
                    cnt = f" (x{info['count']})" if info['count'] > 1 else ""
                    print(f"    • {name}{cnt}: {time_str}{src}")
                if len(agg_ext) > 5:
                    remaining = sum(info['cpu_time_ms'] for name, info in sorted(agg_ext.items(), key=lambda x: -x[1]['cpu_time_ms'])[5:])
                    print(f"    ... and {len(agg_ext) - 5} more ({format_duration(remaining * 1000)})")
            
            # Unnamed/ROCm functions (system-generated names like func@0x..., func_NNN)
            agg_unnamed = aggregate_vtune_unnamed(stage.vtune_functions)
            if agg_unnamed:
                total_unnamed_ms = sum(info['cpu_time_ms'] for info in agg_unnamed.values())
                print(f"\n  Unnamed/ROCm Functions ({len(agg_unnamed)} functions, {format_duration(total_unnamed_ms * 1000)} total):")
                # Show top 5 unnamed functions
                for name, info in sorted(agg_unnamed.items(), key=lambda x: -x[1]['cpu_time_ms'])[:5]:
                    time_str = format_duration(info['cpu_time_ms'] * 1000)
                    cnt = f" (x{info['count']})" if info['count'] > 1 else ""
                    print(f"    • {name}{cnt}: {time_str}")
                if len(agg_unnamed) > 5:
                    remaining = sum(info['cpu_time_ms'] for name, info in sorted(agg_unnamed.items(), key=lambda x: -x[1]['cpu_time_ms'])[5:])
                    print(f"    ... and {len(agg_unnamed) - 5} more ({format_duration(remaining * 1000)})")
        
        # GPU kernels
        if stage.gpu_kernels:
            agg = aggregate_gpu(stage.gpu_kernels)
            print(f"\n  GPU Kernels (identified by rocprofv3) - {len(agg)} kernels:")
            for name, info in sorted(agg.items(), key=lambda x: -x[1]['duration_ns']):
                cnt = f" (x{info['count']})" if info['count'] > 1 else ""
                print(f"    • {name}{cnt}: {format_duration(info['duration_ns']/1000)}")
        
        # GPU API calls (HIP/HSA)
        if stage.gpu_api_calls:
            agg = aggregate_gpu(stage.gpu_api_calls)
            print(f"\n  GPU API Calls (HIP/HSA) - {len(agg)} calls:")
            for name, info in sorted(agg.items(), key=lambda x: -x[1]['duration_ns']):
                cnt = f" (x{info['count']})" if info['count'] > 1 else ""
                print(f"    • {name}{cnt}: {format_duration(info['duration_ns']/1000)}")
        
        # GPU markers
        if stage.gpu_markers:
            agg = aggregate_gpu(stage.gpu_markers)
            print(f"\n  GPU Markers (ROCTX) - {len(agg)} markers:")
            for name, info in sorted(agg.items(), key=lambda x: -x[1]['duration_ns']):
                cnt = f" (x{info['count']})" if info['count'] > 1 else ""
                print(f"    • {name}{cnt}: {format_duration(info['duration_ns']/1000)}")
    
    print("\n" + "=" * 80)


# =============================================================================
# Main
# =============================================================================

def find_minimap2() -> Optional[str]:
    """Find minimap2 executable, preferring profile build for profiling."""
    paths = [
        # Profile build (has debug symbols + profiling instrumentation)
        Path(__file__).parent.parent / 'out' / 'profile' / 'build' / 'bin' / 'minimap2',
        # AMD default build
        Path(__file__).parent.parent / 'out' / 'amd-default' / 'build' / 'bin' / 'minimap2',
        # Generic build directory
        Path(__file__).parent.parent / 'build' / 'bin' / 'minimap2',
    ]
    for p in paths:
        if p.exists():
            return str(p)
    
    try:
        result = subprocess.run(['which', 'minimap2'], capture_output=True, text=True)
        if result.returncode == 0:
            return result.stdout.strip()
    except (subprocess.SubprocessError, FileNotFoundError, OSError):
        pass
    return None


def main():
    parser = argparse.ArgumentParser(
        description='Analyze minimap2 pipeline stages',
        formatter_class=argparse.RawDescriptionHelpFormatter,
        epilog=__doc__
    )
    
    parser.add_argument('--minimap2', '-m', help='Path to minimap2 executable')
    parser.add_argument('--output', '-o', help='Output directory')
    parser.add_argument('--format', '-f', choices=['text', 'json'], default='text')
    parser.add_argument('--no-vtune', action='store_true', help='Skip VTune profiling')
    parser.add_argument('--no-rocprof', action='store_true', help='Skip rocprofv3 profiling')
    parser.add_argument('--no-trace', action='store_true', help='Skip trace log timing')
    parser.add_argument('--reuse-data', action='store_true', 
                        help='Reuse existing profiling data from output directory (skip re-profiling)')
    parser.add_argument('--min-duration', type=float, default=MIN_DURATION_US,
                        help=f'Minimum duration threshold in µs (default: {MIN_DURATION_US})')
    parser.add_argument('mm_args', nargs='*', help='Minimap2 arguments (after --)')
    
    args = parser.parse_args()
    
    # Use the min_duration from args (defaults to MIN_DURATION_US)
    min_duration = args.min_duration
    
    # Find minimap2
    minimap2_path = args.minimap2 or find_minimap2()
    if not minimap2_path and not args.reuse_data:
        print("Error: minimap2 not found. Use --minimap2 to specify path.", file=sys.stderr)
        sys.exit(1)
    
    if not args.mm_args and not args.reuse_data:
        print("Error: No minimap2 arguments provided. Use: analyze_stages.py -- <minimap2 args>", file=sys.stderr)
        sys.exit(1)
    
    # Normalize arguments for profiling (force -t 1 and -a)
    original_mm_args = args.mm_args if args.mm_args else []
    mm_args = normalize_args_for_profiling(original_mm_args) if original_mm_args else []
    
    if minimap2_path:
        print(f"Minimap2: {minimap2_path}")
    if mm_args:
        print(f"Arguments: {' '.join(mm_args)}")
        # Check if -a was auto-added
        has_cigar = any(arg in ('-a', '-c', '--sam', '--cs') for arg in original_mm_args)
        if has_cigar:
            print(f"Note: Using -t 1 for accurate profiling")
        else:
            print(f"Note: Using -t 1 -a for accurate profiling (SAM output enables CIGAR alignment)")
    
    # Create or validate output directory
    if args.reuse_data and not args.output:
        print("Error: --reuse-data requires --output to specify existing data directory", file=sys.stderr)
        sys.exit(1)
    
    output_dir = args.output or tempfile.mkdtemp(prefix='mm2_analysis_')
    os.makedirs(output_dir, exist_ok=True)
    
    if args.reuse_data:
        print(f"Reusing data from: {output_dir}\n")
    else:
        print(f"Output: {output_dir}\n")
    
    # Collect data
    trace_funcs: List[FunctionTiming] = []
    vtune_funcs: List[CPUFunction] = []
    vtune_tasks: Dict[str, List[CPUFunction]] = {}
    gpu_funcs: List[GPUFunction] = []
    
    # 1. Trace logs for timing
    if not args.no_trace:
        if args.reuse_data:
            print("[1/3] Skipping trace collection (--reuse-data)")
            # Note: trace data is not persisted, so can't reuse
            print("      Note: Trace data not persisted, run without --reuse-data for trace timing\n")
        else:
            print("[1/3] Collecting timing from trace logs...")
            trace_output = run_minimap2_trace(minimap2_path, mm_args)
            trace_parser = TraceLogParser()
            trace_funcs = trace_parser.parse_output(trace_output)
            if trace_funcs:
                print(f"      Found {len(trace_funcs)} top-level functions\n")
            else:
                print("      No trace data found. Ensure minimap2 was built with ENABLE_TRACE=ON\n")
    else:
        print("[1/3] Skipping trace (--no-trace)\n")
    
    # 2. VTune for CPU function identification
    if not args.no_vtune:
        vtune_dir = os.path.join(output_dir, 'vtune')
        
        if args.reuse_data and os.path.exists(vtune_dir):
            print("[2/3] Reusing VTune data...")
            vtune_parser = VTuneParser(vtune_dir)
            vtune_funcs = vtune_parser.parse_all()
            task_timing = vtune_parser.parse_sqlite_tasks()
            vtune_tasks = vtune_parser.parse_functions_by_task_timestamp()
            
            if vtune_tasks:
                task_count = sum(len(funcs) for name, funcs in vtune_tasks.items() if not name.startswith('__'))
                task_names = [name for name in vtune_tasks.keys() if not name.startswith('__')]
                print(f"      Found {task_count} function samples correlated with {len(task_names)} ITT tasks")
            print(f"      Found {len(vtune_funcs)} CPU functions\n")
        elif check_tool('vtune'):
            print("[2/3] Identifying CPU functions with VTune...")
            if run_vtune(minimap2_path, mm_args, vtune_dir):
                vtune_parser = VTuneParser(vtune_dir)
                vtune_funcs = vtune_parser.parse_all()
                
                # Parse SQLite for accurate ITT task timing
                task_timing = vtune_parser.parse_sqlite_tasks()
                
                # Parse functions correlated by timestamp with ITT tasks
                # This eliminates pattern-based hardcoding
                vtune_tasks = vtune_parser.parse_functions_by_task_timestamp()
                
                if vtune_tasks:
                    task_count = sum(len(funcs) for name, funcs in vtune_tasks.items() if not name.startswith('__'))
                    task_names = [name for name in vtune_tasks.keys() if not name.startswith('__')]
                    print(f"      Found {task_count} function samples correlated with {len(task_names)} ITT tasks")
                
                if task_timing:
                    print(f"      Found {len(vtune_funcs)} CPU functions, {len(task_timing)} ITT tasks (SQLite)")
                    # Show stage summary from ITT tasks
                    stage_times: Dict[str, float] = {}
                    for tt in task_timing:
                        stage_times[tt.stage] = stage_times.get(tt.stage, 0) + tt.duration_s
                    print(f"      ITT Stage Summary: " + ", ".join(f"{s}={t:.1f}s" for s, t in sorted(stage_times.items(), key=lambda x: -x[1])))
                else:
                    print(f"      Found {len(vtune_funcs)} CPU functions (no ITT task timing data)")
                print(f"      View detailed results: vtune-gui {vtune_dir}\n")
        else:
            print("[2/3] VTune not available, skipping CPU function identification\n")
    else:
        print("[2/3] Skipping VTune (--no-vtune)\n")
    
    # 3. rocprofv3 for GPU function identification
    if not args.no_rocprof:
        rocprof_dir = os.path.join(output_dir, 'rocprof')
        
        if args.reuse_data and os.path.exists(rocprof_dir):
            print("[3/3] Reusing rocprofv3 data...")
            rocprof_parser = RocprofParser(rocprof_dir)
            gpu_funcs = rocprof_parser.parse_all()
            print(f"      Found {len(gpu_funcs)} GPU functions\n")
        elif check_tool('rocprofv3'):
            print("[3/3] Identifying GPU functions with rocprofv3...")
            if run_rocprofv3(minimap2_path, mm_args, rocprof_dir):
                rocprof_parser = RocprofParser(rocprof_dir)
                gpu_funcs = rocprof_parser.parse_all()
                print(f"      Found {len(gpu_funcs)} GPU functions\n")
        else:
            print("[3/3] rocprofv3 not available, skipping GPU function identification\n")
    else:
        print("[3/3] Skipping rocprofv3 (--no-rocprof)\n")
    
    # Analyze
    analyzer = StageAnalyzer()
    analyzer.analyze(trace_funcs, vtune_funcs, gpu_funcs, vtune_tasks)
    
    # Report
    print_report(analyzer, args.format)
    
    # Save JSON with full analysis data
    if args.format == 'text':
        json_path = os.path.join(output_dir, 'analysis.json')
        
        total_trace = sum(s.total_trace_time_us for s in analyzer.stages.values())
        total_gpu = sum(s.total_gpu_time_us for s in analyzer.stages.values())
        
        report = {
            'summary': {
                'trace_function_count': len(trace_funcs),
                'vtune_function_count': len(vtune_funcs),
                'gpu_function_count': len(gpu_funcs),
                'total_trace_time_us': total_trace,
                'total_gpu_time_us': total_gpu
            },
            'stages': {}
        }
        
        for name, stage in analyzer.stages.items():
            if not stage.trace_functions and not stage.vtune_functions and not stage.gpu_kernels:
                continue
            
            # Separate VTune functions by category
            vtune_mm2 = aggregate_vtune_minimap2(stage.vtune_functions)
            vtune_ext = aggregate_vtune_external(stage.vtune_functions)
            vtune_unnamed = aggregate_vtune_unnamed(stage.vtune_functions)
            
            report['stages'][name] = {
                'trace_time_us': stage.total_trace_time_us,
                'gpu_time_us': stage.total_gpu_time_us,
                'trace_functions': [{
                    'name': f.name, 'file': f.file, 'duration_us': f.duration_us, 'count': f.call_count
                } for f in aggregate_trace(stage.trace_functions).values()],
                'vtune_minimap2_functions': [{
                    'name': n, 'cpu_time_ms': d['cpu_time_ms'], 'count': d['count'], 
                    'source_file': d['source_file']
                } for n, d in sorted(vtune_mm2.items(), key=lambda x: -x[1]['cpu_time_ms'])],
                'vtune_minimap2_total_ms': sum(d['cpu_time_ms'] for d in vtune_mm2.values()),
                'vtune_external_functions': [{
                    'name': n, 'cpu_time_ms': d['cpu_time_ms'], 'count': d['count'], 
                    'source_file': d['source_file']
                } for n, d in sorted(vtune_ext.items(), key=lambda x: -x[1]['cpu_time_ms'])[:20]],
                'vtune_external_total_ms': sum(d['cpu_time_ms'] for d in vtune_ext.values()),
                'vtune_external_count': len(vtune_ext),
                'vtune_unnamed_functions': [{
                    'name': n, 'cpu_time_ms': d['cpu_time_ms'], 'count': d['count']
                } for n, d in sorted(vtune_unnamed.items(), key=lambda x: -x[1]['cpu_time_ms'])[:20]],
                'vtune_unnamed_total_ms': sum(d['cpu_time_ms'] for d in vtune_unnamed.values()),
                'vtune_unnamed_count': len(vtune_unnamed),
                'gpu_kernels': [{
                    'name': n, 'duration_us': d['duration_ns']/1000, 'count': d['count']
                } for n, d in aggregate_gpu(stage.gpu_kernels).items()],
                'gpu_api_calls': [{
                    'name': n, 'duration_us': d['duration_ns']/1000, 'count': d['count']
                } for n, d in aggregate_gpu(stage.gpu_api_calls).items()],
                'gpu_markers': [{
                    'name': n, 'duration_us': d['duration_ns']/1000, 'count': d['count']
                } for n, d in aggregate_gpu(stage.gpu_markers).items()]
            }
        
        with open(json_path, 'w') as f:
            json.dump(report, f, indent=2)
        print(f"\nSaved to: {json_path}")


if __name__ == '__main__':
    main()
