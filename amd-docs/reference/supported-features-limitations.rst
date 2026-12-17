.. SPDX-FileCopyrightText: Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved.
.. SPDX-License-Identifier: MIT

.. meta::
   :description: minimap2 on ROCm supported features and limitations, GPU-accelerated operations, known differences, and memory requirements.
   :keywords: ROCm-LS, life sciences, minimap2 supported features, GPU acceleration, AMD ROCm

.. _minimap2-supported-features-limitations:

***************************************
Supported features and limitations
***************************************

This page describes which minimap2 operations are GPU-accelerated on ROCm, where GPU and CPU output can differ, and the performance and memory characteristics of the GPU options.

These features have been validated on MI355X (gfx950) and MI300X / MI325X (gfx942).

Supported features
==================

GPU-accelerated operations
~~~~~~~~~~~~~~~~~~~~~~~~~~

minimap2's mapping pipeline has three stages: seeding, chaining, and alignment. Two of these can run on the GPU and are switched on independently: chaining with ``--gpu-chain`` (or ``--gpu-chain-exact``) and base-level alignment with ``--gpu-align``. Without these options, minimap2 runs entirely on the CPU and its output is byte-identical to upstream minimap2 2.31. Indexing and seeding always run on the CPU.

.. list-table::
   :header-rows: 1

   * - Option
     - What it does
   * - ``--gpu-chain``
     - Chaining on the GPU. Evaluates every predecessor (``--max-chain-skip`` infinity), so the output can differ slightly from the CPU (see :ref:`Known differences <minimap2-known-differences>` below).
   * - ``--gpu-chain-exact``
     - Chaining on the GPU with output identical to the CPU. Slower than ``--gpu-chain``.
   * - ``--gpu-align``
     - Base-level alignment on the GPU. As on the CPU, base-level alignment only happens when ``-a`` or ``-c`` is given.
   * - ``--gpu-cfg FILE``
     - Optional tuning file for GPU chaining. Without it, batch sizes are derived from the GPU and the host at start-up.

The following table shows what runs on the GPU for each preset; all other work for that preset runs on the CPU.

.. list-table::
   :header-rows: 1

   * - Preset
     - Typical input
     - Chaining with ``--gpu-chain``
     - Alignment with ``--gpu-align``
   * - ``map-ont`` / ``lr`` (default)
     - Oxford Nanopore reads
     - GPU
     - GPU
   * - ``map-hifi`` / ``map-ccs`` / ``lr:hq``
     - PacBio HiFi and other accurate long reads
     - GPU
     - GPU
   * - ``map-pb`` / ``map10k``
     - PacBio CLR reads
     - GPU
     - GPU
   * - ``map-iclr``
     - Illumina Complete Long Reads
     - GPU
     - GPU
   * - ``splice`` / ``splice:hq`` / ``cdna``
     - Spliced long reads (cDNA, direct RNA, Iso-Seq)
     - GPU
     - GPU (spliced kernel)
   * - ``ava-ont`` / ``ava-pb``
     - Read overlap
     - GPU
     - GPU when ``-c`` is given (overlap mode skips base-level alignment by default)
   * - ``asm5`` / ``asm10`` / ``asm20`` / ``lr:hqae``
     - Assembly to reference
     - CPU (these presets use RMQ chaining)
     - GPU; very large alignments are handed to CPU threads
   * - ``sr`` / ``short``
     - Short reads, single or paired
     - CPU
     - CPU
   * - ``splice:sr``
     - Spliced short reads
     - CPU
     - CPU for paired-end reads

The tests and benchmark for this release exercise the GPU options with ``map-ont``, ``map-hifi``, ``map-pb``, ``splice``, ``sr``, and ``asm20``. GPU routing for the remaining presets follows the same logic.

The following GPU kernels power these options (HIP code, built for gfx942 and gfx950; the chaining kernels derive from mm2-gb):

.. list-table::
   :header-rows: 1

   * - Kernel
     - Purpose
   * - ``ksw_extd2_gpu_multialign``
     - Base-level alignment with dual affine gap cost (long-read and assembly presets)
   * - ``ksw_extz2_gpu_multialign``
     - Base-level alignment with single affine gap cost (selected when both gap costs are equal)
   * - ``ksw_exts2_gpu_multialign``
     - Spliced alignment (``-x splice``, ``-x splice:hq``)
   * - ``ksw_backtrack_batch_kernel``
     - Builds the CIGAR on the GPU from the alignment traceback
   * - ``score_generation_*`` (``plscore.cu``)
     - Chaining score computation: a forward-push kernel for ``--gpu-chain``, backward-scan kernels for ``--gpu-chain-exact``
   * - ``range_selection_kernel_*`` (``plrange.cu``)
     - For each anchor, the range of predecessor anchors the chaining score computation must consider


Limitations
===========

Operations not GPU-accelerated
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

The following operations run on the CPU even when the GPU options are given. The results are still correct, they are just not accelerated:

- **Indexing and seeding.** Minimizer sketching, index construction, and seed lookup run on the CPU.
- **RMQ chaining** (``--rmq``, used by the ``asm5`` / ``asm10`` / ``asm20`` and ``lr:hqae`` presets) runs on the CPU.
- **Fragment chaining.** Paired-end reads mapped as joint fragments, and every run that sets a maximum fragment length (``-F``; all ``-x sr`` runs do), are chained on the CPU.
- **Short-read, multi-segment, and no-CIGAR alignment.** With ``--gpu-align``, reads in short-read mode (``-x sr``), multi-segment (paired) reads, and runs without base-level alignment (no ``-a`` / ``-c``) are aligned on the CPU.
- **Very large single alignments.** Alignment tasks above a fixed size cutoff are aligned on CPU threads while the GPU processes the rest of the batch (``--gpu-offload-cells``, ``--gpu-offload-threads``).

.. _minimap2-known-differences:

Known differences between GPU and CPU output
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

- **By default**, ``--gpu-chain`` **is not guaranteed bit-exact:** It evaluates every predecessor (``--max-chain-skip`` infinity). On a very small share of repeat-rich reads (about 0.012% of a full ``map-ont`` dataset; none seen on ``map-hifi`` / ``map-pb``) the chain differs slightly from the CPU (same locus, ``cm:i`` off by 1–2). The result is deterministic. Use ``--gpu-chain-exact`` when output identical to the CPU is required; it is slower.
- **--gpu-align CIGAR ties.** On large datasets, a small share of reads (below 1%) can get a different CIGAR that represents an equally good alignment, because ties are broken differently from the CPU kernel.

GPU performance relative to upstream minimap2
~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~~

Measured on MI355X at 16 threads, relative to upstream minimap2 2.31 on the same host: ``--gpu-align`` is 2.34× faster on ``map-pb``, 1.08× faster on ``map-ont``, and roughly even (0.99×) on ``map-hifi``. ``--gpu-chain`` does not currently outperform CPU chaining.

Memory requirements
~~~~~~~~~~~~~~~~~~~

The GPU options use host memory as well as GPU memory.

- **Host memory:** GPU chaining needs considerably more host memory than a CPU-only run; the amount grows with the installed RAM and the thread count. For ``map-ont`` with ``--gpu-chain`` and ``--gpu-align`` together, use a host with 128 GB RAM or more, or enable only one of the two options.
- **GPU memory.** ``--gpu-align`` budgets up to 4 GB per thread and at most half of the free GPU memory; the budget can be lowered with ``--gpu-batch-max-mem``.
