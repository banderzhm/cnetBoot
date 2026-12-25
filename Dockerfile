# Multi-stage production Dockerfile for cnetBoot (C++23 Clang + libc++ + mold).
FROM ubuntu:24.04 AS builder

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates curl git cmake ninja-build mold pkg-config python3 \
    clang libc++-dev libc++abi-dev liburing-dev \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /src
COPY . .

RUN ./script/wsl_clang_3rdparty_build.sh \
    && ./script/wsl_clang_build.sh

FROM ubuntu:24.04 AS runtime

ENV DEBIAN_FRONTEND=noninteractive
RUN apt-get update && apt-get install -y --no-install-recommends \
    ca-certificates libc++1 libc++abi1 liburing2 \
    && rm -rf /var/lib/apt/lists/*

WORKDIR /app
COPY --from=builder /src/backend/build-clang/cnetboot_server /app/cnetboot_server
COPY --from=builder /src/backend/build-clang/application.yaml /app/application.yaml
COPY --from=builder /src/backend/build-clang/mapper /app/mapper
COPY --from=builder /src/backend/build-clang/migrations /app/migrations

EXPOSE 8080 8081
ENTRYPOINT ["/app/cnetboot_server"]
