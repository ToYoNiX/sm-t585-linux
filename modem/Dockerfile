ARG REGISTRY=
FROM ${REGISTRY}debian:13
RUN apt-get -qq update \
    && apt-get -qq install -y --no-install-recommends build-essential cmake ninja-build git ca-certificates apt-utils \
        clang lld llvm libssl-dev libglib2.0-dev libglib2.0-dev-bin modemmanager-dev systemd libpulse-dev libasound2-dev
