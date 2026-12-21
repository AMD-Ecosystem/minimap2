# Minimap2
**ALERT:** `minimap2.com` is a [phishing site](https://github.com/lh3/minimap2/issues/1316). Please don't use anything from that website.

Minimap2 is a versatile sequence alignment program that aligns DNA or mRNA
sequences against a large reference database. Typical use cases include: (1)
mapping PacBio or Oxford Nanopore genomic reads to the human genome; (2)
finding overlaps between long reads with error rate up to ~15%; (3)
splice-aware alignment of PacBio Iso-Seq or Nanopore cDNA or Direct RNA reads
against a reference genome; (4) aligning Illumina single- or paired-end reads;
(5) assembly-to-assembly alignment; (6) full-genome alignment between two
closely related species with divergence below ~15%.

Minimap2 also supports **AMD GPU acceleration** for the chaining and alignment
stages via ROCm/HIP, delivering significant speedups on supported AMD GPUs.

For ~10kb noisy read sequences, minimap2 is tens of times faster than
mainstream long-read mappers such as BLASR, BWA-MEM, NGMLR and GMAP. It is more
accurate on simulated long reads and produces biologically meaningful alignment
ready for downstream analyses. For >100bp Illumina short reads, minimap2 is
three times as fast as BWA-MEM and Bowtie2, and as accurate on simulated data.
Detailed evaluations are available from the
[minimap2 paper](https://doi.org/10.1093/bioinformatics/bty191).

## Installation

minimap2 is released as a Docker image and as native packages:

| Artefact | Platform | Location | Guide |
|----------|----------|----------|-------|
| Docker image | Any Linux host with Docker | `rocm/minimap2:2.31` | [Docker guide](packaging/DOCKER_GUIDE.md#released-image) |
| `.deb` | Ubuntu 24.04 and 26.04 (one package, one repository) | `https://repo.radeon.com/minimap2/apt/2.31.0/` | [DEB guide](packaging/DEB_INSTALL_GUIDE.md#install-from-the-amd-repository) |
| `.rpm` | RHEL 9.8 | `https://repo.radeon.com/minimap2/el9/2.31.0/main/` | [RPM guide](packaging/RPM_INSTALL_GUIDE.md#install-from-the-amd-repository) |
| `.rpm` | SLES 15 | `https://repo.radeon.com/minimap2/zyp/2.31.0/main/` | [RPM guide](packaging/RPM_INSTALL_GUIDE.md#sles-15) |

GPU acceleration needs an AMD Instinct MI300X / MI325X (gfx942) or
MI350X / MI355X (gfx950) with the AMD GPU driver installed on the host.

### Docker image

The image contains minimap2 and the ROCm runtime; nothing else has to be
installed.

```sh
docker pull rocm/minimap2:2.31

# GPU-accelerated mapping; reads and writes the current directory
docker run --rm \
  --device=/dev/kfd --device=/dev/dri --group-add=44 --group-add=109 \
  -v "$PWD":/data \
  rocm/minimap2:2.31 \
  minimap2 -ax map-ont --gpu-chain --gpu-align /data/ref.fa /data/ont.fq.gz > aln.sam
```

### Native packages

Register the ROCm repository and the AMD repository that serves minimap2 (one
time, see the guide for your distribution), then install with the system
package manager. The ROCm runtime is pulled in as a dependency.

```sh
sudo apt install minimap2      # Ubuntu
sudo dnf install minimap2      # RHEL
sudo zypper install minimap2   # SLES
```

To build from source instead, see [BUILD_GUIDE.md](BUILD_GUIDE.md).

## Quick Start

```sh
# Check the installation
minimap2 --version

# Map Oxford Nanopore reads to a reference genome
minimap2 -ax map-ont ref.fa ont.fq.gz > aln.sam

# GPU-accelerated chaining and alignment
minimap2 -ax map-ont --gpu-chain --gpu-align ref.fa ont.fq.gz > aln.sam
```

With the Docker image, run the same commands through `docker run` as shown
under [Docker image](#docker-image).

See [USAGE.md](USAGE.md) for the complete usage guide — presets, command-line
options, output formats, GPU configuration, troubleshooting, and more.

## Documentation

### User Guides

| Document | Description |
|----------|-------------|
| [USAGE.md](USAGE.md) | Complete usage guide — presets, options, GPU acceleration, output formats, workflows, troubleshooting |
| [cookbook.md](cookbook.md) | Step-by-step recipes for common mapping tasks |
| [FAQ.md](FAQ.md) | Frequently asked questions |
| [NEWS.md](NEWS.md) | Release notes and changelog |

### Build & Installation

| Document | Description |
|----------|-------------|
| [packaging/DOCKER_GUIDE.md](packaging/DOCKER_GUIDE.md) | Using the released Docker image; building images from source |
| [packaging/APPTAINER_GUIDE.md](packaging/APPTAINER_GUIDE.md) | Running the released Docker image with Apptainer |
| [packaging/DEB_INSTALL_GUIDE.md](packaging/DEB_INSTALL_GUIDE.md) | Installing on Ubuntu from the AMD repository, or a `.deb` built from source |
| [packaging/RPM_INSTALL_GUIDE.md](packaging/RPM_INSTALL_GUIDE.md) | Installing on RHEL and SLES from the AMD repository, or an `.rpm` built from source |
| [BUILD_GUIDE.md](BUILD_GUIDE.md) | Building minimap2 from source (CPU, AMD GPU), packaging, installing |

### Developer Guides

| Document | Description |
|----------|-------------|
| [docs/ARCHITECTURE_GUIDE.md](docs/ARCHITECTURE_GUIDE.md) | Internal pipeline architecture — batching, worker threads, memory management |
| [docs/PROFILING_GUIDE.md](docs/PROFILING_GUIDE.md) | Performance profiling with VTune, Nsight, and rocprof |
| [docs/VERSIONING.md](docs/VERSIONING.md) | Versioning system — git tags, CMake integration, release workflow |
| [cli/README.md](cli/README.md) | Staged CLI tools (mm2_seed, mm2_chain, mm2_align) for debugging and analysis |
| [scripts/README.md](scripts/README.md) | Test data generation and comparison scripts |
| [tests/README.md](tests/README.md) | Unit test framework and test suites |

### Other

| Document | Description |
|----------|-------------|
| [misc/README.md](misc/README.md) | Companion utilities — paftools.js, mmphase.js |
| [code_of_conduct.md](code_of_conduct.md) | Contributor Code of Conduct |

## Citing minimap2

If you use minimap2 in your work, please cite:

> Li, H. (2018). Minimap2: pairwise alignment for nucleotide sequences.
> *Bioinformatics*, **34**:3094-3100. [doi:10.1093/bioinformatics/bty191](https://doi.org/10.1093/bioinformatics/bty191)

> Li, H. (2021). New strategies to improve minimap2 alignment accuracy.
> *Bioinformatics*, **37**:4572-4574. [doi:10.1093/bioinformatics/btab705](https://doi.org/10.1093/bioinformatics/btab705)

If you use the GPU acceleration features, please also cite:

> Dong, J., Liu, X., Sadasivan, H., Sitaraman, S., & Narayanasamy, S. (2024).
> mm2-gb: GPU Accelerated Minimap2 for Long Read DNA Mapping.
> *bioRxiv*. [doi:10.1101/2024.03.23.586366](https://doi.org/10.1101/2024.03.23.586366)

## License

See [LICENSE.txt](LICENSE.txt).
