ARG BASE_IMAGE=rocm/dev-ubuntu-24.04:10.0.0-full
FROM ${BASE_IMAGE}

# Run apt non-interactively during build (prevents tzdata and friends from
# blocking on a console prompt). Scoped as ARG so it does not persist into the
# final image's runtime environment.
ARG DEBIAN_FRONTEND=noninteractive

# Install compilers & dependencies for minimap2.
# Extra apt repos: Kitware (recent CMake) and apt.llvm.org for llvm-22. ROCm 7
# base images ship AMD clang 22 (used by the coverage-clang build) but no
# llvm-cov/llvm-profdata, and Ubuntu's stock llvm is v18 which cannot read the
# v22 raw profile format. llvm-22 provides matching llvm-cov-22/llvm-profdata-22
# (picked up automatically by scripts/coverage.sh; ROCm 10 bundles its own
# llvm-cov/llvm-profdata, which coverage.sh prefers). clang-tidy-22 (also from
# llvm-22) is version-matched to the ROCm AMD clang, so it can parse HIP device
# (.cu) translation units for the -DMM_ENABLE_CLANG_TIDY build (the stock
# clang-tidy v14 cannot reliably parse the gfx942 HIP TUs). clang-tools-22
# provides the version-matched scan-build/analyze-build driver for the Clang
# static analyzer (scripts/run_static_analysis.sh --tool scan-build).
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
        software-properties-common lsb-release gnupg wget ca-certificates && \
    wget -O- https://apt.kitware.com/keys/kitware-archive-latest.asc | \
        gpg --dearmor | tee /usr/share/keyrings/kitware-archive-keyring.gpg > /dev/null && \
    echo "deb [signed-by=/usr/share/keyrings/kitware-archive-keyring.gpg] https://apt.kitware.com/ubuntu/ $(lsb_release -cs) main" \
        > /etc/apt/sources.list.d/kitware.list && \
    wget -O- https://apt.llvm.org/llvm-snapshot.gpg.key | \
        gpg --dearmor | tee /usr/share/keyrings/llvm-archive-keyring.gpg > /dev/null && \
    echo "deb [signed-by=/usr/share/keyrings/llvm-archive-keyring.gpg] https://apt.llvm.org/$(lsb_release -cs)/ llvm-toolchain-$(lsb_release -cs)-22 main" \
        > /etc/apt/sources.list.d/llvm-22.list && \
    apt-get update && \
    apt-get install -y --no-install-recommends \
        build-essential git gcc g++ cmake \
        ninja-build yasm python3-venv python3-pip pipx \
        openssh-client sudo \
        zlib1g-dev \
        clang llvm clang-format clang-tidy clang-tools \
        llvm-22 clang-tidy-22 clang-tools-22 \
        cppcheck \
        gcovr samtools && \
    for pkg in libclang-rt-dev libclang-rt-22-dev; do \
        if apt-cache show "$pkg" > /dev/null 2>&1; then \
            apt-get install -y --no-install-recommends "$pkg"; \
        fi; \
    done && \
    rm -rf /var/lib/apt/lists/*

# include-what-you-use (header-hygiene analyzer). IWYU is tightly coupled to the
# exact Clang it links against, so the distro package (built against an older
# clang) would misparse the clang-22-compiled TUs. Build the clang_22 branch
# against the matching llvm-22. The binary links libLLVM.so.22.1 /
# libclang-cpp.so.22.1 at runtime, so keep those runtime libs (installed first,
# marked manual) and purge only the heavy -dev packages after the build to keep
# the image lean. Used by scripts/run_static_analysis.sh --tool iwyu.
#
# This is a heavy from-source build (pulls ~1 GB of llvm-22 -dev packages and
# compiles IWYU), so it is OPT-IN: enable with `--build-arg INSTALL_IWYU=true`.
# Off by default to keep the normal image build fast.
ARG INSTALL_IWYU=false
RUN if [ "${INSTALL_IWYU}" = "true" ]; then \
    apt-get update && \
    apt-get install -y --no-install-recommends libllvm22 libclang-cpp22 && \
    apt-get install -y --no-install-recommends \
        llvm-22-dev libclang-22-dev libclang-cpp22-dev && \
    git clone --depth 1 --branch clang_22 \
        https://github.com/include-what-you-use/include-what-you-use.git /tmp/iwyu && \
    cmake -S /tmp/iwyu -B /tmp/iwyu/build -G Ninja \
        -DCMAKE_PREFIX_PATH=/usr/lib/llvm-22 \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/usr/local && \
    cmake --build /tmp/iwyu/build --target install -j"$(nproc)" && \
    apt-get purge -y llvm-22-dev libclang-22-dev libclang-cpp22-dev && \
    apt-get autoremove -y && \
    rm -rf /tmp/iwyu /var/lib/apt/lists/*; \
    fi

# Install k8 JavaScript shell (required for paftools.js and mmphase.js)
RUN curl -L https://github.com/attractivechaos/k8/releases/download/v1.2/k8-1.2.tar.bz2 | tar -jxf - \
    && cp k8-1.2/k8-x86_64-Linux /usr/local/bin/k8 \
    && chmod +x /usr/local/bin/k8 \
    && rm -rf k8-1.2

# Install Python tools for coverage (gcovr, lcov_cobertura) system-wide so
# they land on PATH for every user (default pipx locations go into the
# invoking user's $HOME, which would hide them from the dev user).
ENV PIPX_HOME=/opt/pipx \
    PIPX_BIN_DIR=/usr/local/bin
RUN pipx install gcovr && \
    pipx install lcov_cobertura

# Create a shared Python virtualenv with the project dev/test dependencies
# (cython, pytest, pytest-cov, coverage, build tooling) plus the helper-script
# dependencies (numpy, matplotlib, requests, tqdm, zstandard, flatbuffers).
# Living at /opt/venv it survives the workspace bind-mount (a workspace-local
# .venv would be shadowed at runtime) and its console scripts (cython, pytest)
# have correct shebangs. Putting /opt/venv/bin on PATH lets CMake find cython
# and scripts/coverage.sh + the scripts/ tooling find python/pytest without any
# per-user setup.
COPY requirements-dev.txt /tmp/requirements-dev.txt
COPY scripts/requirements.txt /tmp/scripts-requirements.txt
RUN python3 -m venv /opt/venv && \
    /opt/venv/bin/pip install --no-cache-dir --upgrade pip && \
    /opt/venv/bin/pip install --no-cache-dir \
        -r /tmp/requirements-dev.txt \
        -r /tmp/scripts-requirements.txt && \
    rm -f /tmp/requirements-dev.txt /tmp/scripts-requirements.txt
ENV PATH="/opt/venv/bin:${PATH}"

COPY certs/* /usr/local/share/ca-certificates/
RUN update-ca-certificates

# Add ROCm to PATH
ENV PATH="/opt/rocm/bin:${PATH}"

# Optional: install the ROCm device-AddressSanitizer runtime.
#
# Full device (amdgcn) ASAN needs the instrumented ROCm runtime libraries
# (libamdhip64 / libhsa-runtime64 / libamd_comgr plus the device report hostcall
# handler):
#   * ROCm 10+ -> amdrocm-runtime-asan<X.Y> from the packages-asan repo, installed
#                 as /opt/rocm/core-asan-<X.Y> (any supported distro; large:
#                 ~5 GB download, ~31 GB installed)
#   * ROCm 7   -> rocm-asan into /opt/rocm/lib/asan, published for Ubuntu 22.04
#                 only; other releases print a notice and skip (host-only ASAN via
#                 -DENABLE_ASAN=ON still works regardless of OS)
#
# Enable with:  --build-arg INSTALL_ROCM_ASAN=true
ARG INSTALL_ROCM_ASAN=false
RUN if [ "${INSTALL_ROCM_ASAN}" = "true" ]; then \
        . /etc/os-release; \
        ROCM_CORE=$(ls -d /opt/rocm/core-[0-9]* 2>/dev/null | sort -V | tail -1); \
        echo "INSTALL_ROCM_ASAN=true; detected Ubuntu ${VERSION_ID}, ROCm core '${ROCM_CORE}'"; \
        if [ -n "${ROCM_CORE}" ]; then \
            ROCM_MM=${ROCM_CORE##*/core-}; \
            echo "Installing ROCm ${ROCM_MM} device-ASAN runtime (amdrocm-runtime-asan${ROCM_MM})..."; \
            printf '%s\n' \
                'Types: deb' \
                "URIs: https://stable.repo.amd.com/rocm/core/packages-asan/${ID}$(echo ${VERSION_ID} | tr -d .)/" \
                'Suites: stable' \
                'Components: main' \
                'Architectures: amd64' \
                'Signed-By: /etc/apt/keyrings/amdrocm.gpg' \
                > /etc/apt/sources.list.d/amdrocm-stable-asan.sources && \
            mkdir -p --mode=0755 /etc/apt/keyrings && \
            wget -qO- https://stable.repo.amd.com/rocm/gpg/packages.gpg | \
                gpg --dearmor -o /etc/apt/keyrings/amdrocm.gpg --yes && \
            apt-get update && \
            apt-get install -y --no-install-recommends "amdrocm-runtime-asan${ROCM_MM}" && \
            rm -rf /var/lib/apt/lists/*; \
        elif [ "${VERSION_ID}" = "22.04" ]; then \
            echo "Installing ROCm device-ASAN runtime (rocm-asan)..."; \
            apt-get update && \
            apt-get install -y --no-install-recommends rocm-asan && \
            rm -rf /var/lib/apt/lists/*; \
        else \
            echo "WARNING: ROCm 7 rocm-asan (device ASAN runtime) is published for Ubuntu 22.04 only;"; \
            echo "         Ubuntu ${VERSION_ID} has no device-ASAN build. Skipping rocm-asan install."; \
            echo "         Host-only ASAN still works on any OS via 'cmake --preset asan' / -DENABLE_ASAN=ON."; \
        fi; \
    fi

ARG USER_UID=1001
ARG USER_GID=1001
ARG USERNAME=user
ARG RENDER_GID=109
ARG VIDEO_GID=44

# Set HOME and configure shell
ENV HOME=/home/$USERNAME
WORKDIR ${HOME}

# Create user with matching UID/GID (sudo comes from the main apt layer)
RUN groupadd --gid ${USER_GID} ${USERNAME} || true && \
    groupmod -g ${RENDER_GID} render || true && \
    groupmod -g ${VIDEO_GID} video || true && \
    useradd --no-log-init --uid ${USER_UID} --gid ${USER_GID} -m ${USERNAME} -s /bin/bash && \
    usermod -aG ${VIDEO_GID},${RENDER_GID} ${USERNAME} && \
    echo "${USERNAME} ALL=(root) NOPASSWD:ALL" > /etc/sudoers.d/${USERNAME} && \
    chmod 0440 /etc/sudoers.d/${USERNAME} && \
    passwd -d ${USERNAME} && \
    chown -R ${USER_UID}:${USER_GID} ${HOME} && \
    chown -R ${USER_UID}:${USER_GID} /opt/venv

USER ${USERNAME}