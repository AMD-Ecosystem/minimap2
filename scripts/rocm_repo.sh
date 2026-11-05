#!/bin/sh
# Register the ROCm package repository for ROCM_VERSION and name its packages.
#
#   rocm_repo.sh setup        add the repository (and key) for this distro
#   rocm_repo.sh sdk-package  print the package that provides the HIP SDK
#
# ROCM_VERSION      X.Y or X.Y.Z. ROCm 10+ uses the amdrocm-*<X.Y> packages;
#                   older releases use amdgpu-install.
# ROCM_REPO_URL     ROCm 10+ repository root: stable.repo.amd.com for this
#                   distro, or a nightly
#                   https://nightly.repo.amd.com/rocm/core/packages/deb/<id>
#                   (RPM: .../rpm/<id>/x86_64)
# ROCM_REPO_TRUSTED true for an unsigned repository (nightlies)
set -eu

: "${ROCM_VERSION:?ROCM_VERSION is required}"
ROCM_REPO_TRUSTED="${ROCM_REPO_TRUSTED:-false}"
STABLE="https://stable.repo.amd.com/rocm/core/packages"
GPG_URL="https://stable.repo.amd.com/rocm/gpg/packages.gpg"

. /etc/os-release
MAJOR=$(echo "${ROCM_VERSION}" | cut -d. -f1)
MINOR=$(echo "${ROCM_VERSION}" | cut -d. -f2)
PATCH=$(echo "${ROCM_VERSION}" | cut -s -d. -f3)
PATCH=${PATCH:-0}
MM="${MAJOR}.${MINOR}"
case "${ID}" in
    ubuntu|debian) PKG=deb; distro="${ID}$(echo "${VERSION_ID}" | tr -d .)" ;;
    sles|opensuse*) PKG=zypper; distro="sles${VERSION_ID%%.*}" ;;
    *) PKG=dnf; distro="rhel${VERSION_ID%%.*}" ;;
esac
if [ "${PKG}" = deb ]; then default_url="${STABLE}/${distro}/"; else default_url="${STABLE}/${distro}/x86_64"; fi
ROCM_REPO_URL="${ROCM_REPO_URL:-${default_url}}"

if [ "${MAJOR}" -ge 10 ]; then
    case "${1:-}" in
        sdk-package)
            [ "${PKG}" = deb ] && echo "amdrocm-runtime-dev${MM}" || echo "amdrocm-runtime-devel${MM}"
            exit 0 ;;
        setup) ;;
        *) echo "usage: $0 setup|sdk-package" >&2; exit 2 ;;
    esac
    case "${ROCM_REPO_URL}" in
        "${STABLE}"/*) [ "${ROCM_REPO_URL%/}" = "${default_url%/}" ] || {
            echo "ROCM_REPO_URL=${ROCM_REPO_URL} is not the stable repo for ${distro} (${default_url})" >&2; exit 1; } ;;
    esac
    case "${PKG}" in
        deb)
            if [ "${ROCM_REPO_TRUSTED}" = true ]; then
                sign="Trusted: yes"
            else
                mkdir -p --mode=0755 /etc/apt/keyrings
                wget -qO- "${GPG_URL}" | gpg --dearmor --yes -o /etc/apt/keyrings/amdrocm.gpg
                sign="Signed-By: /etc/apt/keyrings/amdrocm.gpg"
            fi
            printf '%s\n' 'Types: deb' "URIs: ${ROCM_REPO_URL}" 'Suites: stable' 'Components: main' \
                'Architectures: amd64' "${sign}" > /etc/apt/sources.list.d/amdrocm.sources ;;
        dnf|zypper)
            if [ "${ROCM_REPO_TRUSTED}" = true ]; then check="gpgcheck=0"; else check="gpgcheck=1
gpgkey=${GPG_URL}"; rpm --import "${GPG_URL}"; fi
            dir=/etc/yum.repos.d; [ "${PKG}" = zypper ] && dir=/etc/zypp/repos.d
            printf '%s\n' '[amdrocm]' 'name=ROCm' "baseurl=${ROCM_REPO_URL}" 'enabled=1' "${check}" > "${dir}/amdrocm.repo" ;;
    esac
    exit 0
fi

case "${1:-}" in
    sdk-package) echo rocm-hip-sdk; exit 0 ;;
    setup) ;;
    *) echo "usage: $0 setup|sdk-package" >&2; exit 2 ;;
esac
VERNUM=$((MAJOR * 10000 + MINOR * 100 + PATCH))
if [ "${PATCH}" = 0 ]; then SHORT="${MM}"; else SHORT="${MM}.${PATCH}"; fi
base="https://repo.radeon.com/amdgpu-install/${SHORT}"
case "${PKG}" in
    deb)
        wget -qO /tmp/amdgpu-install.deb "${base}/ubuntu/${VERSION_CODENAME}/amdgpu-install_${SHORT}.${VERNUM}-1_all.deb"
        apt-get install -y /tmp/amdgpu-install.deb
        rm -f /tmp/amdgpu-install.deb ;;
    dnf)
        # amdgpu-install's repo files use $amdgpudistro; UBI's minor release
        # rarely matches what AMD hosts, so pin the published one.
        case "${VERSION_ID%%.*}" in
            8)  path=rhel/8;   el=el8;  rel=8 ;;
            9)  path=rhel/9.7; el=el9;  rel=9.7 ;;
            10) path=rhel/10;  el=el10; rel=10 ;;
            *)  echo "unsupported RHEL ${VERSION_ID}" >&2; exit 1 ;;
        esac
        rpm -ivh --nodeps "${base}/${path}/amdgpu-install-${SHORT}.${VERNUM}-1.${el}.noarch.rpm"
        echo "${rel}" > /etc/dnf/vars/amdgpudistro ;;
    zypper)
        zypper --non-interactive --no-gpg-checks install \
            "${base}/sle/${VERSION_ID}/amdgpu-install-${SHORT}.${VERNUM}-1.noarch.rpm" ;;
esac
