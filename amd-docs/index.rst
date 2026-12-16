.. SPDX-FileCopyrightText: Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved.
.. SPDX-License-Identifier: MIT

.. meta::
  :description: minimap2 on ROCm documentation.
  :keywords: ROCm-LS, life sciences, minimap2 for AMD ROCm documentation, AMD minimap2

.. _index:

******************************
minimap2 on ROCm documentation
******************************

minimap2 is a widely used pairwise sequence aligner for long reads and assemblies. It aligns `Oxford Nanopore <https://nanoporetech.com/platform/technology>`_ and PacBio `HiFi <https://www.pacb.com/technology/hifi-sequencing/>`_/`CLR <https://www.pacb.com/wp-content/uploads/From-CLR-to-HiFi-for-genome-assembly.pdf>`_ reads, spliced cDNA and RNA reads, short reads, and whole genome assemblies against large reference genomes.

minimap2 on ROCm adds optional GPU acceleration on AMD Instinct™ GPUs through ROCm/HIP. The chaining stage (``--gpu-chain``) and base-level alignment stage (``--gpu-align``) can run on the GPU, while indexing and seeding remain on the CPU. Without these options, the program behaves identically to upstream minimap2 and produces the same output.

The minimap2 on ROCm key features include:

- GPU-accelerated chaining and base-level alignment via HIP.

- Full compatibility with upstream minimap2 input and output formats.

- Docker image and native Debian (``.deb``) and RPM packages for AMD ROCm environments.

- Python bindings (``mappy``) with the GPU options when built from source.

The code is open and hosted at `<https://github.com/AMD-Ecosystem/minimap2>`_.

The documentation is structured as follows:

.. grid:: 2
  :gutter: 3

  .. grid-item-card:: Install

    * :doc:`install/installation`

  .. grid-item-card:: Reference

    * :doc:`reference/supported-features-limitations`
    * `minimap2 upstream documentation <https://github.com/lh3/minimap2/blob/master/README.md>`_

To contribute to minimap2 on ROCm, refer to
`Contributing to minimap2 on ROCm <https://github.com/AMD-Ecosystem/minimap2/blob/amd-develop/CONTRIBUTING.md>`_.

You can find licensing information on the
:doc:`Licensing <license>` page.

