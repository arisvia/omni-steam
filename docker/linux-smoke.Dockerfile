# Local Linux real-machine smoke environment (ROADMAP P0.1 substitute).
# Docker Desktop (WSL2) runs a genuine Linux kernel, so LD_PRELOAD injection,
# funchook and /proc probing behave natively.
#
# Toolchain == release: Debian bullseye (glibc 2.31), the SAME image the
# hook-smoke gate and release.yml build in. A core built on a newer host
# references GLIBC_2.34+ symbols and SteamRT's ld.so silently skips the
# preload - a local smoke on ubuntu:22.04 would validate a binary that
# cannot load on Deck. Keep this pinned to bullseye until SteamRT rebases.
#
# Build:  docker build -f docker/linux-smoke.Dockerfile -t omnisteam-linux-smoke .
# Run:    docker run --rm -it -v "%CD%":/work omnisteam-linux-smoke
#         (inside) bash tools/smoke/linux-in-container.sh
FROM debian:bullseye

ENV DEBIAN_FRONTEND=noninteractive
# Bullseye is archived (deb.debian.org 404s since LTS end).
RUN printf "deb http://archive.debian.org/debian bullseye main\ndeb http://archive.debian.org/debian-security bullseye-security main\n" > /etc/apt/sources.list && \
    dpkg --add-architecture i386 && \
    apt-get -o Acquire::Check-Valid-Until=false update && \
    apt-get -o Acquire::Check-Valid-Until=false install -y \
    build-essential ninja-build git python3 python3-pip curl ca-certificates \
    libssl-dev libcurl4-openssl-dev pkg-config xvfb xauth \
    lib32gcc-s1 lib32stdc++6 libc6:i386 libgl1:i386 libx11-6:i386 \
    libxext6:i386 libxrandr2:i386 libxinerama1:i386 libxi6:i386 \
    libxcursor1:i386 libxss1:i386 libdbus-1-3:i386 libfreetype6:i386 \
    libfontconfig1:i386 libnm0:i386 sudo binutils && \
    rm -rf /var/lib/apt/lists/*
# Bullseye's own cmake (3.18) is below our minimum (3.20) - same as CI.
RUN pip3 install cmake

# Steam launcher (self-updates the client on first run, same as CI harvest).
# The :i386 packages exist because Valve's launcher bootstraps through the
# 32-bit ubuntu12_32/steam binary before handing over to the 64-bit steamrt64
# host. OmniSteam is 64-bit only and never reads a 32-bit client image.
RUN curl -fsSL -o /tmp/steam-launcher.deb https://repo.steampowered.com/steam/archive/precise/steam_latest.deb && \
    (dpkg -i /tmp/steam-launcher.deb || apt-get -o Acquire::Check-Valid-Until=false -f install -y) && \
    rm /tmp/steam-launcher.deb

WORKDIR /work
CMD ["/bin/bash"]