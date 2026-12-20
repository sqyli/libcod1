# make linux: the build environment for the self-contained Linux binaries. AlmaLinux 8 (glibc 2.28,
# 2018; supported until 2029): the binaries run on that and every later glibc (Debian 10+, Ubuntu
# 18.10+). SDL3 built static; its video/audio backends (X11, Wayland, Vulkan, PulseAudio/PipeWire,
# ALSA) stay loaded at run time (dlopen)
FROM docker.io/library/almalinux:8
RUN dnf -y --enablerepo=powertools install gcc-toolset-13-gcc make cmake pkgconf-pkg-config zlib-devel zlib-static \
	libX11-devel libXext-devel libXrandr-devel libXcursor-devel libXi-devel libXScrnSaver-devel \
	libXfixes-devel libXtst-devel libxkbcommon-devel wayland-devel wayland-protocols-devel \
	mesa-libEGL-devel pulseaudio-libs-devel alsa-lib-devel dbus-devel systemd-devel && dnf clean all
ENV PATH=/opt/rh/gcc-toolset-13/root/usr/bin:$PATH PKG_CONFIG_PATH=/opt/sdl/lib64/pkgconfig:/opt/sdl/lib/pkgconfig
RUN curl -sfL https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz | tar xz -C /tmp \
	&& cmake -S /tmp/SDL3-3.4.16 -B /tmp/sdl -DCMAKE_BUILD_TYPE=Release -DSDL_SHARED=OFF -DSDL_STATIC=ON \
		-DSDL_TESTS=OFF -DSDL_EXAMPLES=OFF -DCMAKE_INSTALL_PREFIX=/opt/sdl \
	&& cmake --build /tmp/sdl -j8 && cmake --install /tmp/sdl && rm -rf /tmp/SDL3-3.4.16 /tmp/sdl
