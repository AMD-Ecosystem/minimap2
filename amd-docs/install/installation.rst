.. SPDX-FileCopyrightText: Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved.
.. SPDX-License-Identifier: MIT

.. meta::
   :description: minimap2 is a widely used pairwise sequence aligner for long reads and assemblies with optional GPU acceleration on AMD Instinct GPUs.
   :keywords: ROCm-LS, life sciences, minimap2 on ROCm installation, install minimap2 for AMD ROCm

.. _installing-minimap2:

*****************************
Installing minimap2 on ROCm
*****************************

This page covers system requirements, installation, and verification for minimap2 on ROCm with AMD Instinct™ GPU.

System requirements
===================

.. list-table::
   :header-rows: 1

   * - Installation method
     - ROCm version
     - OS
     - AMD Instinct GPU
   * - Docker image
     - 10.0.0
     - Ubuntu 24.04
     - MI355X, MI325X, MI300X
   * - Native packages
     - 10.0.0
     - Ubuntu 24.04 or 26.04, 
       RHEL 9.8, or
       SLES 15.7
     - MI355X, MI325X, MI300X

For GPU acceleration, install the AMD GPU driver (``amdgpu``) on the host by following the `Install AMD ROCm 10.0.0 <https://rocm.docs.amd.com/en/docs-10.0.0/install/rocm.html>`_ guide, then add your user to the render and video groups so it can access the GPU device nodes:

.. code-block:: bash

   # GPU access for the current user (log out/in or reboot to apply)
   sudo usermod -a -G render,video $LOGNAME

Locations for the Docker image and native packages
==================================================

minimap2 is released as a Docker image and as native packages. The package and program are both
called ``minimap2``; the packages also install the staged tools ``mm2_seed``, ``mm2_chain``, and
``mm2_align``, the man pages, and ``libminimap2.so``.

.. list-table::
   :header-rows: 1
   :widths: 15 35 50

   * - Artifact
     - Platform
     - Location
   * - Docker image
     - Any Linux host with Docker (Ubuntu 24.04 image with the ``.deb`` and ROCm runtime)
     - ``rocm/minimap2:2.31``
   * - ``.deb``
     - Ubuntu 24.04 and 26.04
     - ``https://repo.radeon.com/minimap2/apt/2.31.0/``
   * - ``.rpm``
     - RHEL 9.8
     - ``https://repo.radeon.com/minimap2/el9/2.31.0/main/``
   * - ``.rpm``
     - SLES 15
     - ``https://repo.radeon.com/minimap2/zyp/2.31.0/main/``

Installing using Docker image
=============================

The image contains minimap2 and the ROCm runtime; the host needs only Docker and, for GPU runs,
the AMD GPU driver. The image has no entrypoint, so pass the program explicitly. Output goes to
stdout. Redirect it on the host and do not pass ``-t`` to ``docker run``. ``--group-add=44``
(video) and ``--group-add=109`` (render) are the usual group IDs on Ubuntu hosts; use the IDs
for your host (``getent group video render``).

.. code-block:: bash

   docker pull rocm/minimap2:2.31
   export IMAGE="rocm/minimap2:2.31"

   # GPU-accelerated mapping; reads the current directory, writes aln.sam on the host
   docker run --rm \
     --device=/dev/kfd --device=/dev/dri --group-add=44 --group-add=109 \
     -v "$PWD":/data \
     "$IMAGE" \
     minimap2 -ax map-ont --gpu-chain --gpu-align /data/ref.fa /data/reads.fq > aln.sam

   # CPU-only mapping needs no GPU flags
   docker run --rm -v "$PWD":/data "$IMAGE" \
     minimap2 -ax map-ont /data/ref.fa /data/reads.fq > aln.sam

.. _native-packages:

Installing using native packages
================================

.. _register-rocm-repository:

Register the ROCm 10.0.0 package repository
-----------------------------------------

The native minimap2 packages depend on the ROCm runtime package ``amdrocm-runtime10.0``. Register
the public ROCm repository once. Open `Install AMD ROCm 10.0.0 <https://rocm.docs.amd.com/en/docs-10.0.0/install/rocm.html>`_, select your system information 
and your Linux distribution in the installation selector, and follow the steps under the **Register ROCm repositories**. The section appears after you make your selections. 

Install the minimap2 package
-----------------------------

Install minimap2 with the system package manager. The ROCm runtime is pulled in as a dependency.
On Ubuntu, the distribution ships its own ``minimap2`` package (upstream minimap2 without GPU
acceleration: 2.26 on 24.04, 2.27 on 26.04), so the AMD repository is pinned to ensure
``apt`` always selects the AMD package.
Pick the commands for your distribution:

Ubuntu 24.04 / 26.04:

.. code-block:: bash

   # AMD repository that serves minimap2
   wget -qO- "https://repo.radeon.com/rocm/rocm.gpg.key" | \
       gpg --dearmor | sudo tee /etc/apt/keyrings/amd-repo.gpg > /dev/null
   sudo tee /etc/apt/sources.list.d/amd-repo.sources << EOF
   Types: deb
   URIs: https://repo.radeon.com/minimap2/apt/2.31.0/
   Suites: stable
   Components: main
   Architectures: amd64
   Signed-By: /etc/apt/keyrings/amd-repo.gpg
   EOF

   # Prefer the AMD package over Ubuntu's own minimap2
   sudo tee /etc/apt/preferences.d/minimap2 << EOF
   Package: minimap2
   Pin: origin "repo.radeon.com"
   Pin-Priority: 1001
   EOF

   sudo apt update
   apt-cache policy minimap2        # the candidate should come from the AMD repository
   sudo apt install -y minimap2

RHEL 9.8:

.. code-block:: bash

   # AMD repository that serves minimap2
   sudo tee /etc/yum.repos.d/amd-repo.repo << EOF
   [amd-repo]
   name=AMD repository
   baseurl=https://repo.radeon.com/minimap2/el9/2.31.0/main/
   enabled=1
   gpgcheck=1
   gpgkey=https://repo.radeon.com/rocm/rocm.gpg.key
   EOF
   sudo dnf install -y minimap2

SLES 15.7:

.. code-block:: bash

   # AMD repository that serves minimap2
   sudo rpm --import "https://repo.radeon.com/rocm/rocm.gpg.key"
   sudo zypper addrepo --refresh "https://repo.radeon.com/minimap2/zyp/2.31.0/main/" amd-repo
   sudo zypper --gpg-auto-import-keys refresh
   sudo zypper install minimap2

A downloaded package file installs the same way once the ROCm repository is registered:
``sudo apt install ./minimap2-*.deb``, ``sudo dnf install ./minimap2-*.rpm``, or ``sudo zypper install ./minimap2-*.rpm``.

Verify installation
===================

To confirm ROCm sees your AMD Instinct GPU and that minimap2 is installed, run the following. When using the Docker image, run these commands through ``docker run`` with the GPU flags shown in the Docker image section.

.. code-block:: bash

   /opt/rocm/core-10.0/bin/rocminfo | grep -i 'Marketing Name'   # your AMD Instinct GPU is listed
   minimap2 --version                                             # 2.31.x
   man minimap2                                                   # option reference (needs man-db; also mm2_seed, mm2_chain, mm2_align)

To confirm that the GPU path produces correct results, map the same reads on CPU and GPU and compare the output. ``--gpu-chain-exact`` is the GPU chaining mode whose output is identical to the CPU:

.. code-block:: bash

   minimap2 -a ref.fa reads.fq > cpu.sam
   minimap2 -a --gpu-chain-exact --gpu-align ref.fa reads.fq > gpu.sam
   diff <(grep -v '^@PG' cpu.sam) <(grep -v '^@PG' gpu.sam) && echo "GPU output matches CPU"

On large data sets ``--gpu-align`` might report a different but equivalent CIGAR for a small share
of reads (see :doc:`../reference/supported-features-limitations`); use a small input such as the
``test/MT-human.fa`` and ``test/MT-orang.fa`` pair from the repository for this check.

Build from source
=================

To build from source, you need CMake 3.18 or newer and a C/C++ compiler. The GPU build also needs the ROCm 10.0 development package, which provides ``hipcc``: ``amdrocm-runtime-dev10.0`` on Ubuntu or ``amdrocm-runtime-devel10.0`` on RHEL and SLES.
Follow the :ref:`Register the ROCm 10.0.0 package repository <register-rocm-repository>` step above under :ref:`Installing using native packages <native-packages>`, and install the package using your system's package manager.
The build is driven by CMake presets; ``BUILD_GUIDE.md`` in the repository lists all presets (CPU-only, gfx942, packaging, and others).

.. code-block:: bash

   git clone --recurse-submodules https://github.com/AMD-Ecosystem/minimap2.git && cd minimap2
   cmake --preset amd-default && cmake --build --preset amd-default -j$(nproc)
   ./out/amd-default/build/bin/minimap2 --version
