# Flow Diagram for `map.c` Functions

This document provides comprehensive flow diagrams for the functions in `map.c`, which implements the core mapping pipeline in minimap2.

## Legend
- Pipeline Step (0–2): `kt_pipeline` stages — 0 Read, 1 Map, 2 Output.
- Mapping Stage (1–3): Per-read stages inside `worker_for` — 1 Seed, 2 Chain, 3 Align.

<a id="overview"></a>
## Pipeline Overview

```mermaid
flowchart TD
    subgraph entry["Entry Points"]
        direction TB
        mm_map_file[mm_map_file]
        mm_map_file --> mm_map_file_frag[mm_map_file_frag]
        mm_map_file_frag --> kt_pipeline[kt_pipeline]
        mm_split_merge[mm_split_merge] --> kt_pipeline
        kt_pipeline --> worker_pipeline[worker_pipeline]
        mm_map[mm_map] --> mm_map_frag[mm_map_frag]
    end

    entry --> stages

    subgraph stages["Pipeline Stages"]
        direction TB
        worker_pipeline --> |"step=0"| init_step[init_step<br/>Read sequences]
        worker_pipeline --> |"step=1"| map_stage{n_parts > 0?}
        map_stage --> |Yes| merge_hits[merge_hits]
        map_stage --> |No| kt_for[kt_for]
        kt_for --> worker_for[worker_for]
        worker_pipeline --> |"step=2"| output[Output SAM/PAF]
        output --> free_step[free_step]
    end

    stages --> perread

    subgraph perread["Per-Read Stages in worker_for"]
        direction TB
        worker_for --> mm_map_seed[mm_map_seed<br/>Stage 1: Seeding]
        mm_map_seed --> mm_map_chain[mm_map_chain<br/>Stage 2: Chaining]
        mm_map_chain --> mm_map_align[mm_map_align<br/>Stage 3: Alignment]
    end
```

<a id="stage-seed"></a>
## Stage 1: Seed Collection (`mm_map_seed`)

```mermaid
flowchart TD
    subgraph main["mm_map_seed - Find K-mer Matches"]
        direction TB
        A[Input: query sequences] --> B[collect_minimizers]
        B --> C{q_occ_frac > 0?}
        C --> |Yes| D[mm_seed_mz_flt<br/>Filter by occupancy]
        C --> |No| E{HEAP_SORT flag?}
        D --> E
        E --> |Yes| F[collect_seed_hits_heap]
        E --> |No| G[collect_seed_hits]
        F --> H[Output: seed anchors array]
        G --> H
    end

    main --> minimizers

    subgraph minimizers["collect_minimizers"]
        direction TB
        B1[mm_sketch<br/>Extract k-mer minimizers]
        B1 --> B2[Adjust positions for<br/>multi-segment queries]
        B2 --> B3{sdust_thres > 0?}
        B3 --> |Yes| B4[mm_dust_minier<br/>Filter low-complexity]
        B3 --> |No| B5[Continue]
        B4 --> B5
    end

    minimizers --> seedhits

    subgraph seedhits["collect_seed_hits"]
        direction TB
        G1[mm_collect_matches<br/>Lookup index]
        G1 --> G2[skip_seed filtering]
        G2 --> G3[radix_sort_128x]
        G3 --> G4[Return sorted anchors]
    end

    seedhits --> heaphits

    subgraph heaphits["collect_seed_hits_heap"]
        direction TB
        F1[mm_collect_matches]
        F1 --> F2[Build min-heap]
        F2 --> F3[Process seeds in<br/>priority order]
        F3 --> F4[skip_seed filtering]
        F4 --> F5[Return anchors]
    end
```

<a id="stage-chain"></a>
## Stage 2: Chaining (`mm_map_chain`)

```mermaid
flowchart TD
    subgraph main["mm_map_chain - Link Seeds into Chains"]
        direction TB
        A[Input: seed anchors] --> B[Calculate gap parameters]
        B --> C{RMQ flag?}
        C --> |Yes| D[mg_lchain_rmq<br/>RMQ-based chaining]
        C --> |No| E[mg_lchain_dp<br/>DP-based chaining]
        D --> F{Need re-chain?}
        E --> F
        F --> |"bw_long > bw"| G[mg_lchain_rmq<br/>Long-range re-chain]
        F --> |"max_occ > mid_occ"| H[Re-collect seeds &<br/>mg_lchain_dp]
        F --> |No| I[Output chains]
        G --> I
        H --> I
    end
```

<a id="stage-align"></a>
## Stage 3: Alignment (`mm_map_align`)

```mermaid
flowchart TD
    subgraph main["mm_map_align - Generate Final Mappings"]
        direction TB
        A[Input: chains] --> B[mm_gen_regs<br/>Convert chains to regions]
        B --> C{n_alt > 0?}
        C --> |Yes| D[mm_mark_alt<br/>mm_hit_sort]
        C --> |No| E[chain_post]
        D --> E
        E --> E5{!is_sr and !QSTRAND?}
        E5 --> |Yes| E6[mm_est_err<br/>mm_filter_strand_retained]
        E5 --> |No| F
        E6 --> F
        F{Single segment?}
        F --> |Yes| G[align_regs]
        G --> H[mm_set_mapq]
        F --> |No| I[mm_seg_gen<br/>Split to segments]
        I --> J[mm_set_parent]
        J --> K[align_regs per segment]
        K --> L[mm_set_mapq per segment]
        L --> M{PE mode?}
        M --> |Yes| N[mm_pair<br/>Pair-end pairing]
        M --> |No| O[Output regions]
        N --> O
        H --> O
    end

    main --> alignregs

    subgraph alignregs["align_regs"]
        direction TB
        G1{CIGAR flag?}
        G1 --> |Yes| G2[mm_align_skeleton<br/>DP alignment]
        G1 --> |No| G3[Return as-is]
        G2 --> G7{!ALL_CHAINS?}
        G7 --> |Yes| G4[mm_set_parent]
        G7 --> |No| G8[Return regs]
        G4 --> G5[mm_select_sub]
        G5 --> G6[mm_set_sam_pri]
        G6 --> G8
    end

    alignregs --> chainpost

    subgraph chainpost["chain_post"]
        direction TB
        E0{!ALL_CHAINS flag?}
        E0 --> |No| E9[Return - no filtering]
        E0 --> |Yes| E1[mm_set_parent<br/>Set parent relationships]
        E1 --> E2{Single segment?}
        E2 --> |Yes| E3[mm_select_sub]
        E2 --> |No| E4[mm_select_sub_multi]
    end
```

## Memory Management - Thread Buffer Pipeline

```mermaid
flowchart TD
    subgraph batch["Three-Batch Pipeline - mm_trbuf_t"]
        direction TB
        A[acc_batch<br/>Accumulating reads] --> B[pending_batch<br/>Ready for chaining]
        B --> C[launched_batch<br/>Chaining in progress]
        C --> |After completion| A
    end

    batch --> lifecycle

    subgraph lifecycle["Batch Lifecycle"]
        direction TB
        D[mm_trbuf_init] --> E[mm_trbuf_batch_init x3]
        F[mm_trbuf_is_full] --> |"total_n > max"| G[Move reads to pending]
        H[mm_trbuf_batch_reset] --> I[Free reads + validate km]
        J[mm_trbuf_destroy] --> K[mm_trbuf_batch_destroy x3]
    end

    lifecycle --> perthread

    subgraph perthread["Per-Thread Buffers"]
        direction TB
        L[mm_tbuf_init] --> M[km_init<br/>Memory pool]
        N[mm_tbuf_get_km] --> O[Return km pointer]
        P[mm_tbuf_destroy] --> Q[km_destroy + free]
    end
```

<a id="worker-for"></a>
## Worker Thread Flow (`worker_for`)

```mermaid
flowchart TD
    subgraph processing["worker_for Processing"]
        direction TB
        A{i_in == -1?} --> |No| B[Process read i_in]
        A --> |Yes| C[Flush remaining]
        B --> D[Allocate chain_read_t]
        D --> E{INDEPEND_SEG flag?}
        E --> |Yes| F[Split to separate reads]
        E --> |No| G[Single read structure]
        F --> H[mm_map_seed per segment]
        G --> H
        H --> I[mm_trbuf_is_full]
        I --> J{is_full?}
    end

    J --> batchloop
    C --> batchloop

    subgraph batchloop["Batch Processing Loop"]
        direction TB
        K{GPU enabled?}
        K --> |Yes| L[chain_stream_gpu]
        K --> |No| M[CPU chaining loop]
        L --> N[Rotate batches]
        M --> N
        N --> O{is_pending?}
        O --> |Yes| P[mm_map_align per read]
        P --> Q[Coordinate flip for PE]
        Q --> R[mm_trbuf_batch_reset]
        R --> S{More to process?}
        S --> |Yes| K
        S --> |No| T[Return]
    end
```

<a id="pipeline-stages"></a>
## Pipeline Worker Stages (`worker_pipeline`)

```mermaid
flowchart TD
    subgraph stage0["Stage 0: Read"]
        direction TB
        A0[worker_pipeline step=0] --> B0[init_step]
        B0 --> C0[mm_bseq_read3 or<br/>mm_bseq_read_frag2]
        C0 --> D0[Allocate buffers<br/>per thread]
        D0 --> E0[Initialize trbuf<br/>per thread]
        E0 --> F0[Return step_t]
    end

    stage0 --> stage1

    subgraph stage1["Stage 1: Map"]
        direction TB
        A1[worker_pipeline step=1] --> B1{n_parts > 0?}
        B1 --> |Yes| C1[merge_hits<br/>Merge from split indices]
        B1 --> |No| D1[kt_for<br/>Parallel mapping]
        D1 --> E1[worker_for per frag]
        E1 --> F1[worker_for i=-1<br/>Flush remaining]
        C1 --> G1[Return step_t]
        F1 --> G1
    end

    stage1 --> stage2

    subgraph stage2["Stage 2: Output"]
        direction TB
        A2[worker_pipeline step=2] --> B2[mm_consolidate_timers]
        B2 --> C2{split_prefix?}
        C2 --> |Yes| D2[Write to temp files]
        C2 --> |No| E2[Output SAM/PAF]
        D2 --> F2[free_step]
        E2 --> F2
        F2 --> G2[Return NULL]
    end
```

## Data Structures

```mermaid
classDiagram
    class chain_read_t {
        +int n_seg
        +int* qlens
        +const char** qseqs
        +uint64_t* mini_pos
        +int n_mini_pos
        +mm128_t* a
        +int64_t n
        +uint64_t* u
        +int n_u
        +int rep_len
        +int frag_gap
        +mm_seq_meta_t seq
    }

    class mm_trbuf_t {
        +mm_batch_trbuf_t acc_batch
        +mm_batch_trbuf_t pending_batch
        +mm_batch_trbuf_t launched_batch
        +int is_full
        +int is_pending
        +int has_launched
    }

    class mm_batch_trbuf_t {
        +chain_read_t* reads
        +int count
        +int64_t total_n
        +int batchid
        +void* km
    }

    class mm_tbuf_t {
        +void* km
        +int rep_len
        +int frag_gap
        +double[8] timers
    }

    class step_t {
        +mm_bseq1_t* seq
        +int n_seq
        +mm_reg1_t** reg
        +int* n_reg
        +mm_tbuf_t** buf
        +mm_trbuf_t** trbuf
        +pipeline_t* p
    }

    class pipeline_t {
        +mm_bseq_file_t** fp
        +mm_mapopt_t* opt
        +mm_idx_t* mi
        +int n_threads
    }

    mm_trbuf_t *-- mm_batch_trbuf_t
    mm_batch_trbuf_t *-- chain_read_t
    step_t *-- mm_tbuf_t
    step_t *-- mm_trbuf_t
    step_t --> pipeline_t
```

## Function Summary Table

| Function | Purpose | Pipeline Step | Mapping Stage | Source |
|----------|---------|---------------|---------------|--------|
| [mm_map_file](#overview) | Single file mapping entry | - | - | |
| [mm_map_file_frag](#overview) | Multi-file fragment mapping | - | - | |
| [mm_split_merge](#overview) | Split index mapping + merge | - | - | |
| [mm_map](#overview) | Single sequence mapping | - | - | |
| [mm_map_frag](#overview) | Multi-segment sequence mapping | - | 1–3 | |
| [worker_pipeline](#pipeline-stages) | kt_pipeline callback | 0/1/2 | - | |
| [worker_for](#worker-for) | kt_for callback (per-read) | 1 | 1–3 | |
| [init_step](#pipeline-stages) | Initialize batch | 0 | - | |
| [free_step](#pipeline-stages) | Cleanup batch | 2 | - | |
| [mm_map_seed](#stage-seed) | Find k-mer seed matches | 1 | 1 | |
| [mm_map_chain](#stage-chain) | Link seeds into chains | 1 | 2 | |
| [mm_map_align](#stage-align) | Align chains, generate output | 1 | 3 | |
| [collect_minimizers](#stage-seed) | Extract k-mer minimizers | 1 | 1 | |
| [collect_seed_hits](#stage-seed) | Collect & sort seed hits | 1 | 1 | |
| [collect_seed_hits_heap](#stage-seed) | Heap-based seed collection | 1 | 1 | |
| `merge_hits` | Merge split index results | 1 | - | |
| `mg_lchain_dp` | DP-based chaining kernel | 1 | 2 | `lchain.c` |
| `mg_lchain_rmq` | RMQ-based chaining kernel | 1 | 2 | `lchain.c` |
| `mm_align_skeleton` | DP alignment over skeleton | 1 | 3 | `align.c` |
| `mm_gen_regs` | Convert chains to regions | 1 | 3 | `hit.c` |
| `mm_mark_alt` | Mark alternative mappings | 1 | 3 | `hit.c` |
| `mm_hit_sort` | Sort/merge hits | 1 | 3 | `hit.c` |
| `mm_est_err` | Estimate per-hit error | 1 | 3 | `esterr.c` |
| `mm_filter_strand_retained` | Strand filtering | 1 | 3 | `hit.c` |
| `mm_seg_gen` | Split chains per segment | 1 | 3 | `hit.c` |
| `mm_pair` | Paired-end pairing | 1 | 3 | `pe.c` |

## Function Descriptions

### Entry Points

**`mm_map_file(idx, fn, opt, n_threads)`** — Convenience wrapper for mapping a single sequence file. Simply calls `mm_map_file_frag()` with `n_segs=1`.

**`mm_map_file_frag(idx, n_segs, fn, opt, n_threads)`** — Main entry point for mapping sequence files. Sets up the pipeline infrastructure, opens input files, and invokes `kt_pipeline()` with `worker_pipeline` to process reads through all three mapping stages. This is typically the main entry point for end-users or applications.

**`mm_map(mi, qlen, seq, n_regs, b, opt, qname)`** — Simplified entry point for mapping a single sequence. Simply calls `mm_map_frag()` with `n_segs=1`. Returns array of mapping regions.

**`mm_map_frag(mi, n_segs, qlens, seqs, n_regs, regs, b, opt, qname)`** — High-level wrapper that orchestrates the entire three-stage mapping pipeline (seed→chain→align). This is the main entry point for mapping a sequence with optional paired-end support. Handles memory management and error checking across all stages.

**`mm_split_merge(n_segs, fn, opt, n_split_idx)`** — Handles mapping for large reference sequences split into multiple index files. Opens query sequence files and split index files, computes cumulative `rid_shift` offsets for stitching reference ID space, maps each query against all index parts simultaneously, and merges results back to original reference coordinates.

### Pipeline Functions

**`worker_pipeline(shared, step, in)`** — Implements `kt_pipeline()` callback for three-stage I/O-parallel processing:
- **Stage 0**: Reads sequences from input file(s) into batches via `init_step()`
- **Stage 1**: Maps each batch by calling `worker_for()` on multiple threads
- **Stage 2**: Outputs results (SAM/PAF) and performs `merge_hits()` if using split indices

Enables I/O parallelization: reading while mapping, outputting while reading.

**`worker_for(_data, i_in, tid)`** — Main worker function for multi-threaded mapping (`kt_for()` callback). Processes one read through all three stages (seed→chain→align). When GPU support is enabled, uses pipelined batching to accumulate reads for GPU-accelerated chaining. Manages:
- Seed finding (always CPU)
- Chaining (GPU batched or CPU direct)
- Alignment (CPU)
- Coordinate conversion for paired-end reads

Special signal `i_in=-1` triggers final flush of pending work.

**`init_step(p)`** — Initializes a batch step by reading sequences from input files. Allocates memory for sequence data, segment offsets, and per-thread buffers. Returns `step_t*` structure ready for mapping.

**`free_step(s)`** — Cleans up batch step resources after output is complete. Frees sequence data, mapping results, and associated memory pools.

### Core Mapping Stages

**`mm_map_seed(mi, opt, read_, b, km)`** — **Stage 1: Seeding**. Finds candidate seed matches between query and reference:
1. Computes total query length across segments
2. Calls `collect_minimizers()` to extract k-mer minimizers from query
3. Optionally filters minimizers by occurrence frequency (`q_occ_frac`)
4. Calls `collect_seed_hits()` or `collect_seed_hits_heap()` to find matching seeds in index

Output: Populates `read_->a` (anchor array) and `read_->n` (anchor count).

**`mm_map_chain(mi, opt, read_, b, km)`** — **Stage 2: Chaining**. Links individual seed anchors into chains that represent colinear matches:
1. Calculates chaining gap parameters based on query/reference spans
2. Calls chaining algorithm (`mg_lchain_dp` or `mg_lchain_rmq`)
3. May perform re-chaining with higher thresholds if chains incomplete
4. Handles long-range chaining if `bw_long` mode is enabled

Output: Populates `read_->u` (chain info) with chains pointing back into `read_->a`.

**`mm_map_align(mi, opt, read_, regs, n_regs, b, km)`** — **Stage 3: Alignment**. Converts chains to final alignments and generates output:
1. Generates region objects from chains via `mm_gen_regs()`
2. Marks alternative mappings and sorts hits
3. Performs post-processing (`chain_post`, `mm_est_err`)
4. Runs base-level alignment via `align_regs()` → `mm_align_skeleton()`
5. Sets mapping quality scores
6. Handles multi-segment reads and paired-end pairing

Output: Populates `regs[]` (mapping regions) and `n_regs[]` (counts per segment).

### Supporting Functions

**`collect_minimizers(km, opt, mi, n_segs, qlens, seqs, mv)`** — Extracts k-mer minimizers from query sequences. Iterates through each segment, applies sketching parameters from options, and accumulates minimizers into the provided vector.

**`collect_seed_hits(km, opt, mid_occ, mi, qname, mv, qlen_sum, n_a, rep_len, n_mini_pos, mini_pos)`** — Collects seed hits by looking up each minimizer in the index. Filters by occurrence threshold (`mid_occ`), handles repetitive regions, sorts hits by position. Returns anchor array.

**`collect_seed_hits_heap(km, opt, mid_occ, mi, qname, mv, qlen_sum, n_a, rep_len, n_mini_pos, mini_pos)`** — Alternative heap-based implementation of seed collection. More memory-efficient for high-frequency minimizers. Enabled by `MM_F_HEAP_SORT` flag.

**`chain_post(opt, max_chain_gap_ref, mi, km, qlen, n_segs, qlens, n_regs, regs, a)`** — Post-processes chains after initial chaining. Performs secondary chain selection, gap filtering, and prepares chains for alignment stage.

**`align_regs(opt, mi, km, qlen, seq, n_regs, regs, a)`** — Performs base-level alignment for each region using dynamic programming. Calls `mm_align_skeleton()` for skeleton-guided alignment. Returns refined regions with CIGAR strings.

**`merge_hits(s)`** — Merges partial results when using split indices:
1. Reads partial results from multiple temporary files
2. Combines regions from each index partition
3. Restores proper reference IDs by applying `rid_shift` offsets
4. Applies post-processing (error estimation, MAPQ calculation)

Enables efficient split-index mapping and reduction of peak memory.

### Memory Management

**`mm_tbuf_init()`** — Allocates and initializes a thread buffer for mapping operations. Contains per-thread memory pool (`km`) and timing statistics.

**`mm_tbuf_destroy(b)`** — Frees a thread buffer and its associated memory pool.

**`mm_tbuf_get_km(b)`** — Returns the memory pool (`kalloc` arena) from a thread buffer for custom allocations.

**`mm_trbuf_init(batch_max_reads, opt)`** — Initializes a thread read buffer for batched processing. Contains accumulation and pending batches for GPU-accelerated or pipelined chaining.

**`mm_trbuf_destroy(tr)`** — Frees a thread read buffer and both batch structures.

