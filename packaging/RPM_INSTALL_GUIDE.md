# Installing minimap2 from an RPM Package

This guide covers installing the minimap2 `.rpm` package on RPM-based Linux
distributions (RHEL, Rocky Linux, Fedora, SLES 15) from the AMD
repository, and installing an `.rpm` built from source.

## Table of Contents

- [Prerequisites](#prerequisites)
- [Install from the AMD Repository](#install-from-the-amd-repository)
  - [RHEL / Rocky 9](#rhel--rocky-9)
  - [SLES 15](#sles-15)
  - [Installing in a Docker Container](#installing-in-a-docker-container)
- [Install a Package Built from Source](#install-a-package-built-from-source)
- [Verifying the Installation](#verifying-the-installation)
- [Uninstalling](#uninstalling)
- [Next Steps](#next-steps)

## Prerequisites

- **RHEL-family package:** RHEL 9, Rocky Linux 9, or Fedora 38+ (x86_64). The
  released package is built and tested on RHEL 9.8 (UBI 9.8) and needs glibc
  2.34 or newer, so it does not install on RHEL 8. For RHEL 8, build the
  package on RHEL 8
  (see the [Docker guide](DOCKER_GUIDE.md#building-the-rpm-image-rhelubi)).
- **SLES package:** SLES 15 (x86_64). The released package is built on SLES 15 SP7
  and needs glibc 2.38 or newer.
- For the **AMD GPU** build:
  - ROCm 10.0 repository configured
  - Supported AMD GPU: **MI300X / MI325X** (gfx942) or **MI350X / MI355X** (gfx950)

---

## Install from the AMD Repository

The package depends on the ROCm runtime, so the ROCm repository is registered
first. The package manager then pulls the ROCm packages in automatically. See
the [ROCm installation guide](https://rocm.docs.amd.com/en/docs-10.0.0/install/rocm.html)
for driver setup, EPEL/CRB prerequisites, and GPU access permissions.

### RHEL / Rocky 9

```bash
# 1. ROCm repository
sudo tee /etc/yum.repos.d/amdrocm-stable.repo << EOF
[amdrocm-stable]
name=ROCm
baseurl=https://stable.repo.amd.com/rocm/core/packages/rhel9/x86_64
enabled=1
gpgcheck=1
gpgkey=https://stable.repo.amd.com/rocm/gpg/packages.gpg
EOF

# 2. AMD repository that serves minimap2
sudo tee /etc/yum.repos.d/amd-repo.repo << EOF
[amd-repo]
name=AMD repository
baseurl=https://repo.radeon.com/minimap2/el9/2.31.0/main/
enabled=1
gpgcheck=1
gpgkey=https://repo.radeon.com/rocm/rocm.gpg.key
EOF

# 3. Install
sudo dnf clean all
sudo dnf install -y minimap2
```

To upgrade later: `sudo dnf upgrade minimap2`.

### SLES 15

SLES 15 uses `zypper` as its package manager and has different package
naming conventions (e.g. `libz1` instead of `zlib`), so it has its own package
and repository.

```bash
# 1. ROCm repository
sudo rpm --import https://stable.repo.amd.com/rocm/gpg/packages.gpg
sudo zypper addrepo --refresh \
  "https://stable.repo.amd.com/rocm/core/packages/sles15/x86_64" \
  amdrocm-stable

# 2. AMD repository that serves minimap2
sudo rpm --import "https://repo.radeon.com/rocm/rocm.gpg.key"
sudo zypper addrepo --refresh "https://repo.radeon.com/minimap2/zyp/2.31.0/main/" amd-repo
sudo zypper --gpg-auto-import-keys refresh

# 3. Install
sudo zypper install minimap2
```

To upgrade later: `sudo zypper update minimap2`.

Then see [Verifying the Installation](#verifying-the-installation).

### Installing in a Docker Container

To only run minimap2 in a container, use the released image `rocm/minimap2:2.31`
(see the [Docker guide](DOCKER_GUIDE.md#released-image)). To install the
package into a container of your own: AMD does not publish a RHEL-family
ROCm 10 dev image, so start from a UBI image:

```bash
docker run -it --rm --entrypoint bash \
  --device=/dev/kfd --device=/dev/dri \
  --group-add=44 --group-add=109 \
  registry.access.redhat.com/ubi9/ubi
```

| Flag | Purpose |
|------|---------|
| `--device=/dev/kfd` | AMD GPU kernel fusion driver — required for GPU compute access |
| `--device=/dev/dri` | GPU render nodes — required for GPU device access |
| `--group-add=44` | Add the `video` group (GID 44) — grants permission to access `/dev/dri` |
| `--group-add=109` | Add the `render` group (GID 109) — grants permission to access `/dev/kfd` |

Inside the container, run the [RHEL / Rocky 9](#rhel--rocky-9) steps above
without `sudo`.

---

## Install a Package Built from Source

To build the `.rpm` yourself, use the `rpm-package-amd` preset
([RHEL / Rocky / Fedora](../BUILD_GUIDE.md#building-an-rpm-package-rpm)) or the
`sles-rpm-package-amd` preset
([SLES 15](../BUILD_GUIDE.md#building-a-sles-15-rpm-package-rpm)), or build it
in Docker and copy it out (see
[Extracting Packages from Docker](DOCKER_GUIDE.md#extracting-packages-from-docker)).

The AMD GPU `.rpm` depends on `amdrocm-runtime<major.minor>` (e.g.
`amdrocm-runtime10.0`) of the ROCm release it was built against, so register
the ROCm repository first (step 1 for your distribution in
[Install from the AMD Repository](#install-from-the-amd-repository)). Then
install the file; the package manager pulls in the required ROCm packages:

```bash
sudo dnf install -y ./minimap2-*.rpm      # RHEL / Rocky / Fedora
sudo zypper install ./minimap2-*.rpm      # SLES 15
```

A CPU-only package (`rpm-package` or `sles-rpm-package` preset) has no ROCm
dependency and installs the same way without the ROCm repository.

---

## Verifying the Installation

```bash
# Check the installed package
rpm -qi minimap2

# Verify the binary runs
minimap2 --version

# List installed files
rpm -ql minimap2

# View man pages
man minimap2
man mm2_seed
man mm2_chain
man mm2_align
```

**Expected output:**

```
$ rpm -qi minimap2
Name        : minimap2
Version     : 2.31.0
Release     : 1
Architecture: x86_64
License     : MIT
Group       : Applications/Engineering
URL         : https://github.com/AMD-Ecosystem/minimap2
Summary     : A versatile pairwise aligner for genomic and spliced nucleotide sequences
Description :
minimap2 is a fast sequence mapping and alignment program that can find
overlaps between long noisy reads, or map long reads or their assemblies
to a reference genome optionally with GPU acceleration.
```

```
$ minimap2 --version
2.31.0+g39c306a
```

The part after `+` is the source commit of the build and can differ.

```
$ rpm -ql minimap2
/usr/bin/minimap2
/usr/bin/mm2_align
/usr/bin/mm2_chain
/usr/bin/mm2_seed
/usr/include/minimap2/minimap.h
/usr/lib64/cmake/minimap2/minimap2Config.cmake
/usr/lib64/cmake/minimap2/minimap2ConfigVersion.cmake
/usr/lib64/cmake/minimap2/minimap2Targets-release.cmake
/usr/lib64/cmake/minimap2/minimap2Targets.cmake
/usr/lib64/libminimap2.so
/usr/share/doc/minimap2/LICENSE.txt
/usr/share/doc/minimap2/NEWS.md
/usr/share/doc/minimap2/USAGE.md
/usr/share/man/man1/minimap2.1.gz
/usr/share/man/man1/mm2_align.1.gz
/usr/share/man/man1/mm2_chain.1.gz
/usr/share/man/man1/mm2_seed.1.gz
/usr/share/minimap2/configs/gpu_config.json
```

---

## Uninstalling

**Fedora / RHEL / Rocky:**

```bash
sudo dnf remove minimap2
```

**SLES 15:**

```bash
sudo zypper remove minimap2
```

**Direct RPM removal (any distro):**

```bash
sudo rpm -e minimap2
```

---

## Next Steps

Once minimap2 is installed, see the following guides:

- [USAGE.md](../USAGE.md) (installed as `/usr/share/doc/minimap2/USAGE.md`) — Full usage documentation covering presets, GPU acceleration, command-line options, output formats, workflows, and troubleshooting.
- `man minimap2` — Man page with a complete option reference.
