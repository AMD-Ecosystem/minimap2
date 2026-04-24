#!/bin/bash
set -e

# Create .bashrc that sources /host_home/.bashrc
echo '[ -f /host_home/.bashrc ] && . /host_home/.bashrc' > ~/.bashrc

# Sync the container user's UID/GID with the host so that bind-mounted files
# (host $HOME, ~/.ssh, /scratch/users/$USER, ...) keep matching ownership.
USERNAME=$(id -un)
CURRENT_UID=$(id -u)
CURRENT_GID=$(id -g)

if [ -z "${USER_UID}" ] || [ -z "${USER_GID}" ]; then
    echo "USER_UID / USER_GID not set (expected via .devcontainer/devcontainer.env) - skipping ownership sync"
elif [ "${USER_UID}" = "${CURRENT_UID}" ] && [ "${USER_GID}" = "${CURRENT_GID}" ]; then
    echo "UID/GID already in sync (${CURRENT_UID}:${CURRENT_GID}) - skipping"
else
    echo "Updating ${USERNAME} ownership: ${CURRENT_UID}:${CURRENT_GID} -> ${USER_UID}:${USER_GID}"

    # usermod / groupmod refuse to run while the user has active processes
    # (this very shell), so edit /etc/passwd and /etc/group directly.
    sudo sed -i -E "s|^(${USERNAME}:x):${CURRENT_UID}:${CURRENT_GID}:|\1:${USER_UID}:${USER_GID}:|" /etc/passwd
    sudo sed -i -E "s|^(${USERNAME}:x):${CURRENT_GID}:|\1:${USER_GID}:|" /etc/group

    # Reassign files still owned by the old UID/GID on the container's own
    # filesystem only (-xdev skips bind mounts, whose ownership is the host's).
    sudo find /home/${USERNAME} -xdev \
        \( -uid ${CURRENT_UID} -o -gid ${CURRENT_GID} \) \
        -exec chown -h ${USER_UID}:${USER_GID} {} +

    sudo chown ${USER_UID}:${USER_GID} ~/.bashrc
fi
