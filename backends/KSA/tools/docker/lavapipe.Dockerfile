# Host Vulkan test image: Mesa's lavapipe (CPU Vulkan driver) with the Khronos validation layer and the shader tools,
# for the offline checks before any device run (native-harmonyos/tools/mesh_selftest/*, the P2 spill and first_store
# differential tests, MacNativeGames ports/harmonyos/tests/host/run_backend_test.sh). The OoT port used an image of the
# same name whose Dockerfile was never kept (tech-stack archive 1.4 item 6); this one replaces it.
#   docker build -t mng-vk-host:lavapipe -f tools/docker/lavapipe.Dockerfile tools/docker   [--build-arg APT_MIRROR=<mirror host>]
#   docker run --rm -v <repo>:/repo mng-vk-host:lavapipe python3 /repo/native-harmonyos/tools/mesh_selftest/mesh_selftest.py
# Lavapipe is more lenient than the Maleoon (a mismatched geometry-shader input block passes here, renders nothing on
# the phone) and its subgroups are not 32 wide: passing here is necessary, not sufficient.
FROM python:3.14
ENV DEBIAN_FRONTEND=noninteractive
ARG APT_MIRROR=
RUN if [ -n "$APT_MIRROR" ]; then sed -i "s|deb.debian.org|$APT_MIRROR|g" /etc/apt/sources.list.d/debian.sources; fi \
 && printf 'Acquire::Retries "3";\nAcquire::http::Pipeline-Depth "0";\nAcquire::http::No-Cache "true";\nAcquire::BrokenProxy "true";\n' > /etc/apt/apt.conf.d/90-reliable \
 && apt-get update && apt-get install -y --no-install-recommends \
      mesa-vulkan-drivers libvulkan-dev vulkan-tools vulkan-validationlayers \
      glslang-tools spirv-tools spirv-cross gcc g++ clang make libc6-dev ca-certificates \
 && rm -rf /var/lib/apt/lists/* \
 && pip3 install --no-cache-dir capstone==5.0.9 lz4==4.4.5 \
 && ls /usr/share/vulkan/icd.d/ > /etc/lvp-icd.txt
# The lavapipe ICD alone, so a test never picks another driver.
ENV VK_ICD_FILENAMES=/usr/share/vulkan/icd.d/lvp_icd.json
