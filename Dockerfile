# syntax=docker/dockerfile:1
# Multi-stage container for OP-DSL/umesh-analysis using official apt.llvm.org
# LLVM/MLIR/Flang 23 binary packages on Ubuntu 24.04 (fast build, no LLVM compile).
#
# Build:
#   docker build -t umesh-analysis:latest .
#
# Run on a local Fortran codebase:
#   docker run --rm -v "$PWD/my_code:/work/src:ro" -v "$PWD/out:/work/out" \
#     umesh-analysis:latest bash -c '
#       fua-extract scan /work/src --out-dir /work/out/extract --project-name MyApp &&
#       fua-analyze --manifest /work/out/extract/project.fua.json \
#         --out-dir /work/out/report --emit-reports --emit-op2map \
#         --emit-umesh --emit-llm-diagnostics --verify-redaction
#     '

ARG LLVM_MAJOR=23

# --- Stage 1: Build umesh-analysis against apt.llvm.org LLVM/MLIR/Flang ------
FROM ubuntu:24.04 AS builder
ARG LLVM_MAJOR
ENV DEBIAN_FRONTEND=noninteractive

WORKDIR /src
COPY scripts/install-deps-ubuntu.sh /src/scripts/install-deps-ubuntu.sh
RUN bash /src/scripts/install-deps-ubuntu.sh --llvm-major "${LLVM_MAJOR}"

COPY . /src
RUN cmake -S /src -B /tmp/fua-build -G Ninja \
      -DCMAKE_BUILD_TYPE=RelWithDebInfo \
      -DCMAKE_CXX_FLAGS_RELWITHDEBINFO="-O2 -g1 -DNDEBUG" \
      -DCMAKE_C_COMPILER="/usr/lib/llvm-${LLVM_MAJOR}/bin/clang" \
      -DCMAKE_CXX_COMPILER="/usr/lib/llvm-${LLVM_MAJOR}/bin/clang++" \
      -DFUA_LLVM_PREFIX="/usr/lib/llvm-${LLVM_MAJOR}" \
      -DCMAKE_INSTALL_PREFIX=/opt/umesh-analysis \
 && cmake --build /tmp/fua-build -j "$(nproc)" \
 && ctest --test-dir /tmp/fua-build --output-on-failure \
 && cmake --install /tmp/fua-build \
 && cp -L "/usr/lib/llvm-${LLVM_MAJOR}/bin/llvm-symbolizer" /opt/umesh-analysis/bin/llvm-symbolizer

# --- Stage 2: Lean runtime image (fua-analyze, fua-opt, fua-extract, flang) --
FROM ubuntu:24.04 AS runtime
ARG LLVM_MAJOR
ENV DEBIAN_FRONTEND=noninteractive

RUN apt-get update \
 && apt-get install -y --no-install-recommends \
      ca-certificates curl gnupg python3 libzstd1 zlib1g libxml2 \
 && install -d -m 0755 /etc/apt/keyrings \
 && curl -fsSL https://apt.llvm.org/llvm-snapshot.gpg.key \
      | gpg --dearmor --yes -o /etc/apt/keyrings/apt.llvm.org.gpg \
 && echo "deb [signed-by=/etc/apt/keyrings/apt.llvm.org.gpg] https://apt.llvm.org/noble/ llvm-toolchain-noble-${LLVM_MAJOR} main" \
      > "/etc/apt/sources.list.d/llvm-${LLVM_MAJOR}.list" \
 && apt-get update \
 && apt-get install -y --no-install-recommends \
      "flang-${LLVM_MAJOR}" \
      "libmlir-${LLVM_MAJOR}" \
      "libllvm${LLVM_MAJOR}" \
 && rm -rf /var/lib/apt/lists/*

COPY --from=builder /opt/umesh-analysis /opt/umesh-analysis

ENV FUA_LLVM_PREFIX="/usr/lib/llvm-${LLVM_MAJOR}"
ENV PATH="/opt/umesh-analysis/bin:/usr/lib/llvm-${LLVM_MAJOR}/bin:${PATH}"
ENV LD_LIBRARY_PATH="/usr/lib/llvm-${LLVM_MAJOR}/lib"

WORKDIR /work
ENTRYPOINT []
CMD ["fua-analyze", "--help"]
