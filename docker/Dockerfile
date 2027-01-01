# Everything needed to change, check and build PS2-to-Wii-Recomp. It holds tools only: no project sources and no game data.
# The base matches the hosted checks (Ubuntu 24.04). devkitPPC and libogc come from devkitPro's own image.
#
#   docker build -t ps2wii-dev docker
#   docker run --rm -it --user "$(id -u):$(id -g)" -v "$PWD:/work" ps2wii-dev            # all public checks
#   docker run --rm -it --user "$(id -u):$(id -g)" -v "$PWD:/work" ps2wii-dev bash       # a shell with the tools
FROM devkitpro/devkitppc:20261102@sha256:04bab308c032848c1ca5a09c02b4aaa4d505efd7996aab05b9a4eb15231b2868 AS devkitpro

FROM ubuntu:24.04
RUN apt-get update \
    && apt-get install -y --no-install-recommends \
        ca-certificates clang cmake file g++ g++-powerpc-linux-gnu gdb git make ninja-build \
        python3 python3-pil qemu-user \
    && rm -rf /var/lib/apt/lists/*

COPY --from=devkitpro /opt/devkitpro/devkitPPC /opt/devkitpro/devkitPPC
COPY --from=devkitpro /opt/devkitpro/libogc /opt/devkitpro/libogc
COPY --from=devkitpro /opt/devkitpro/tools /opt/devkitpro/tools
COPY --from=devkitpro /opt/devkitpro/cmake /opt/devkitpro/cmake
COPY --from=devkitpro /opt/devkitpro/licenses /opt/devkitpro/licenses
COPY --from=devkitpro /opt/devkitpro/portlibs/ppc /opt/devkitpro/portlibs/ppc
COPY --from=devkitpro /opt/devkitpro/portlibs/wii /opt/devkitpro/portlibs/wii

ENV DEVKITPRO=/opt/devkitpro \
    DEVKITPPC=/opt/devkitpro/devkitPPC \
    HOME=/tmp \
    PYTHONDONTWRITEBYTECODE=1 \
    PATH=/opt/devkitpro/devkitPPC/bin:/opt/devkitpro/tools/bin:/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin

# The mounted checkout belongs to the caller, not to the container's user.
RUN git config --system --add safe.directory /work

WORKDIR /work
CMD ["bash", "tests/check_all.sh"]
