# Docker Guide

This guide covers building and using minimap2 Docker images for testing
DEB, RPM, and SLES RPM packages.

## Overview

Packaging files are located in the `packaging/` directory:

| File | Build OS | Package | Test OS |
|------|----------|---------|---------|
| `Dockerfile.deb` | Ubuntu (jammy/noble) | `.deb` | Ubuntu |
| `Dockerfile.rpm` | RHEL UBI (8/9/10) | `.rpm` | RHEL UBI |
| `Dockerfile.sles` | SLES-compatible SUSE BCI 15.x | `.rpm` (SLES) | SLES-compatible SUSE BCI 15.x |
| `minimap2.def` | — | Apptainer SIF | — |

Each Dockerfile uses a **multi-stage build**:

1. **builder** — Installs ROCm + build tools, compiles minimap2, generates the package
2. **test** — Installs only the package on a clean distro image and runs smoke tests

The test image contains:

- `minimap2` — main aligner
- `mm2_seed`, `mm2_chain`, `mm2_align` — staged mapping CLI tools
- `libminimap2.so` — shared library
- Man pages, documentation, GPU config
- ROCm HIP runtime libraries for GPU acceleration

## Prerequisites

- Docker 19.03+ (with BuildKit recommended)
- For runtime GPU access: AMD GPU visible to Docker

## Building the DEB Image (Ubuntu)

```bash
# Ubuntu 24.04 (Noble) — default
docker build -f packaging/Dockerfile.deb \
  --build-arg UBUNTU_CODENAME=noble \
  --build-arg ROCM_VERSION=7.2.1 \
  -t minimap2-deb-test .

# Ubuntu 22.04 (Jammy)
docker build -f packaging/Dockerfile.deb \
  --build-arg UBUNTU_CODENAME=jammy \
  --build-arg ROCM_VERSION=7.2.1 \
  -t minimap2-deb-test-jammy .
```

### DEB build arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `UBUNTU_CODENAME` | `noble` | Ubuntu release codename (`jammy` or `noble`) |
| `ROCM_VERSION` | `7.2.1` | ROCm version |

## Building the RPM Image (RHEL/UBI)

```bash
# RHEL UBI 9 — default
docker build -f packaging/Dockerfile.rpm \
  --build-arg RHEL_VERSION=9 \
  --build-arg ROCM_VERSION=7.2.1 \
  -t minimap2-rpm-test .

# RHEL UBI 8
docker build -f packaging/Dockerfile.rpm \
  --build-arg RHEL_VERSION=8 \
  --build-arg ROCM_VERSION=7.2.1 \
  -t minimap2-rpm-test-el8 .

# RHEL UBI 10
docker build -f packaging/Dockerfile.rpm \
  --build-arg RHEL_VERSION=10 \
  --build-arg ROCM_VERSION=7.2.1 \
  -t minimap2-rpm-test-el10 .
```

### RPM build arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `RHEL_VERSION` | `9` | RHEL major version (`8`, `9`, or `10`) |
| `ROCM_VERSION` | `7.2.1` | ROCm version |

## Building the SLES RPM Image (SLES 15 / SUSE BCI)

```bash
# SLES-compatible 15.7 — default
docker build -f packaging/Dockerfile.sles \
  --build-arg SLES_VERSION=15.7 \
  --build-arg ROCM_VERSION=7.2.1 \
  -t minimap2-sles-test .
```

### SLES build arguments

| Argument | Default | Description |
|----------|---------|-------------|
| `SLES_VERSION` | `15.7` | SLES-compatible SUSE 15.x base version |
| `ROCM_VERSION` | `7.2.1` | ROCm version (must have SLE packages at `repo.radeon.com`) |

## Running the Image

### GPU mode

Requires `--device` flags for GPU access:

```bash
docker run --rm -it \
  --device=/dev/kfd \
  --device=/dev/dri \
  --group-add=44 \
  --group-add=109 \
  -v /path/to/data:/data \
  minimap2-deb-test \
  minimap2 -ax map-ont \
    --gpu-chain --gpu-cfg /usr/share/minimap2/configs/gpu_config.json --gpu-align \
    /data/ref.fa /data/reads.fq > /data/aln.sam
```

### CPU-only mode (no GPU flags)

```bash
docker run --rm \
  -v /path/to/data:/data \
  minimap2-deb-test \
  minimap2 -ax map-ont /data/ref.fa /data/reads.fq > /data/aln.sam
```

### Interactive shell

```bash
docker run --rm -it \
  --device=/dev/kfd \
  --device=/dev/dri \
  --group-add=44 \
  --group-add=109 \
  -v /path/to/data:/data \
  minimap2-deb-test \
  bash
```

### Using staged CLI tools

```bash
# Seeding
docker run --rm -v /path/to/data:/data minimap2-deb-test \
  mm2_seed -x map-ont /data/ref.fa /data/reads.fq -o /data/seeds.json

# Chaining
docker run --rm --device=/dev/kfd --device=/dev/dri --group-add=44 --group-add=109 \
  -v /path/to/data:/data minimap2-deb-test \
  mm2_chain -x map-ont /data/ref.fa -s /data/seeds.json -o /data/chains.json

# Alignment
docker run --rm -v /path/to/data:/data minimap2-deb-test \
  mm2_align -x map-ont /data/ref.fa /data/reads.fq -c /data/chains.json -o /data/aln.sam
```

## Verifying the Image

```bash
# Check version
docker run --rm minimap2-deb-test minimap2 --version

# Verify GPU access
docker run --rm --device=/dev/kfd --device=/dev/dri \
  --group-add=44 --group-add=109 \
  minimap2-deb-test rocminfo | head -10

# List installed binaries
docker run --rm minimap2-deb-test which minimap2 mm2_seed mm2_chain mm2_align
```

## Extracting Packages from Docker

The build images contain the generated `.deb` / `.rpm` files in the builder
stage. To copy them to the host without rebuilding:

```bash
# Build the builder stage only, tagged for extraction
docker build -f packaging/Dockerfile.deb --target builder -t minimap2-deb-builder .
docker build -f packaging/Dockerfile.rpm --target builder -t minimap2-rpm-builder .
docker build -f packaging/Dockerfile.sles --target builder -t minimap2-sles-builder .

# Create a temporary container and copy packages out
docker create --name tmp-pkg minimap2-deb-builder
docker cp tmp-pkg:/build/packages/ ./packages/
docker rm tmp-pkg
```

Replace `minimap2-deb-builder` with `minimap2-rpm-builder` or
`minimap2-sles-builder` as needed. The packages are at
`/build/packages/` inside the builder stage.

If the full test image is already built, you can also extract from it:

```bash
docker create --name tmp-pkg minimap2-rpm-test
docker cp tmp-pkg:/tmp/ ./packages/    # .rpm is briefly in /tmp during test stage
docker rm tmp-pkg
```

> **Note:** The test stage deletes the `.rpm`/`.deb` after install, so
> extracting from the **builder** stage is the reliable method.

## Docker run flags reference

| Flag | Purpose |
|------|---------|
| `--device=/dev/kfd` | AMD GPU kernel driver access |
| `--device=/dev/dri` | GPU render node access |
| `--group-add=44` | Add `video` group (GID 44) |
| `--group-add=109` | Add `render` group (GID 109) |
| `-v /host/path:/container/path` | Bind-mount data directory |
| `--ipc=host` | Shared memory (recommended for large datasets) |

---

## Apptainer / Singularity

The minimap2 Docker image can be converted to an Apptainer (formerly Singularity) SIF container for use on HPC clusters and environments where Docker is unavailable.

### Prerequisites

- A built Docker image (`minimap2-deb-test:latest`) — see [Building the DEB Image](#building-the-deb-image-ubuntu)
- [Apptainer](https://apptainer.org/) installed on the host, **or** use the [`kaczmarj/apptainer`](https://github.com/kaczmarj/apptainer-in-docker) Docker image to build without a native install

### Building the SIF

#### With native Apptainer

```bash
apptainer build minimap2.sif packaging/minimap2.def
```

#### Without native Apptainer (via Docker)

```bash
docker run --rm --privileged \
  -v /var/run/docker.sock:/var/run/docker.sock \
  -v "$PWD":/work \
  kaczmarj/apptainer:latest \
  build /work/minimap2.sif /work/packaging/minimap2.def
```

### Running the SIF

#### GPU mode

```bash
apptainer run --rocm \
  --bind /path/to/data:/data \
  minimap2.sif \
  minimap2 -ax map-ont \
    --gpu-chain --gpu-cfg /usr/share/minimap2/configs/gpu_config.json --gpu-align \
    /data/ref.fa /data/reads.fq > /data/aln.sam
```

#### CPU-only mode

```bash
apptainer run \
  --bind /path/to/data:/data \
  minimap2.sif \
  minimap2 -ax map-ont /data/ref.fa /data/reads.fq > /data/aln.sam
```

#### Interactive shell

```bash
apptainer shell --rocm --bind /path/to/data:/data minimap2.sif
```

#### Using staged CLI tools

```bash
apptainer exec --bind /path/to/data:/data minimap2.sif \
  mm2_seed -x map-ont /data/ref.fa /data/reads.fq -o /data/seeds.json

apptainer exec --rocm --bind /path/to/data:/data minimap2.sif \
  mm2_chain -x map-ont /data/ref.fa -s /data/seeds.json -o /data/chains.json

apptainer exec --bind /path/to/data:/data minimap2.sif \
  mm2_align -x map-ont /data/ref.fa /data/reads.fq -c /data/chains.json -o /data/aln.sam
```

### Verifying the SIF

```bash
apptainer exec minimap2.sif minimap2 --version
apptainer exec minimap2.sif which minimap2 mm2_seed mm2_chain mm2_align
```

### Apptainer flags reference

| Flag | Purpose |
|------|---------|
| `--rocm` | Expose AMD GPU devices inside the container |
| `--bind /host/path:/container/path` | Bind-mount a directory (Apptainer does not auto-bind arbitrary paths) |
