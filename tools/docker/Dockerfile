# Linux build and test environment for running the pipeline on a Windows PC
# with Docker Desktop. Matches the toolchain in docs/RECOMP.md (Ubuntu 24.04:
# Clang and LLD 18, CMake 3.28, Ninja) plus the X11 headers raylib needs and
# xvfb for the headless smoke run, with xwd and netpbm for screenshots of it.
# The paraLLEl-GS runtime backend needs the Vulkan loader and headers to build,
# and Mesa's lavapipe (mesa-vulkan-drivers) to run without a GPU; vulkan-tools
# gives vulkaninfo to check which device the loader sees.
#
#   docker build -t coldwinter-build tools/docker
#
# Run it with tools/docker/local_smoke.sh (see that file's header).
FROM ubuntu:24.04

RUN apt-get update \
 && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
      clang lld llvm cmake ninja-build make pkg-config git python3 ca-certificates \
      libx11-dev libxrandr-dev libxinerama-dev libxcursor-dev libxi-dev libgl1-mesa-dev \
      libgl1-mesa-dri xvfb xauth x11-apps netpbm \
      libvulkan1 libvulkan-dev mesa-vulkan-drivers vulkan-tools \
 && rm -rf /var/lib/apt/lists/* \
 && git config --system --add safe.directory '*'

WORKDIR /work
