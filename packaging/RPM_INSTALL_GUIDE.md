# Installing minimap2 from an RPM Package

This guide covers installing the minimap2 `.rpm` package on RPM-based Linux
distributions (RHEL, Rocky Linux, CentOS, Fedora, SLES 15), either from the AMD
repository or from an `.rpm` file.

## Table of Contents

- [Prerequisites](#prerequisites)
- [Install from the AMD Repository](#install-from-the-amd-repository)
  - [RHEL / Rocky 9](#rhel--rocky-9)
  - [SLES 15](#sles-15)
- [Standard RPM (RHEL / Rocky / Fedora)](#standard-rpm-rhel--rocky--fedora)
  - [AMD GPU Package](#amd-gpu-package)
    - [Option A: ROCm Docker Image (Recommended)](#option-a-rocm-docker-image-recommended)
    - [Option B: Bare RHEL / Rocky 9](#option-b-bare-rhel--rocky-9)
- [SLES 15 RPM](#sles-15-rpm)
  - [AMD GPU Package (SLES 15)](#amd-gpu-package-sles-15)
- [Verifying the Installation](#verifying-the-installation)
- [Uninstalling](#uninstalling)
- [Next Steps](#next-steps)

## Prerequisites

- **Standard RPM:** RHEL 9, Rocky Linux 9, or Fedora 38+ (x86_64). The
  released package is built on RHEL 9 (UBI 9).
- **SLES RPM:** SLES 15 (x86_64). The released package is built on SLES 15 SP7
  and needs glibc 2.38 or newer.
- For the **AMD GPU** build:
  - ROCm 10.0 repository configured
  - Supported AMD GPU: **MI300X / MI325X** (gfx942) or **MI350X / MI355X** (gfx950)

---

## Install from the AMD Repository

> **Placeholders.** The repository details are not final and will be replaced
> when the packages are published:
> `<AMD_RPM_REPO_URL>` (RHEL repository URL), `<AMD_SLES_REPO_URL>` (SLES
> repository URL) and `<AMD_REPO_KEY_URL>` (signing key).

The package depends on the ROCm runtime, so the ROCm repository is registered
first. The package manager then pulls the ROCm packages in automatically.

### RHEL / Rocky 9

```bash
# 1. ROCm repository: step 1 of "Option B: Bare RHEL / Rocky 9" below

# 2. AMD repository that serves minimap2
sudo tee /etc/yum.repos.d/amd-repo.repo << EOF
[amd-repo]
name=AMD repository
baseurl=<AMD_RPM_REPO_URL>
enabled=1
gpgcheck=1
gpgkey=<AMD_REPO_KEY_URL>
EOF

# 3. Install
sudo dnf install -y minimap2
```

To upgrade later: `sudo dnf upgrade minimap2`.

### SLES 15

```bash
# 1. ROCm repository: step 1 of "AMD GPU Package (SLES 15)" below

# 2. AMD repository that serves minimap2
sudo rpm --import "<AMD_REPO_KEY_URL>"
sudo zypper addrepo --refresh "<AMD_SLES_REPO_URL>" amd-repo
sudo zypper --gpg-auto-import-keys refresh

# 3. Install
sudo zypper install minimap2
```

To upgrade later: `sudo zypper update minimap2`.

Then see [Verifying the Installation](#verifying-the-installation). To install
an `.rpm` file instead (downloaded, or built from source), use the sections
below.

---

## Standard RPM (RHEL / Rocky / Fedora)

### AMD GPU Package

The AMD GPU `.rpm` depends on `amdrocm-runtime<major.minor>` (e.g.
`amdrocm-runtime10.0`) of the ROCm release it was built against, which is
provided by the ROCm repository.

#### Option A: ROCm Docker Image (Recommended)

AMD does not publish a RHEL-family ROCm 10 dev image, so start from a UBI
image and add the ROCm repository as in Option B:

```bash
docker run -it --rm --entrypoint bash \
  --device=/dev/kfd --device=/dev/dri \
  --group-add=44 --group-add=109 \
  --ipc=host --cap-add=SYS_PTRACE \
  --security-opt seccomp=unconfined \
  --shm-size=128G \
  -v ./:/workspace \
  registry.access.redhat.com/ubi9/ubi
```

| Flag | Purpose |
|------|---------|
| `--device=/dev/kfd` | AMD GPU kernel fusion driver — required for GPU compute access |
| `--device=/dev/dri` | GPU render nodes — required for GPU device access |
| `--group-add=44` | Add the `video` group (GID 44) — grants permission to access `/dev/dri` |
| `--group-add=109` | Add the `render` group (GID 109) — grants permission to access `/dev/kfd` |

Inside the container, add the ROCm repository (Option B, step 1), then:

```bash
dnf install -y /workspace/minimap2-*.rpm
```

#### Option B: Bare RHEL / Rocky 9

On a system without ROCm, add the ROCm repository first. See the
[ROCm installation guide](https://rocm.docs.amd.com/en/docs-10.0.0/install/rocm.html)
for driver setup, EPEL/CRB prerequisites, and GPU access permissions.

##### 1. Add the ROCm repository

```bash
sudo tee /etc/yum.repos.d/amdrocm-stable.repo << EOF
[amdrocm-stable]
name=ROCm
baseurl=https://stable.repo.amd.com/rocm/core/packages/rhel9/x86_64
enabled=1
gpgcheck=1
gpgkey=https://stable.repo.amd.com/rocm/gpg/packages.gpg
EOF

sudo dnf clean all
```

Use `rhel8` or `rhel10` in the `baseurl` for those releases.

##### 2. Install minimap2

```bash
sudo dnf install -y ./minimap2-*.rpm
```

`dnf` will automatically pull in the required ROCm packages.

---

## SLES 15 RPM

SLES 15 uses `zypper` as its package manager and has different package
naming conventions (e.g. `libz1` instead of `zlib`).

### AMD GPU Package (SLES 15)

#### 1. Add the ROCm repository

```bash
sudo rpm --import https://stable.repo.amd.com/rocm/gpg/packages.gpg

sudo zypper addrepo --refresh \
  "https://stable.repo.amd.com/rocm/core/packages/sles15/x86_64" \
  amdrocm-stable

sudo zypper --gpg-auto-import-keys refresh
```

#### 2. Install minimap2

```bash
sudo zypper install ./minimap2-*.rpm
```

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
Release     : 0.1.alpha1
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
2.31.0-alpha.1
```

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

- [USAGE.md](/usr/share/doc/minimap2/USAGE.md) — Full usage documentation covering presets, GPU acceleration, command-line options, output formats, workflows, and troubleshooting.
- `man minimap2` — Man page with a complete option reference.
