ARG REGISTRY=
FROM ${REGISTRY}debian:13
RUN apt-get -qq update \
    && apt-get -qq install -y --no-install-recommends build-essential devscripts equivs curl ca-certificates apt-utils
