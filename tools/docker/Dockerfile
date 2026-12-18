# SPDX-License-Identifier: GPL-2.0-only
# Cross build environment for the Cube's kernel (5.10.4, built with GCC 10.2).
FROM debian:bullseye
# Bullseye is archived; use the frozen archive (no security suite).
RUN printf "deb http://archive.debian.org/debian bullseye main\ndeb http://archive.debian.org/debian bullseye-updates main\ndeb http://archive.debian.org/debian-security bullseye-security main\n" > /etc/apt/sources.list \
	&& rm -f /etc/apt/sources.list.d/*
RUN apt-get update && DEBIAN_FRONTEND=noninteractive apt-get install -y --no-install-recommends \
	gcc libc6-dev gcc-riscv64-linux-gnu libc6-dev-riscv64-cross binutils-riscv64-linux-gnu make bc bison flex \
	libssl-dev libelf-dev python3 perl ca-certificates git kmod sparse \
	&& rm -rf /var/lib/apt/lists/*
