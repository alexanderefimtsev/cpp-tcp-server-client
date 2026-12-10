
FROM mcr.microsoft.com/devcontainers/base:noble

# Основные инструменты разработки
RUN apt-get update && \
    apt-get install -y --no-install-recommends \
    build-essential \
    gdb \
    cmake \
    python3 \
    netcat-openbsd \
    strace \
    iproute2 \
    clang-format \
    ca-certificates \
    curl \
    libboost-dev \
    && rm -rf /var/lib/apt/lists/*

# Подключение официального репозитория LLVM 23
RUN mkdir -p /etc/apt/keyrings && \
    curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key \
    -o /etc/apt/keyrings/llvm.asc && \
    echo "deb [signed-by=/etc/apt/keyrings/llvm.asc] https://apt.llvm.org/noble/ llvm-toolchain-noble-23 main" \
    > /etc/apt/sources.list.d/llvm-23.list

# Установка clangd 23
RUN apt-get update && \
    apt-get install -y --no-install-recommends clangd-23 && \
    rm -rf /var/lib/apt/lists/*

RUN sudo apt update && sudo apt install -y clang-tidy  && \
    sudo apt install -y clang-format
