ARG BASE_IMAGE=rocm/dev-ubuntu-24.04:7.0.2-complete
FROM ${BASE_IMAGE}

# Install compilers & dependencies for minimap2
RUN apt-get update && \
    apt install -y software-properties-common lsb-release gnupg && \
    apt-key adv --fetch-keys https://apt.kitware.com/keys/kitware-archive-latest.asc && \
    add-apt-repository -y "deb https://apt.kitware.com/ubuntu/ $(lsb_release -cs) main"  && \
    apt-get update && \
    apt-get install -y --no-install-recommends \
    build-essential git gcc g++ cmake \
    ninja-build yasm python3-venv python3-pip pipx \
    openssh-client \
    zlib1g-dev \
    clang llvm libclang-rt-dev\
    gcovr \
    && rm -rf /var/lib/apt/lists/*

# Install Python tools for coverage (gcovr, lcov_cobertura)
RUN pipx install gcovr && \
    pipx install lcov_cobertura && \
    pipx ensurepath

COPY certs/* /usr/local/share/ca-certificates/
RUN update-ca-certificates

# Install Intel VTune Profiler (offline installer)
RUN cd /tmp && \
    curl -L -o intel-vtune.sh \
      https://registrationcenter-download.intel.com/akdlm/IRC_NAS/8ab935f9-98cd-46b2-8e3f-df29ef73af84/intel-vtune-2025.8.1.8_offline.sh && \
    sh ./intel-vtune.sh -a --silent --eula accept && \
    rm -f intel-vtune.sh

# Add VTune and ROCm to PATH
ENV PATH="/opt/rocm/bin:/opt/intel/oneapi/vtune/latest/bin64:${PATH}"

ARG USER_UID=1001
ARG USER_GID=1001
ARG USERNAME=user
ARG RENDER_GID=109
ARG VIDEO_GID=44

# Set HOME and configure shell
ENV HOME=/home/$USERNAME
WORKDIR ${HOME}

# # Create user with matching UID/GID and prepare venv directory
RUN apt-get update && \
    apt-get install -y sudo && \
    groupadd --gid ${USER_GID} ${USERNAME} || true && \
    groupmod -g ${RENDER_GID} render || true && \
    groupmod -g ${VIDEO_GID} video || true && \
    useradd --uid ${USER_UID} --gid ${USER_GID} -m ${USERNAME} -s /bin/bash && \
    usermod -aG ${VIDEO_GID},${RENDER_GID} ${USERNAME} && \
    echo ${USERNAME} ALL=\(root\) NOPASSWD:ALL > /etc/sudoers.d/${USERNAME} && \
    chmod 0440 /etc/sudoers.d/${USERNAME} && \
    chown -R ${USER_UID}:${USER_GID} ${HOME}

USER ${USERNAME}