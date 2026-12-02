.. SPDX-FileCopyrightText: Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved.
.. SPDX-License-Identifier: Apache-2.0

.. meta::
  :description: minimap2 on ROCm documentation.
  :keywords: ROCm-LS, life sciences, minimap2 for AMD ROCm documentation, AMD minimap2

.. _index:

******************************
minimap2 on ROCm documentation
******************************

minimap2 is a widely used pairwise sequence aligner for long reads and assemblies, developed by Heng Li and released under the MIT license. It aligns Oxford Nanopore and PacBio HiFi/CLR reads, spliced cDNA and RNA reads, short reads, and whole genome assemblies against large reference genomes.

minimap2 on ROCm adds optional GPU acceleration on AMD Instinct™ GPUs through ROCm/HIP. The chaining stage (``--gpu-chain``) and base-level alignment stage (``--gpu-align``) can run on the GPU, while indexing and seeding remain on the CPU. Without these options, the program behaves identically to upstream minimap2 and produces the same output.

The minimap2 on ROCm key features include:

- GPU-accelerated chaining and base-level alignment via HIP.

- Full compatibility with upstream minimap2 input and output formats.

- Docker, Apptainer, Debian, and RPM packaging for AMD ROCm environments.

- Python bindings for programmatic access with ROCm support.

The code is open and hosted at `<https://github.com/AMD-Ecosystem/minimap2>`_.

The documentation is structured as follows:

.. grid:: 2
  :gutter: 3

  .. grid-item-card:: Install

    * :doc:`install/installation`

  .. grid-item-card:: Reference

    * :doc:`reference/support-limitations`
    * `minimap2 upstream documentation <https://TODO-minimap2-upstream-docs>`_

  .. grid-item-card:: Related content

    * `minimap2 on ROCm blog <https://TODO-minimap2-blog>`_

  .. grid-item-card:: About

    * :doc:`license`
