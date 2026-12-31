VERSION := 0.0.26
DKP := $(DEVKITPRO)
NX := $(DKP)/libnx
PORT := $(DKP)/portlibs/switch
CROSS := $(DKP)/devkitA64/bin/aarch64-none-elf-
OUT := build/NXBridge
ARCH := -march=armv8-a+crc+crypto -mtune=cortex-a57 -mtp=soft -fPIE
WARN := -Wall -Wextra -Wformat=2 -Werror -std=c++17 -O2 -g -DNXB_VERSION='"$(VERSION)"'
FLAGS := $(WARN) $(ARCH) -ffile-prefix-map="$(CURDIR)"=. -D__SWITCH__ -ffunction-sections -fdata-sections -fno-rtti -fno-exceptions \
         -isystem $(NX)/include -isystem $(PORT)/include -isystem $(PORT)/include/freetype2
LIBS := -L$(PORT)/lib -L$(NX)/lib -Wl,--start-group -lfreetype -lharfbuzz -lbz2 -lpng -ljpeg -lcurl -lsodium -lz -lnx -Wl,--end-group
SRCS := device/main.cpp device/probe.cpp device/ui.cpp device/relay.cpp device/report.cpp device/update.cpp device/background.cpp device/preview_jpeg.cpp device/workspace.cpp
OBJS := $(SRCS:device/%.cpp=build/%.o) build/trip.o build/wolog.o
.PHONY: all preview
all: $(OUT).nro build/smoke.nro build/reboot.nro

build/target.o: sdk/target.cpp Makefile | build
	$(CROSS)g++ $(FLAGS) -Idevice -Isdk -MMD -MP -c $< -o $@
build/smoke.o: examples/smoke.cpp Makefile | build
	$(CROSS)g++ $(FLAGS) -Isdk -MMD -MP -c $< -o $@
-include build/target.d build/smoke.d
build/libnxbridge.a: build/target.o build/trip.o build/relay.o build/workspace.o build/preview_jpeg.o
	$(CROSS)ar rcs $@ $^
build/crash.o: sdk/crash.cpp Makefile | build
	$(CROSS)g++ $(FLAGS) -c $< -o $@
build/smoke.elf: build/smoke.o build/crash.o build/libnxbridge.a
	$(CROSS)g++ $(ARCH) -specs=$(NX)/switch.specs -o $@ $^ $(LIBS)
build/smoke.nro: build/smoke.elf
	$(DKP)/tools/bin/nacptool --create "NXBridge Smoke" "NXBridge" "$(VERSION)" build/smoke.nacp
	$(DKP)/tools/bin/elf2nro $< $@ --icon=$(NX)/default_icon.jpg --nacp=build/smoke.nacp
build/reboot.o: examples/reboot.cpp sdk/nxbridge.h Makefile | build
	$(CROSS)g++ $(FLAGS) -Isdk -c $< -o $@
build/reboot.elf: build/reboot.o build/libnxbridge.a
	$(CROSS)g++ $(ARCH) -specs=$(NX)/switch.specs -o $@ $^ $(LIBS)
build/reboot.nro: build/reboot.elf
	$(DKP)/tools/bin/nacptool --create "NXBridge Restart Request" "NXBridge" "$(VERSION)" build/reboot.nacp
	$(DKP)/tools/bin/elf2nro $< $@ --icon=$(NX)/default_icon.jpg --nacp=build/reboot.nacp

build:
	mkdir -p build
build/%.o: device/%.cpp Makefile | build
	$(CROSS)g++ $(FLAGS) -MMD -MP -c $< -o $@
-include $(OBJS:.o=.d) build/resident.d
build/resident.o: sysmodule/main.cpp Makefile | build
	$(CROSS)g++ $(FLAGS) -Idevice -MMD -MP -c $< -o $@
build/resident.elf: build/resident.o build/relay.o build/preview_jpeg.o build/wolog.o
	$(CROSS)g++ $(ARCH) -specs=$(NX)/switch.specs -Wl,-Map,build/resident.map -o $@ $^ $(LIBS)
build/exefs:
	mkdir -p $@
build/exefs/main: build/resident.elf | build/exefs
	$(DKP)/tools/bin/elf2nso $< $@
build/exefs/main.npdm: sysmodule/config.json | build/exefs
	$(DKP)/tools/bin/npdmtool $< $@
build/exefs.nsp: build/exefs/main build/exefs/main.npdm
	$(DKP)/tools/bin/build_pfs0 build/exefs $@
build/module.o: device/module.S build/exefs.nsp
	$(CROSS)gcc $(ARCH) -c $< -o $@
$(OUT).elf: $(OBJS) build/module.o
	$(CROSS)g++ $(ARCH) -specs=$(NX)/switch.specs -Wl,-Map,$(OUT).map -o $@ $^ $(LIBS)
$(OUT).nacp: Makefile | build
	$(DKP)/tools/bin/nacptool --create "NXBridge Probe" "NXBridge" "$(VERSION)" $@
$(OUT).nro: $(OUT).elf $(OUT).nacp
	$(DKP)/tools/bin/elf2nro $< $@ --icon=$(NX)/default_icon.jpg --nacp=$(OUT).nacp
preview: | build
	/mingw64/bin/g++ $(WARN) -Idevice -I/mingw64/include/freetype2 tests/preview.cpp device/ui.cpp device/report.cpp device/relay.cpp device/update.cpp device/preview_jpeg.cpp -lfreetype -lpng -ljpeg -lcurl -lsodium -o build/preview.exe
