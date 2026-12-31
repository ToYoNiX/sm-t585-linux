ARG REGISTRY=
FROM ${REGISTRY}debian:13
RUN printf 'deb http://deb.debian.org/debian trixie-backports main\ndeb-src http://deb.debian.org/debian trixie main\n' > /etc/apt/sources.list.d/build.list \
    && apt-get -qq update \
    && apt-get -qq install -y build-essential devscripts equivs curl ca-certificates apt-utils ccache \
    && apt-get -qq install -y directx-headers-dev/trixie-backports
