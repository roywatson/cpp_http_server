# A Linux build environment for checking the epoll backend locally.
# Used by scripts/linux-test.sh; see there.
FROM ubuntu:24.04

RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates cmake g++ git ninja-build libssl-dev zlib1g-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /work
