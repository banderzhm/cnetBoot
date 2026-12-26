# Multi-stage production Dockerfile for cnetBoot (Clang 23 + libc++ + mold + slim 10 MB binary).
FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl wget gnupg lsb-release software-properties-common \
    git ninja-build mold pkg-config python3 liburing-dev \
    && wget -q https://apt.llvm.org/llvm.sh -O /tmp/llvm.sh \
    && chmod +x /tmp/llvm.sh \
    && /tmp/llvm.sh 23 \
    && apt-get install -y --no-install-recommends \
       clang-tools-23 lld-23 libc++-23-dev libc++abi-23-dev \
    && wget -q https://github.com/Kitware/CMake/releases/download/v4.1.2/cmake-4.1.2-linux-x86_64.sh \
       -O /tmp/cmake.sh \
    && chmod +x /tmp/cmake.sh \
    && /tmp/cmake.sh --skip-license --prefix=/usr/local \
    && rm -rf /tmp/llvm.sh /tmp/cmake.sh /var/lib/apt/lists/*

ENV PATH="/usr/lib/llvm-23/bin:/usr/local/bin:/usr/bin:/bin"

WORKDIR /src
COPY . .

RUN ./script/wsl_clang_3rdparty_build.sh \
    && ./script/wsl_clang_build.sh \
    && CNETBOOT_JWT_SECRET="build-time-doctor-check-secret-0123456789" \
       CNETBOOT_DATABASE_PASSWORD="build-time-doctor-check-password" \
       /src/backend/build-clang/cnetboot_server doctor --config /src/backend/build-clang/application.yaml

FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl libc++1 libc++abi1 liburing2 \
    && rm -rf /var/lib/apt/lists/* \
    && useradd --system --uid 10001 --create-home --shell /usr/sbin/nologin cnetboot

WORKDIR /app
COPY --from=builder --chown=cnetboot:cnetboot /src/backend/build-clang/cnetboot_server /app/cnetboot_server
COPY --from=builder --chown=cnetboot:cnetboot /src/backend/build-clang/application.yaml /app/application.yaml
COPY --from=builder --chown=cnetboot:cnetboot /src/backend/build-clang/mapper /app/mapper
COPY --from=builder --chown=cnetboot:cnetboot /src/backend/build-clang/migrations /app/migrations
RUN mkdir -p /app/data/storage /app/crash && chown -R cnetboot:cnetboot /app

USER cnetboot
EXPOSE 8080 8081

HEALTHCHECK --interval=15s --timeout=3s --start-period=20s --retries=3 \
    CMD curl -fsS http://127.0.0.1:8080/health/ready || exit 1

ENTRYPOINT ["/app/cnetboot_server"]
CMD ["serve", "--config", "/app/application.yaml"]
