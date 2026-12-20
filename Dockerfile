# SPDX-FileCopyrightText: 2026 HI-REST and the HFIM contributors
# SPDX-License-Identifier: MIT
#
# hfim-sim-rtl: PicoRV32 (YosysHQ/picorv32 ef203c2) verilated with Verilator
# 5.030, and HFIM's testbench. Built by build.sh; nothing is downloaded but
# the base image, pinned by digest.
FROM verilator/verilator@sha256:f95cdc070ef5de2f6b0feb913dc4b708a140baa8b582cbc2654f2251938d2a1f

ENV CCACHE_DISABLE=1 HOME=/tmp
COPY designs /src/designs
COPY tb /src/tb
COPY scripts /src/scripts
WORKDIR /src

# The testbench and the target list, as install.sh builds the native form.
RUN scripts/build_design.sh verilator /opt/hfim-rtl /tmp/hfim-rtl-build

ARG VERSION=unset
ARG REVISION=unset
LABEL org.hfim.simulator=hfim-sim-rtl \
      org.hfim.version=$VERSION \
      org.opencontainers.image.title=hfim-sim-rtl \
      org.opencontainers.image.version=$VERSION \
      org.opencontainers.image.revision=$REVISION \
      org.opencontainers.image.source=https://github.com/HI-REST/hfim-sim-rtl \
      org.opencontainers.image.licenses="MIT AND ISC" \
      org.opencontainers.image.description="PicoRV32 verilated with Verilator 5.030 and HFIM's fault-injection testbench"

WORKDIR /work
ENTRYPOINT []
CMD ["/opt/hfim-rtl/bin/hfim-rtl-picorv32"]
