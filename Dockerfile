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

# The state elements: variables assigned with a non-blocking assignment,
# from Verilator's own AST, minus the design's exclusions.
RUN verilator --json-only --json-only-output /tmp/ast.json -Wno-fatal -Wno-lint -Wno-style \
        --top-module picorv32 designs/picorv32/picorv32.v \
 && python3 scripts/state_elements.py /tmp/ast.json picorv32 \
        | python3 scripts/exclude.py designs/picorv32/exclude.txt > /tmp/state_elements.txt

RUN verilator --cc --exe --build -j 4 -O2 --vpi --public-flat-rw \
        -Wno-fatal -Wno-lint -Wno-style --top-module picorv32 -Mdir /tmp/obj \
        designs/picorv32/picorv32.v tb/tb_picorv32.cpp -o hfim-rtl-picorv32 \
 && mkdir -p /opt/hfim-rtl/bin /opt/hfim-rtl/share/picorv32 \
 && cp /tmp/obj/hfim-rtl-picorv32 /opt/hfim-rtl/bin/ \
 && /opt/hfim-rtl/bin/hfim-rtl-picorv32 --list-targets /tmp/state_elements.txt \
        | python3 scripts/exclude.py --json designs/picorv32/exclude.txt \
        > /opt/hfim-rtl/share/picorv32/targets.json \
 && cp designs/picorv32/picorv32.v designs/picorv32/COPYING /opt/hfim-rtl/share/picorv32/ \
 && (cd /opt/hfim-rtl/share/picorv32 && sha256sum targets.json picorv32.v > SHA256SUMS) \
 && rm -rf /tmp/obj /tmp/ast.json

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
