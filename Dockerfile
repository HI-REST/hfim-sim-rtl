# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# hfim-sim-rtl: PicoRV32 (YosysHQ/picorv32 ef203c2), openC906 (T-Head
# b0c06eb, vendored in designs/c906/openc906) and rocket4 (Rocket Chip 052ab7b,
# generated into designs/rocket4/verilog) verilated with Verilator 5.030,
# and HFIM's testbenches. Built by build.sh; nothing is downloaded but the
# base image, pinned by digest.
FROM verilator/verilator@sha256:f95cdc070ef5de2f6b0feb913dc4b708a140baa8b582cbc2654f2251938d2a1f

ENV CCACHE_DISABLE=1 HOME=/tmp
COPY designs /src/designs
COPY tb /src/tb
COPY scripts /src/scripts
WORKDIR /src

# The testbenches and the target lists, as install.sh builds the native form.
# The make jobs of the build (build.sh passes none: 8).
ARG HFIM_RTL_JOBS=8
RUN HFIM_RTL_JOBS=${HFIM_RTL_JOBS:-8} scripts/build_design.sh verilator /opt/hfim-rtl /tmp/hfim-rtl-build \
    && rm -rf /tmp/hfim-rtl-build

ARG VERSION=unset
ARG REVISION=unset
LABEL org.hfim.simulator=hfim-sim-rtl \
      org.hfim.version=$VERSION \
      org.opencontainers.image.title=hfim-sim-rtl \
      org.opencontainers.image.version=$VERSION \
      org.opencontainers.image.revision=$REVISION \
      org.opencontainers.image.source=https://github.com/HI-REST/hfim-sim-rtl \
      org.opencontainers.image.licenses="MIT AND ISC AND Apache-2.0 AND BSD-3-Clause" \
      org.opencontainers.image.description="PicoRV32, openC906 and rocket4 (four Rocket cores) verilated with Verilator 5.030 and HFIM's fault-injection testbenches"

WORKDIR /work
ENTRYPOINT []
CMD ["/opt/hfim-rtl/bin/hfim-rtl-picorv32"]
