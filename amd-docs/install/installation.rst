.. SPDX-FileCopyrightText: Copyright (C) 2026 Advanced Micro Devices, Inc. All rights reserved.
.. SPDX-License-Identifier: Apache-2.0

.. meta::
   :description: minimap2 is a widely used pairwise sequence aligner for long reads and assemblies with optional GPU acceleration on AMD Instinct GPUs.
   :keywords: ROCm-LS, life sciences, minimap2 on ROCm installation, install minimap2 for AMD ROCm

.. _installing-minimap2:

*****************************
Installing minimap2 on ROCm
*****************************

This page covers system requirements, installation, and verification for minimap2 on ROCm.

System requirements
===================

.. list-table::
   :header-rows: 1

   * - ROCm version
     - OS
     - AMD Instinct™ GPU
   * - 10.0
     - Docker image: any Linux host with Docker.

       Native packages (x86_64): Ubuntu 24.04 and 26.04
       (one ``.deb``), RHEL 9 (``.rpm``), SLES 15 SP7 (``.rpm``).

       .. note::

          The ``.deb`` and the SLES ``.rpm`` require glibc 2.38 or newer,
          so the ``.deb`` does not install on Ubuntu 22.04.

     - MI300X / MI325X (gfx942) or MI355X (gfx950). Not needed for CPU-only use.

For GPU acceleration, install the AMD GPU driver (``amdgpu``) on the host and give your user access
to the GPU by following the
`Install AMD ROCm 10.0.0 <https://rocm.docs.amd.com/en/docs-10.0.0/install/rocm.html>`_ guide:

.. code-block:: bash

   # GPU access for the current user (log out/in or reboot to apply)
   sudo usermod -a -G render,video $LOGNAME

Install ROCm 10.0
=================

The native minimap2 packages depend on the ROCm runtime package ``amdrocm-runtime10.0``. Register
the public ROCm repository once; the package manager then installs the ROCm runtime together with
minimap2. Skip this section when using the Docker image, which already contains the ROCm runtime.
One package serves both GPU families (gfx942 and gfx950).

Ubuntu 24.04 / 26.04:

.. code-block:: bash

   sudo apt update && sudo apt install -y wget gpg
   . /etc/os-release && \
       sudo mkdir -p --mode=0755 /etc/apt/keyrings && \
       wget -qO- https://stable.repo.amd.com/rocm/gpg/packages.gpg | \
           gpg --dearmor | sudo tee /etc/apt/keyrings/amdrocm.gpg > /dev/null && \
       sudo tee /etc/apt/sources.list.d/amdrocm-stable.sources << EOF
   Types: deb
   URIs: https://stable.repo.amd.com/rocm/core/packages/${ID}${VERSION_ID//./}/
   Suites: stable
   Components: main
   Architectures: amd64
   Signed-By: /etc/apt/keyrings/amdrocm.gpg
   EOF
   sudo apt update

RHEL 9:

.. code-block:: bash

   sudo tee /etc/yum.repos.d/amdrocm-stable.repo << EOF
   [amdrocm-stable]
   name=ROCm
   baseurl=https://stable.repo.amd.com/rocm/core/packages/rhel9/x86_64
   enabled=1
   gpgcheck=1
   gpgkey=https://stable.repo.amd.com/rocm/gpg/packages.gpg
   EOF
   sudo dnf clean all

SLES 15:

.. code-block:: bash

   sudo rpm --import https://stable.repo.amd.com/rocm/gpg/packages.gpg
   sudo zypper addrepo --refresh \
     "https://stable.repo.amd.com/rocm/core/packages/sles15/x86_64" amdrocm-stable
   sudo zypper --gpg-auto-import-keys refresh

Install minimap2
================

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
     - ``https://repo.radeon.com/minimap2/apt/2.31/``
   * - ``.rpm``
     - RHEL 9
     - ``https://repo.radeon.com/minimap2/el9/2.31/main/``
   * - ``.rpm``
     - SLES 15
     - ``https://repo.radeon.com/minimap2/zyp/2.31/main/``

Docker image
------------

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

Native packages
---------------

Register the ROCm repository (previous section) and the AMD repository that serves minimap2,
then install with the system package manager. The ROCm runtime is pulled in as a dependency.
On Ubuntu, the distribution ships its own ``minimap2`` package (upstream minimap2 without GPU
acceleration: 2.26 on 24.04, 2.27 on 26.04), so the AMD repository is pinned to ensure
``apt`` always selects the AMD package.

Ubuntu 24.04 / 26.04:

.. code-block:: bash

   # AMD repository that serves minimap2
   wget -qO- "https://repo.radeon.com/rocm/rocm.gpg.key" | \
       gpg --dearmor | sudo tee /etc/apt/keyrings/amd-repo.gpg > /dev/null
   sudo tee /etc/apt/sources.list.d/amd-repo.sources << EOF
   Types: deb
   URIs: https://repo.radeon.com/minimap2/apt/2.31/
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

RHEL 9:

.. code-block:: bash

   # AMD repository that serves minimap2
   sudo tee /etc/yum.repos.d/amd-repo.repo << EOF
   [amd-repo]
   name=AMD repository
   baseurl=https://repo.radeon.com/minimap2/el9/2.31/main/
   enabled=1
   gpgcheck=1
   gpgkey=https://repo.radeon.com/rocm/rocm.gpg.key
   EOF
   sudo dnf install -y minimap2

SLES 15:

.. code-block:: bash

   # AMD repository that serves minimap2
   sudo rpm --import "https://repo.radeon.com/rocm/rocm.gpg.key"
   sudo zypper addrepo --refresh "https://repo.radeon.com/minimap2/zyp/2.31/main/" amd-repo
   sudo zypper --gpg-auto-import-keys refresh
   sudo zypper install minimap2

A downloaded package file installs the same way once the ROCm repository is registered:
``sudo apt install ./minimap2-*.deb``, ``sudo dnf install ./minimap2-*.rpm``, or
``sudo zypper install ./minimap2-*.rpm``.

Verify
======

Confirm that ROCm sees your AMD Instinct GPU and that minimap2 is installed. When using the
Docker image, run these commands through ``docker run`` with the GPU flags shown above.

.. code-block:: bash

   /opt/rocm/core-10.0/bin/rocminfo | grep -i 'Marketing Name'   # your AMD Instinct GPU is listed
   minimap2 --version                                             # 2.31.x
   man minimap2                                                   # option reference (also mm2_seed, mm2_chain, mm2_align)

Then confirm that the GPU path produces correct results by mapping the same reads on CPU and GPU
and comparing. ``--gpu-chain-exact`` is the GPU chaining mode whose output is identical to the CPU:

.. code-block:: bash

   minimap2 -a ref.fa reads.fq > cpu.sam
   minimap2 -a --gpu-chain-exact --gpu-align ref.fa reads.fq > gpu.sam
   diff <(grep -v '^@PG' cpu.sam) <(grep -v '^@PG' gpu.sam) && echo "GPU output matches CPU"

On large data sets ``--gpu-align`` might report a different but equivalent CIGAR for a small share
of reads (see :doc:`../reference/supported-features`); use a small input such as the
``test/MT-human.fa`` and ``test/MT-orang.fa`` pair from the repository for this check.

Build from source
=================

Building requires CMake 3.18 or newer, a C/C++ compiler, and, for the GPU build, the ROCm 10.0
development package (``amdrocm-runtime-dev10.0`` on Ubuntu, ``amdrocm-runtime-devel10.0`` on
RHEL and SLES), which provides ``hipcc``. The build is driven by CMake presets; ``BUILD_GUIDE.md``
in the repository lists all presets (CPU-only, gfx942, packaging, and others).

.. code-block:: bash

   git clone --recurse-submodules https://github.com/AMD-Ecosystem/minimap2.git && cd minimap2
   cmake --preset amd-default && cmake --build --preset amd-default -j$(nproc)
   ./out/amd-default/build/bin/minimap2 --version
