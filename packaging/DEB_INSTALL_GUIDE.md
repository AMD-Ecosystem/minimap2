# Installing minimap2 from a Debian Package

This guide covers installing the minimap2 `.deb` package on Ubuntu from the
AMD apt repository, and installing a `.deb` built from source.

## Table of Contents

- [Prerequisites](#prerequisites)
- [Install from the AMD Repository](#install-from-the-amd-repository)
  - [Installing in a Docker Container](#installing-in-a-docker-container)
- [Install a Package Built from Source](#install-a-package-built-from-source)
- [Verifying the Installation](#verifying-the-installation)
- [Uninstalling](#uninstalling)
- [Next Steps](#next-steps)

## Prerequisites

- Ubuntu 24.04 (Noble) or 26.04, amd64. The released `.deb` is built on
  Ubuntu 24.04 and is used unchanged on 26.04. It needs glibc 2.38 or newer,
  so it does not install on Ubuntu 22.04; for 22.04, build the package from
  source (see [DOCKER_GUIDE.md](DOCKER_GUIDE.md#building-the-deb-image-ubuntu)).
- For the **AMD GPU** build:
  - ROCm 10.0 apt repository configured (see below)
  - Supported AMD GPU: **MI300X / MI325X** (gfx942) or **MI350X / MI355X** (gfx950)

---

## Install from the AMD Repository

Ubuntu 24.04 and 26.04 use the same repository URL and the same package. The
repository has one suite, `noble`, which is used on 26.04 as well.

The package depends on the ROCm runtime (`amdrocm-runtime10.0`), so the ROCm
apt repository is registered first; `apt` then pulls the ROCm packages in
automatically. See the
[ROCm installation guide](https://rocm.docs.amd.com/en/docs-10.0.0/install/rocm.html)
for driver setup and GPU access permissions.

### 1. Install prerequisites

```bash
sudo apt update
sudo apt install -y wget gpg
```

### 2. Add the ROCm repository

Register the ROCm stable repository and its signing key (the distro path,
e.g. `ubuntu2404`, is derived from `/etc/os-release`, so the same command
works on 24.04 and 26.04):

```bash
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
```

### 3. Add the AMD repository that serves minimap2

```bash
wget -qO- "https://repo.radeon.com/rocm/rocm.gpg.key" | \
    gpg --dearmor | sudo tee /etc/apt/keyrings/amd-repo.gpg > /dev/null
sudo tee /etc/apt/sources.list.d/amd-repo.sources << EOF
Types: deb
URIs: https://repo.radeon.com/minimap2/apt/2.31.0/
Suites: noble
Components: main
Architectures: amd64
Signed-By: /etc/apt/keyrings/amd-repo.gpg
EOF
```

### 4. Prefer the AMD package over Ubuntu's

Ubuntu has its own `minimap2` package (upstream minimap2 without GPU
acceleration: 2.26 on 24.04, 2.27 on 26.04). `apt` installs whichever version
is higher, so pin the AMD repository to always get the AMD package:

```bash
sudo tee /etc/apt/preferences.d/minimap2 << EOF
Package: minimap2
Pin: origin "repo.radeon.com"
Pin-Priority: 1001
EOF
```

### 5. Install minimap2

```bash
sudo apt update
apt-cache policy minimap2        # the candidate should come from the AMD repository
sudo apt install -y minimap2
```

`apt` pulls in the required ROCm packages (`amdrocm-runtime10.0`,
`amdrocm-llvm10.0`, `amdrocm-sysdeps10.0`, etc.). ROCm 10 installs under
`/opt/rocm/core-<major.minor>/`; the minimap2 binaries carry an RPATH to that
directory, so no `LD_LIBRARY_PATH` setup is needed.

To upgrade later:

```bash
sudo apt update && sudo apt install --only-upgrade minimap2
```

Then see [Verifying the Installation](#verifying-the-installation).

### Installing in a Docker Container

To only run minimap2 in a container, use the released image `rocm/minimap2:2.31`
(see the [Docker guide](DOCKER_GUIDE.md#released-image)). To install the
package into a container of your own, start from a ROCm Docker image (e.g.
`rocm/dev-ubuntu-24.04:10.0.0-full`), where the ROCm packages are already
installed:

```bash
docker run -it --rm --entrypoint bash \
  --device=/dev/kfd --device=/dev/dri \
  --group-add=44 --group-add=109 \
  rocm/dev-ubuntu-24.04:10.0.0-full
```

| Flag | Purpose |
|------|---------|
| `--device=/dev/kfd` | AMD GPU kernel fusion driver — required for GPU compute access |
| `--device=/dev/dri` | GPU render nodes — required for GPU device access |
| `--group-add=44` | Add the `video` group (GID 44) — grants permission to access `/dev/dri` |
| `--group-add=109` | Add the `render` group (GID 109) — grants permission to access `/dev/kfd` |

Inside the container, run steps 1, 3, 4 and 5 above without `sudo` (step 2 is
not needed, because the image already has the ROCm packages).

---

## Install a Package Built from Source

To build the `.deb` yourself, use the `deb-package-amd` preset (or
`deb-package` for a CPU-only build) described in
[Building a Debian Package](../BUILD_GUIDE.md#building-a-debian-package-deb),
or build it in Docker and copy it out (see
[Extracting Packages from Docker](DOCKER_GUIDE.md#extracting-packages-from-docker)).
Then install the file with `apt`.

**AMD GPU package.** It depends on `amdrocm-runtime<major.minor>` (e.g.
`amdrocm-runtime10.0`) of the ROCm release it was built against, so register
the ROCm repository first (steps 1 and 2 of
[Install from the AMD Repository](#install-from-the-amd-repository)):

```bash
sudo apt update
DEBIAN_FRONTEND=noninteractive sudo apt install -y ./minimap2-*-Linux.deb
```

**CPU-only package.** It has no ROCm dependency:

```bash
sudo apt install ./minimap2-*-Linux.deb
```

---

## Verifying the Installation

```bash
# Check the installed package
dpkg -s minimap2

# Verify the binary runs
minimap2 --version

# List installed files
dpkg -L minimap2

# View man pages (requires man-db)
man minimap2
man mm2_seed
man mm2_chain
man mm2_align
```

**Expected output:**

```
$ dpkg -s minimap2
Package: minimap2
Status: install ok installed
Priority: optional
Section: science
Installed-Size: 4746
Maintainer: AMD Corporation
Architecture: amd64
Version: 2.31.0
Depends: zlib1g (>= 1:1.2.11), amdrocm-runtime10.0, amdrocm-runtime10.0 (>= 10.0.0~pre4), libc6 (>= 2.38), libgcc-s1 (>= 3.0), libstdc++6 (>= 12), zlib1g (>= 1:1.1.4)
Description: A versatile pairwise aligner for genomic and spliced nucleotide sequences
 minimap2 is a fast sequence mapping and alignment program that can find overlaps
 between long noisy reads, or map long reads or their assemblies to a reference
 genome optionally with GPU acceleration.
Homepage: https://github.com/AMD-Ecosystem/minimap2
```

```
$ minimap2 --version
2.31.0
```

```
$ dpkg -L minimap2
/usr
/usr/bin
/usr/bin/minimap2
/usr/bin/mm2_align
/usr/bin/mm2_chain
/usr/bin/mm2_seed
/usr/include
/usr/include/minimap2
/usr/include/minimap2/minimap.h
/usr/lib
/usr/lib/x86_64-linux-gnu
/usr/lib/x86_64-linux-gnu/cmake
/usr/lib/x86_64-linux-gnu/cmake/minimap2
/usr/lib/x86_64-linux-gnu/cmake/minimap2/minimap2Config.cmake
/usr/lib/x86_64-linux-gnu/cmake/minimap2/minimap2ConfigVersion.cmake
/usr/lib/x86_64-linux-gnu/cmake/minimap2/minimap2Targets-release.cmake
/usr/lib/x86_64-linux-gnu/cmake/minimap2/minimap2Targets.cmake
/usr/lib/x86_64-linux-gnu/libminimap2.so
/usr/share
/usr/share/doc
/usr/share/doc/minimap2
/usr/share/doc/minimap2/LICENSE.txt
/usr/share/doc/minimap2/NEWS.md
/usr/share/doc/minimap2/USAGE.md
/usr/share/man
/usr/share/man/man1
/usr/share/man/man1/minimap2.1.gz
/usr/share/man/man1/mm2_align.1.gz
/usr/share/man/man1/mm2_chain.1.gz
/usr/share/man/man1/mm2_seed.1.gz
/usr/share/minimap2
/usr/share/minimap2/configs
/usr/share/minimap2/configs/gpu_config.json
```

> **Note:** Minimal Docker images (e.g. `ubuntu:24.04`) exclude man pages
> via dpkg filters and replace `/usr/bin/man` with a stub. To enable man pages:
> ```bash
> # Remove the dpkg exclusion rule for man pages
> sed -i '/path-exclude=\/usr\/share\/man/d' /etc/dpkg/dpkg.cfg.d/excludes
> # Remove the man-page stub diversion so man-db installs the real binary
> rm -f /usr/bin/man
> dpkg-divert --quiet --remove --rename /usr/bin/man
> # Install man-db and reinstall minimap2 so the pages are unpacked
> apt install -y man-db
> apt install --reinstall -y minimap2
> man minimap2
> ```

## Uninstalling

```bash
sudo dpkg -r minimap2
```

Or, to also remove dependencies that are no longer needed:

```bash
sudo apt remove minimap2
sudo apt autoremove
```

---

## Next Steps

Once minimap2 is installed, see the following guides:

- [USAGE.md](../USAGE.md) (installed as `/usr/share/doc/minimap2/USAGE.md`) — Full usage documentation covering presets, GPU acceleration, command-line options, output formats, workflows, and troubleshooting.
- `man minimap2` — Man page with a complete option reference.
- `man mm2_seed`, `man mm2_chain`, `man mm2_align` — Man pages for the CLI pipeline tools.
