#!/usr/bin/env bash
# Builds and tests the project on Linux (GCC, epoll backend) in a Docker
# container. A local stand-in for CI, which this project doesn't use.
#
# Usage: scripts/linux-test.sh [preset...]   (default: debug asan)
#
# Needs a running Docker daemon. The source tree is copied into the
# container (without build/), so nothing in the working copy is modified.
set -euo pipefail

cd "$(dirname "$0")/.."
presets=("$@")
if ((${#presets[@]} == 0)); then
    presets=(debug asan)
fi

image=cpp-http-server-linux
docker build --quiet --tag "$image" scripts/linux > /dev/null

# The container gets the presets as arguments and runs each workflow; the
# first failure stops it.
# COPYFILE_DISABLE and --no-mac-metadata keep macOS tar from adding
# extended attributes that GNU tar in the container warns about.
COPYFILE_DISABLE=1 tar --no-mac-metadata --no-xattrs --no-fflags --exclude=./build --exclude=./.git -cf - . |
    docker run --rm --interactive "$image" bash -c '
        set -euo pipefail
        tar -xf - -C /work
        echo "== $(uname -sm), $(g++ --version | head -1), $(cmake --version | head -1)"
        for preset in "$@"; do
            echo "== cmake --workflow --preset $preset"
            status=0
            cmake --workflow --preset "$preset" > /tmp/workflow.log 2>&1 || status=$?
            grep -E "error|warning:|tests passed|Failed|\*\*\*" /tmp/workflow.log || true
            if ((status != 0)); then
                echo "FAILED: $preset; the end of its output:"
                tail -40 /tmp/workflow.log
                exit 1
            fi
        done
        echo "== all presets passed"
    ' bash "${presets[@]}"
