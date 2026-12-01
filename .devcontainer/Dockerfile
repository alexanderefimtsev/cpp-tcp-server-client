FROM mcr.microsoft.com/devcontainers/base:noble

RUN apt-get update && apt-get install -y \
    build-essential \
    gdb \
    cmake \
    python3 \
    netcat-openbsd \
    strace \
    iproute2 \
    clang-format \
    && rm -rf /var/lib/apt/lists/* \
    && apt-get update && \
    apt-get install -y --no-install-recommends clangd && \
    rm -rf /var/lib/apt/lists/*