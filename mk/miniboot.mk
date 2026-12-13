# ---- the staged boot's bootloader (miniboot/, docs/buffee/BOOT_STAGES.md) and the host test of its plain-C parts ----------------------------------------
#  make miniboot        build/miniboot/miniboot.{elf,bin}: the image the ROM loads from offset 0 (behind its 8-byte boot header) or over its UART boot
#  make miniboot-test   tests/miniboot/miniboot_host.c: the slot choice and the frame parser on the host
#  make miniboot-stub   build/miniboot/rt_stub.slot: a stand-in runtime for trying the bootloader on a board (tests/miniboot/rt_stub.c)
MB      := build/miniboot
MB_SRC  := miniboot/start.S miniboot/main.c miniboot/hw.c miniboot/service.c miniboot/frame.c miniboot/slot.c miniboot/xmodem.c
MB_HDR  := $(wildcard miniboot/*.h) miniboot/miniboot.ld
MB_BUILD = $(BL_VERSION) $(shell date +%Y-%m-%d) $(shell git rev-parse --short HEAD 2>/dev/null || echo unknown)
MB_FLAGS = -marm -mcpu=cortex-a8 -mfloat-abi=soft -Os -g -std=gnu11 -Wall -Wextra -Wno-unused-parameter -ffreestanding -nostdlib -fno-builtin -mno-unaligned-access \
	-ffunction-sections -fdata-sections -fno-common -fno-asynchronous-unwind-tables '-DBUILD_TEXT="$(MB_BUILD)"'
# the bootloader itself: position-independent (it runs in every stage's mapping of the window), every symbol local so nothing goes through a GOT
MB_PIC   = -mthumb -fpie -fvisibility=hidden -include miniboot/pic.h -DMB_WINDOWED    # (Thumb-2: the code fits its two pages)

.PHONY: miniboot miniboot-test miniboot-stub
miniboot: $(MB)/miniboot.bin

$(MB)/miniboot.elf: $(MB_SRC) $(MB_HDR) mk/miniboot.mk
	@mkdir -p $(MB)
	$(CROSS)gcc $(MB_FLAGS) $(MB_PIC) -T miniboot/miniboot.ld -Wl,--gc-sections -Wl,-q -Wl,-Map=$(MB)/miniboot.map $(MB_SRC) -o $@
	@# no word may hold a link-time address: the code runs at the window's address too (nor may the linker's interworking veneers, which load one)
	@if $(CROSS)readelf -rW $@ | awk '/^Relocation section/ { s = $$3 } s !~ /debug/ && /R_ARM_(ABS|GOT|MOVW_ABS|MOVT_ABS|TARGET1)/' | grep . || \
	    $(CROSS)nm $@ | grep -E '_from_(arm|thumb)$$|_veneer$$'; then \
		echo "miniboot: absolute addresses in the image (above)"; rm -f $@; exit 1; fi
	$(CROSS)objdump -d $@ > $(MB)/miniboot.lst
	$(CROSS)size $@

$(MB)/miniboot.bin: $(MB)/miniboot.elf
	$(CROSS)objcopy -O binary -j .text -j .data $< $@
	@ls -l $@

$(MB)/host/miniboot_host: tests/miniboot/miniboot_host.c miniboot/slot.c miniboot/frame.c miniboot/window.c $(MB_HDR)
	@mkdir -p $(MB)/host
	cc -O1 -g -Wall -Wextra -std=gnu11 -Iminiboot tests/miniboot/miniboot_host.c miniboot/slot.c miniboot/frame.c miniboot/window.c -o $@

miniboot-test: $(MB)/host/miniboot_host
	$<

miniboot-stub: $(MB)/rt_stub.slot

$(MB)/rt_stub.slot: tests/miniboot/rt_stub.c tests/miniboot/rt_stub_start.S tests/miniboot/rt_stub.ld miniboot/hw.c miniboot/window.c $(MB_HDR) tools/buffee/mkslot.py
	@mkdir -p $(MB)
	$(CROSS)gcc $(MB_FLAGS) -Iminiboot -DIO_WINDOW_VAR=stub_window -T tests/miniboot/rt_stub.ld -Wl,--gc-sections \
		tests/miniboot/rt_stub_start.S tests/miniboot/rt_stub.c miniboot/hw.c miniboot/window.c -o $(MB)/rt_stub.elf
	$(CROSS)objcopy -O binary -j .text -j .data $(MB)/rt_stub.elf $(MB)/rt_stub.bin
	python3 tools/buffee/mkslot.py --kind runtime --iface 1 --build "stub $(MB_BUILD)" $(MB)/rt_stub.bin $@
	@ls -l $@
