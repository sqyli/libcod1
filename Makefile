# 32-bit only: runs the original x86 Windows binaries in-process.
# -mfpmath=sse: the game keeps values on the x87 stack across calls into our code (seen in
# the cgame scope drawing), so our code must not use x87 registers.
CC = gcc
SDL = build/deps/SDL3-3.4.16
CFLAGS = -m32 -std=gnu11 -O1 -g -Wall -Wextra -fno-pie -mstackrealign -msse2 -mfpmath=sse -D_FILE_OFFSET_BITS=64 -D_TIME_BITS=64 -I$(SDL)/include
LDFLAGS = -m32 -no-pie
LDLIBS = -lpthread -lm /usr/lib/libz.so.1 /usr/lib/libSDL3.so.0

SRC = $(wildcard src/*.c)
OBJ = $(SRC:src/%.c=build/%.o)
LIB = $(filter-out build/main.o,$(OBJ))

all: build/libcod1-loader build/libcod1 build/libcod1_32 build/libcod1_ded

# phase 2: our own engine, native 64-bit
# renderer: SDL3 GPU (system libSDL3, headers from $(SDL)), shaders SPIR-V via glslc,
# stb_image for tga/jpg; sound: SDL3 audio, dr_mp3
ENGINE_SRC = $(wildcard engine/*.c engine/game/*.c)
# UDP: SDL3_net (system libSDL3_net, the header from $(SDL_NET))
SDL_NET = build/deps/SDL3_net-3.2.0
# -ffp-contract=off: no fused multiply-add (-march=native, ARM): parity needs each product rounded
ENGINE_CFLAGS = -std=gnu11 -Iengine -O2 -g -fno-math-errno -ffp-contract=off -Wall -Wextra -Wno-missing-field-initializers -Wno-format-truncation -I$(SDL)/include -I$(SDL_NET)/include -Ibuild/deps -Ibuild/shaders
ENGINE_LIBS = /usr/lib64/libz.so.1 /usr/lib64/libSDL3.so.0 /usr/lib64/libSDL3_net.so.0 -lm
SHADERS = $(patsubst engine/shaders/%,build/shaders/%.inc,$(wildcard engine/shaders/*)) build/shaders/dlight.vert.inc build/shaders/stage_opaque.frag.inc
ENGINE_DEPS = $(wildcard engine/*.h) $(SHADERS) build/deps/stb_image.h build/deps/stb_image_write.h build/deps/dr_mp3.h $(SDL_NET)/include/SDL3_net/SDL_net.h | $(SDL)
build/libcod1: $(ENGINE_SRC) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ $(ENGINE_SRC) $(ENGINE_LIBS)

# the dedicated server: the same sources without the client (renderer, sound, UI, cgame, input)
DED_CLIENT = $(addprefix engine/,cg_ents.c cg_events.c cg_voice.c cg_hud.c cg_player.c cg_shock.c cl_bot.c cl_demo.c cl_download.c cl_input.c cl_main.c \
	con.c fx.c http.c image.c keys.c r_cells.c r_font.c r_light.c r_main.c r_shader.c r_sun.c r_water.c snd.c ui_menu.c ui_servers.c view.c)
DED_SRC = $(filter-out $(DED_CLIENT),$(ENGINE_SRC))
build/libcod1_ded: $(DED_SRC) $(wildcard engine/*.h engine/game/*.h) $(SDL_NET)/include/SDL3_net/SDL_net.h | $(SDL)
	$(CC) $(ENGINE_CFLAGS) -DDEDICATED -o $@ $(DED_SRC) $(ENGINE_LIBS)

# Windows (x64, MinGW cross build): make win. One self-contained exe each, no DLLs: SDL3, zlib and
# winpthread linked statically (Fedora's mingw64-SDL3-static, mingw64-zlib-static), SDL3_net's one
# source file compiled in (its release, zlib license). The shaders are SPIR-V: SDL GPU's Vulkan.
WIN_CC = x86_64-w64-mingw32-gcc
WIN_NET = $(SDL_NET)/x86_64-w64-mingw32
WIN_NET_SRC = $(SDL_NET)/src/SDL_net.c
WIN_CFLAGS = $(ENGINE_CFLAGS) -D__USE_MINGW_ANSI_STDIO=1
WIN_LIBS = -s -static $(filter-out -mwindows,$(shell x86_64-w64-mingw32-pkg-config --static --libs sdl3)) -lz -lws2_32 -liphlpapi
WIN_NET_OBJ = build/win/obj/SDL_net.o
win: build/win/libcod1.exe build/win/libcod1_ded.exe
build/win/libcod1.exe: $(ENGINE_SRC) $(ENGINE_DEPS) $(WIN_NET_OBJ)
	$(WIN_CC) $(WIN_CFLAGS) -o $@ $(ENGINE_SRC) $(WIN_NET_OBJ) $(WIN_LIBS)
build/win/libcod1_ded.exe: $(DED_SRC) $(wildcard engine/*.h engine/game/*.h) $(WIN_NET_OBJ) | $(SDL)
	$(WIN_CC) $(WIN_CFLAGS) -DDEDICATED -o $@ $(DED_SRC) $(WIN_NET_OBJ) $(WIN_LIBS)
$(WIN_NET_OBJ): $(WIN_NET_SRC) $(WIN_NET)/lib/libSDL3_net.dll.a | $(SDL)
	@mkdir -p build/win/obj
	$(WIN_CC) -O2 -w -I$(SDL)/include -I$(WIN_NET)/include -c -o $@ $<
$(WIN_NET_SRC):
	mkdir -p build/deps
	curl -sfL https://github.com/libsdl-org/SDL_net/releases/download/release-3.2.0/SDL3_net-3.2.0.tar.gz | tar xz -C build/deps SDL3_net-3.2.0/src/SDL_net.c
$(WIN_NET)/lib/libSDL3_net.dll.a: # (its headers)
	mkdir -p build/deps
	curl -sfL https://github.com/libsdl-org/SDL_net/releases/download/release-3.2.0/SDL3_net-devel-3.2.0-mingw.tar.gz | tar xz -C build/deps SDL3_net-3.2.0/x86_64-w64-mingw32

# Linux release (x64): make linux. Self-contained: SDL3 (static), SDL3_net's source and zlib linked
# in, built in podman on AlmaLinux 8 (tools/linux-build.Containerfile, image libcod1-build): runs on
# glibc 2.28 and later. The system's X11/Wayland/Vulkan/audio libraries are loaded by SDL at run time
LINUX_IMAGE = libcod1-build
LINUX_LIBS = -s -static-libgcc $$(pkg-config --static --libs sdl3) -l:libz.a -lm
linux: $(ENGINE_SRC) $(ENGINE_DEPS) $(WIN_NET_SRC)
	podman image exists $(LINUX_IMAGE) || podman build -t $(LINUX_IMAGE) -f tools/linux-build.Containerfile tools
	@mkdir -p build/linux
	podman run --rm -v "$(CURDIR)":/src:Z -w /src $(LINUX_IMAGE) sh -c '\
		gcc -O2 -w -I/opt/sdl/include -I$(SDL_NET)/include -c -o build/linux/SDL_net.o $(WIN_NET_SRC) && \
		gcc $(ENGINE_CFLAGS) -I/opt/sdl/include -o build/linux/libcod1 $(ENGINE_SRC) build/linux/SDL_net.o $(LINUX_LIBS) && \
		gcc $(ENGINE_CFLAGS) -I/opt/sdl/include -DDEDICATED -o build/linux/libcod1_ded $(DED_SRC) build/linux/SDL_net.o $(LINUX_LIBS)'

# test rig (STATUS "Next steps"): our engine built 32-bit with the PE loader, running the original
# game DLL as the server's game logic until ours exists. SSE math: the DLL keeps x87 values across calls
build/libcod1_32: $(ENGINE_SRC) $(ENGINE_DEPS) $(LIB) src/gamehost.c
	$(CC) $(ENGINE_CFLAGS) -m32 -msse2 -mfpmath=sse -mstackrealign -fno-pie -no-pie -o $@ $(ENGINE_SRC) $(LIB) \
		/usr/lib/libz.so.1 /usr/lib/libSDL3.so.0 /usr/lib/libSDL3_net.so.0 -lm -lpthread

build/shaders/%.inc: engine/shaders/%
	@mkdir -p build/shaders
	glslc -O -mfmt=c -o $@ $<

build/shaders/dlight.vert.inc: engine/shaders/stage.vert
	@mkdir -p build/shaders
	glslc -O -mfmt=c -DDLIGHT -fshader-stage=vert -o $@ $<

build/shaders/stage_opaque.frag.inc: engine/shaders/stage.frag
	@mkdir -p build/shaders
	glslc -O -mfmt=c -DNO_DISCARD -fshader-stage=frag -o $@ $<

$(SDL_NET)/include/SDL3_net/SDL_net.h:
	mkdir -p $(dir $@)
	curl -sfL https://raw.githubusercontent.com/libsdl-org/SDL_net/release-3.2.0/include/SDL3_net/SDL_net.h -o $@

build/deps/stb_image.h:
	mkdir -p build/deps
	curl -sL https://raw.githubusercontent.com/nothings/stb/2c980bb59875b0d32144a71867fbdebb2f77cd20/stb_image.h -o $@

# screenshotJPEG (SDL has no JPEG writer)
build/deps/stb_image_write.h:
	mkdir -p build/deps
	curl -sL https://raw.githubusercontent.com/nothings/stb/2c980bb59875b0d32144a71867fbdebb2f77cd20/stb_image_write.h -o $@

# mp3 streams (music, ambient): dr_mp3 (public domain / MIT-0)
build/deps/dr_mp3.h:
	mkdir -p build/deps
	curl -sL https://raw.githubusercontent.com/mackron/dr_libs/dfe8377631000664666519fdb83da193fd8037f4/dr_mp3.h -o $@

build/engine_unit: tests/engine_unit.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ tests/engine_unit.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_LIBS)

build/net_capture: tests/net_capture.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ tests/net_capture.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_LIBS)

build/pmove_replay: tests/pmove_replay.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ tests/pmove_replay.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_LIBS)

build/dobj_replay: tests/dobj_replay.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ tests/dobj_replay.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_LIBS)

build/cm_check: tests/cm_check.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ tests/cm_check.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_LIBS)

build/scr_check: tests/scr_check.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_DEPS)
	$(CC) $(ENGINE_CFLAGS) -o $@ tests/scr_check.c $(filter-out engine/main.c,$(ENGINE_SRC)) $(ENGINE_LIBS)

build/libcod1-loader: $(OBJ)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/unit: build/tests/unit.o $(LIB)
	$(CC) $(LDFLAGS) -o $@ $^ $(LDLIBS)

build/tests/%.o: tests/%.c src/win.h | $(SDL)
	@mkdir -p build/tests
	$(CC) $(CFLAGS) -c -o $@ $<

# unit tests: the Win32 layer under a private X server (window tests need one), the engine core
test: build/unit build/engine_unit build/net_capture build/pmove_replay build/cm_check build/scr_check build/dobj_replay
	build/engine_unit
	build/net_capture tests/fixtures/mp11_session.log
	# every stock script compiles with our GSC compiler
	S=$$(tests/stock.sh); LIBCOD1_MP11=$$S build/scr_check $$(for p in $$S/main/pak*.pk3; do unzip -Z1 $$p '*.gsc' 2>/dev/null; done | sed 's/\.gsc$$//') >build/scr_check.log 2>&1 && tail -1 build/scr_check.log || (cat build/scr_check.log; false)
	build/net_capture tests/fixtures/mp11_play.log -play # a playing client (tests/capture_session.sh): shots, objectives, HUD, hits taken, deaths
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_moves.log maps/mp/mp_harbor.bsp >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	zcat tests/fixtures/mp11_dobj.log.gz | LIBCOD1_MP11=$$(tests/stock.sh) build/dobj_replay - >build/dobj_replay.log || (cat build/dobj_replay.log; false)
	tail -1 build/dobj_replay.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/cm_check cmp maps/mp/mp_carentan.bsp tests/fixtures/mp11_carentan_points.log >build/cm_check.log || (cat build/cm_check.log; false)
	tail -1 build/cm_check.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/cm_check cmp maps/mp/mp_depot.bsp tests/fixtures/mp11_depot_points.log >build/cm_check.log || (cat build/cm_check.log; false)
	tail -1 build/cm_check.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/cm_check sight maps/mp/mp_carentan.bsp >build/cm_check.log || (cat build/cm_check.log; false)
	tail -1 build/cm_check.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_brecourt_moves.log maps/mp/mp_brecourt.bsp >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_weapons.log maps/mp/mp_harbor.bsp >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_switch_kar.log maps/mp/mp_harbor.bsp >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_switch_ppsh.log maps/mp/mp_harbor.bsp >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_bot.log maps/mp/mp_harbor.bsp >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	# the server-tunable movement (tests/fixtures/tunable_moves.cfg; two setviewpos and a landing's damage spread)
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_tunable.log maps/mp/mp_harbor.bsp 372 >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	# walking through harbor's (-6640, -8400..-7550) (tests/fixtures/harbor_walk.cfg; four setviewpos)
	LIBCOD1_MP11=$$(tests/stock.sh) build/pmove_replay tests/fixtures/mp11_harbor_walk.log maps/mp/mp_harbor.bsp 468 >build/pmove_replay.log || (cat build/pmove_replay.log; false)
	tail -1 build/pmove_replay.log
	env -u WAYLAND_DISPLAY SDL_VIDEODRIVER=x11 SDL_AUDIO_DRIVER=disk SDL_AUDIO_DISK_OUTPUT_FILE=/dev/null xvfb-run -a build/unit

# our engine against the original (tests/conformance.sh; --update re-records the original)
# everything: unit tests, the originals booted headless (smoke), our engine against the originals
check: test smoke conformance

# the cases are in tests/conformance.list; ONLY=tag[,tag] runs a subset (make conformance ONLY=hud)
conformance: build/libcod1 build/libcod1-loader build/libcod1_ded
	ONLY=$(ONLY) tests/run.sh

# one case per area (~5 min): routine changes; the full conformance before a commit or on request
quick: build/libcod1 build/libcod1-loader
	ONLY=quick tests/run.sh

# boots the games headless; see tests/smoke.sh
smoke: build/libcod1-loader
	ONLY=$(ONLY) tests/smoke.sh

build/%.o: src/%.c src/win.h | $(SDL)
	$(CC) $(CFLAGS) -c -o $@ $<

# headers only; the runtime is the system's 32-bit libSDL3 (SDL3.i686)
$(SDL):
	mkdir -p build/deps
	curl -sL https://github.com/libsdl-org/SDL/releases/download/release-3.4.16/SDL3-3.4.16.tar.gz | tar xz -C build/deps SDL3-3.4.16/include

# regenerate src/glargs.h
glargs:
	curl -sL https://raw.githubusercontent.com/KhronosGroup/OpenGL-Registry/main/xml/gl.xml -o build/deps/gl.xml
	python3 tools/gen_glargs.py build/deps/gl.xml src/glargs.h

clean:
	rm -rf build/*.o build/libcod1-loader
.PHONY: quick clean glargs test smoke conformance win linux
