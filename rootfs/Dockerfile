ARG REGISTRY=
FROM ${REGISTRY}debian:13
RUN apt-get -qq update \
    && apt-get -qq install -y --no-install-recommends mmdebstrap arch-test ca-certificates curl e2fsprogs kmod qemu-user-static \
    && rm -rf /var/lib/apt/lists/*
