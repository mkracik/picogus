# PicoGUS firmware build environment.
#
# Everything (ARM toolchain, Pico SDK, pico-extras, picotool) lives inside the
# image; nothing is installed on the host. The repo is bind-mounted at runtime
# and built out-of-tree, so the working copy stays clean.
#
# Alpine's community repo carries gcc-arm-none-eabi 14.2.0 built against musl,
# which matches the GCC version CI pins (14.2.Rel1) without needing gcompat to
# run Arm's glibc-linked tarball.
FROM alpine:3.21

# Pinned to the versions used by .github/workflows/build.yml. Pinning is also
# what makes the clone layers below cacheable.
ARG PICO_SDK_VERSION=2.1.1
ARG PICO_EXTRAS_VERSION=sdk-2.1.1
ARG PICOTOOL_VERSION=2.1.1

# Layer 1: packages. Changes rarely, so the expensive clones below stay cached.
# build-base is required for host-native binaries (picotool, pioasm, uf2create),
# not just for the firmware itself. The py3-* packages back the resampler filter
# codegen (scripts/taps.py) — installed from apk rather than pip so scipy isn't
# compiled from source on musl. ninja-is-really-ninja is what puts ninja on PATH;
# ninja-build alone hides it under /usr/lib/ninja-build/bin. linux-headers is
# needed because musl, unlike glibc, doesn't pull in <linux/limits.h> (picotool's
# whereami.c wants it). g++-arm-none-eabi is a separate package from
# gcc-arm-none-eabi and is required — the sound cores are C++.
RUN apk add --no-cache \
        bash \
        build-base \
        ccache \
        cmake \
        git \
        libusb-dev \
        linux-headers \
        ninja-build \
        ninja-is-really-ninja \
        pkgconf \
        python3 \
        py3-more-itertools \
        py3-scipy \
        py3-sympy \
        binutils-arm-none-eabi \
        gcc-arm-none-eabi \
        g++-arm-none-eabi \
        newlib-arm-none-eabi

ENV PICO_SDK_PATH=/opt/pico/pico-sdk \
    PICO_EXTRAS_PATH=/opt/pico/pico-extras

# Layer 2: Pico SDK. Shallow, non-recursive clone per the SDK's own guidance —
# the SDK's bundled TinyUSB is deliberately not fetched, since sw/CMakeLists.txt
# repoints PICO_TINYUSB_PATH at the vendored wbcbz7 fork in sw/tinyusb.
RUN git clone -b "${PICO_SDK_VERSION}" --depth 1 \
        https://github.com/raspberrypi/pico-sdk.git "${PICO_SDK_PATH}" \
    && git -C "${PICO_SDK_PATH}" submodule update --init --depth 1

# Layer 3: pico-extras (pico_audio, used by the sound cores).
RUN git clone -b "${PICO_EXTRAS_VERSION}" --depth 1 \
        https://github.com/raspberrypi/pico-extras.git "${PICO_EXTRAS_PATH}" \
    && git -C "${PICO_EXTRAS_PATH}" submodule update --init --depth 1

# Layer 4: picotool, required by SDK 2.x to emit .uf2. Built and installed here
# rather than fetched per-build via PICOTOOL_FETCH_FROM_GIT_PATH, so no network
# access is needed at `docker run` time. picotool_DIR is how the SDK's
# find_package() locates a flat install.
ENV picotool_DIR=/opt/picotool/picotool
RUN git clone -b "${PICOTOOL_VERSION}" --depth 1 \
        https://github.com/raspberrypi/picotool.git /tmp/picotool \
    && cmake -S /tmp/picotool -B /tmp/picotool/build -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DPICOTOOL_FLAT_INSTALL=1 \
        -DCMAKE_INSTALL_PREFIX=/opt/picotool \
    && cmake --build /tmp/picotool/build --parallel \
    && cmake --install /tmp/picotool/build \
    && rm -rf /tmp/picotool

# Layer 5: pre-build pioasm (host tool the SDK otherwise rebuilds per build dir).
RUN cmake -S "${PICO_SDK_PATH}/tools/pioasm" -B /tmp/pioasm -G Ninja \
        -DCMAKE_BUILD_TYPE=Release \
        -DCMAKE_INSTALL_PREFIX=/opt/pioasm \
    && cmake --build /tmp/pioasm --parallel \
    && cmake --install /tmp/pioasm \
    && rm -rf /tmp/pioasm
ENV PICO_PIOASM_PATH=/opt/pioasm

# ccache persists across runs only if /ccache is volume-mounted; harmless if not.
ENV CCACHE_DIR=/ccache

COPY build-firmware.sh /usr/local/bin/build-firmware
RUN chmod +x /usr/local/bin/build-firmware

VOLUME ["/src", "/out"]
WORKDIR /src
ENTRYPOINT ["/usr/local/bin/build-firmware"]
