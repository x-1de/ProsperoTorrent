FROM ubuntu:24.04@sha256:541f4bc68ba6724c7bbf055e3f8e9fd1be134f690a5521a22e7904249ed82f09
COPY scripts/apt-packages.txt /tmp/apt-packages.txt
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      $(grep -v '^#' /tmp/apt-packages.txt) && rm -rf /var/lib/apt/lists/*
WORKDIR /src
