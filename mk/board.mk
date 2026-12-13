# ======================================================================================================================================
#  The boards:  BeagleBone Black images (cycle-accurate benchmarks on a Cortex-A8), Buffee payloads and the bundles the bootloader loads,
#  the Buffee bootloader itself, and `make firmware`.   Also the Cortex-A8 core model, which needs the same objects.   Included by the Makefile.
#
#  The BeagleBone (AM335x) and Buffee (OSD335x) are the same core: one set of objects, two board layers (platform/beaglebone,
#  platform/buffee).  Buffee payloads are built with FC=1 (their own VARIANT, `buffee`, unless you name one).
# ======================================================================================================================================

BBB_INCLUDES = $(INCLUDES) -Iplatform/beaglebone -Iplatform/buffee -Igolden -Iminiboot
BBB_CFLAGS   = -mcpu=cortex-a8 -marm -ffreestanding -nostdlib -O1 -g -Wall $(BBB_INCLUDES) $(BLK_CEXTRA) $(EXTRA_CFLAGS) \
               $(if $(findstring PJIT_ITRACE,$(ASX))$(findstring PJIT_RTRACE,$(ASX)),-DTRACE_RING)    # (the 512 KB trace ring only where something writes it)
BBB_ASFLAGS  = -mcpu=cortex-a8 -marm -ffreestanding -nostdlib -g -Ipjit -Iplatform -Iplatform/beaglebone -Iplatform/buffee -Iminiboot -I$(GEN) \
               -Wa,--defsym,PJIT_A8=1 -Wa,--defsym,PJIT_A8_HZ=1000000000 $(CORE_ASM) $(BUFFEE_ASM) $(BBB_ASEXTRA) $(ASX)
BBB_LDFLAGS  = -nostdlib -Wl,--build-id=none
BBB_LD      ?= platform/beaglebone/bbb.ld

BO = $(BBB)/o

$(BBB_STAMP): FORCE | $(BUILD)
	$(call stamp,$@,$(BBB_CFLAGS) | $(BBB_ASFLAGS))

# ---- objects ---------------------------------------------------------------------------------------------------------------------
$(BO)/tests/%.o: %.c $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_CFLAGS) -MMD -MP -c $< -o $@
$(BO)/%.o: %.c $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_CFLAGS) -MMD -MP -c $< -o $@
$(BO)/%.o: %.s $(GEN)/asm_offsets.inc $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_ASFLAGS) -Wa,-MD,$(@:.o=.d) -c $< -o $@
$(BO)/%.o: %.S $(GEN)/asm_offsets.inc $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_ASFLAGS) -MMD -MP -c $< -o $@
$(BO)/tables.o: $(GEN)/tables.s $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_ASFLAGS) -c $< -o $@
$(BO)/btables.o: $(GEN)/btables.s $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_ASFLAGS) -c $< -o $@

# the order below is the link order (it decides where code lands, so it is kept stable)
BBB_CORE_OBJS = $(patsubst %.c,$(BO)/%.o,$(PJIT_C_SRCS)) $(patsubst %.s,$(BO)/%.o,$(PJIT_S_SRCS)) \
                $(BO)/platform/pjit_libc.o $(BO)/platform/mmu_stub.o $(BO)/platform/arm_cache.o $(BO)/platform/cp15.o $(BO)/platform/mem_be.o
BBB_TABLE_OBJS = $(BO)/tables.o $(BO)/btables.o
BBB_OBJS    = $(BBB_CORE_OBJS) $(BO)/platform/beaglebone/boot.o $(BO)/platform/beaglebone/bbb.o $(BBB_TABLE_OBJS)
# the control page (platform/buffee/control.c): the runtime's own flash, EEPROM and settings code built into the payload, its registers where the payload maps them
BUFFEE_BL_SRCS = bootloader/hal/flash.c bootloader/hal/i2c0.c bootloader/hal/config.c bootloader/hal/dmtimer.c bootloader/src/store.c bootloader/src/settings_set.c \
                 miniboot/slot.c miniboot/window.c
BUFFEE_BL_OBJS = $(patsubst %.c,$(BO)/bl/%.o,$(BUFFEE_BL_SRCS)) $(BO)/platform/buffee/control_board.o
BUFFEE_BL_FLAGS = -DBUFFEE_PAYLOAD -include platform/buffee/bootloader_shim.h -Ibootloader/inc -Ibootloader/src -Iminiboot -Wno-unused-variable -Wno-unused-but-set-variable
$(patsubst %.c,$(BO)/bl/%.o,$(BUFFEE_BL_SRCS)): $(BO)/bl/%.o: %.c platform/buffee/bootloader_shim.h $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_CFLAGS) $(BUFFEE_BL_FLAGS) -MMD -MP -c $< -o $@
$(BO)/platform/buffee/control_board.o: platform/buffee/control_board.c platform/buffee/bootloader_shim.h $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_CFLAGS) $(BUFFEE_BL_FLAGS) -MMD -MP -c $< -o $@
$(BO)/platform/buffee/control.o: platform/buffee/control.c platform/buffee/control.h $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_CFLAGS) -Ibootloader/inc -Ibootloader/src -Iminiboot -MMD -MP -c $< -o $@
BUFFEE_OBJS = $(BBB_CORE_OBJS) $(BBB_TABLE_OBJS) $(BO)/platform/buffee/buffee.o $(BO)/platform/buffee/boot.o $(BO)/platform/buffee/control.o $(BUFFEE_BL_OBJS)

# ONBUFFEE=1: the BeagleBone benchmarks (tests/bbb) linked with the Buffee board layer instead, to run on a Buffee (make ONBUFFEE=1 VARIANT=onbuffee build/onbuffee/buffee/bbb_dhrystone.lzt)
ifeq ($(ONBUFFEE),1)
BBB_OBJS    = $(BUFFEE_OBJS) $(BO)/platform/buffee/onbuffee.o
BBB_LD      = platform/buffee/bench_dram.ld
BBB_LDFLAGS += -Wl,--wrap=pjit_cache_init
BBB_CFLAGS  += -DON_BUFFEE
endif
-include $(BBB_OBJS:.o=.d) $(BUFFEE_OBJS:.o=.d) $(wildcard $(BO)/tests/*.d)   # (the tests' too: a header or an included .c rebuilds them)

# ---- BeagleBone images -----------------------------------------------------------------------------------------------------------
# `make bbb-bbb_dhrystone` -> $(BBB)/bbb_dhrystone.bin; U-Boot loads it at 0x82000000 and runs it (tools/bbb/run.py, platform/beaglebone/README.md).
# Everything is built for -mcpu=cortex-a8: QEMU's A15 would accept a udiv the board cannot execute.
BBB_TESTS = bbb_dhrystone bbb_bogomips bbb_micro bbb_branch bbb_opcost bbb_tinybasic bbb_cadence bbb_wcet bbb_claimcost bbb_bcache \
	bbb_mispred bbb_tbsample bbb_tbcycles bbb_blocks bbb_blocks_cf bbb_blocks_sched bbb_dhcycles bbb_irq bbb_chain bbb_chain_prof bbb_lzt bbb_firstop bbb_callmix bbb_libcall bbb_sram bbb_fabric bbb_stream
# the bundles of all the benchmarks: make ONBUFFEE=1 VARIANT=onbuffee onbuffee-all, then tools/buffee/run_bench.py build/onbuffee/buffee (after the list: make expands a prerequisite list where it reads it)
onbuffee-all: $(patsubst %,$(BUNDLES)/%.lzt,$(BBB_TESTS))

$(BBB)/%.elf: $(BO)/tests/%.o $(BBB_OBJS) $(BBB_LD)
	$(CC) $(BBB_CFLAGS) $(BBB_LDFLAGS) -T $(BBB_LD) $(BBB_OBJS) $< -o $@ -lgcc
	$(OBJDUMP) -d $@ > $(BBB)/$*.lst
$(BBB)/%.bin: $(BBB)/%.elf
	$(OBJCOPY) -O binary $< $@

# bbb_lzt decodes a bundle of the real tables. The bundle is packed here from the tables of another image of the same build (660 KB of C: made when wanted,
# never kept in the tree).
$(BBB)/lzt_bundle.h: $(BBB)/bbb_dhrystone.elf tools/pack/lzt_elf.py tools/pack/lzt.py
	python3 tools/pack/lzt_elf.py $< $(BBB)/lzt_bundle.lzt --rel --header $@
$(BO)/tests/bbb_lzt.o: $(BBB)/lzt_bundle.h
$(BO)/tests/bbb_lzt.o: BBB_CFLAGS += -I$(BBB)

bbb-all: $(patsubst %,$(BBB)/%.bin,$(BBB_TESTS))
bbb-%: $(BBB)/%.bin
	@ls -l $<

# ---- Buffee payloads and bundles -------------------------------------------------------------------------------------------------
# `make bundle-boot` -> $(BUNDLES)/buffee_boot.lzt: the LZTB bundle (RN runs it once from RAM, `make
# build/<variant>/buffee/<name>.slot` wraps it for a PJIT slot; docs/buffee/BUFFEE_MAP.md).   `make buffee-hello` stops at the ELF.   Tests: tests/buffee/.
BUFFEE_TESTS = buffee_chips buffee_floppy buffee_fc buffee_weight buffee_shotgun buffee_cia4 buffee_top buffee_endian buffee_hello \
	buffee_boot buffee_fried buffee_blit buffee_bus buffee_reroll buffee_speed buffee_peekrom buffee_smc buffee_abort buffee_regtest \
	buffee_blitdur buffee_chipfull buffee_crumbs buffee_kspeed buffee_gpreset buffee_boardkind buffee_minimigcfg buffee_mouse buffee_ide buffee_audio buffee_probe buffee_busdma buffee_slot2 buffee_hang

$(patsubst %,$(BBB)/%.elf,$(BUFFEE_TESTS)): $(BBB)/%.elf: $(BO)/tests/%.o $(BUFFEE_OBJS) platform/buffee/pjit_dram.ld
	$(CC) $(BBB_CFLAGS) $(BBB_LDFLAGS) -T platform/buffee/pjit_dram.ld $(BUFFEE_OBJS) $(MOVE_OBJS_$*) $< -o $@ -lgcc

	$(OBJDUMP) -d $@ > $(BBB)/$*.lst

$(BUNDLES)/%.lzt: $(BBB)/%.elf | $(BUNDLES)
	python3 tools/pack/lzt_elf.py $< $@ --image

buffee-%: $(BBB)/buffee_%.elf
	@ls -l $<
bundle-%: $(BUNDLES)/buffee_%.lzt
	@ls -l $<

# ---- the Cortex-A8 core model ----------------------------------------------------------------------------------------------------
# QEMU's A15 accepts udiv / sdiv the Cortex-A8 cannot execute.  These smoke tests are built for the A8 (the BeagleBone objects) and run
# on QEMU's realview-pb-a8 model with the board glue of platform/qemu_a8.  Not every test can: the interrupt and timer tests need the GIC.
A8DIR = $(BUILD)/a8
A8_TESTS = smoke_run smoke_run_dr smoke_xmodes_interp smoke_xmodes_dr smoke_exception_interp smoke_exception_dr smoke_control_interp \
	smoke_control_dr smoke_alias_interp smoke_alias_dr smoke_index smoke_index_dr smoke_links smoke_rts smoke_bcd_exec \
	smoke_mul_exec smoke_ea_addr_exec smoke_ea_alu_interp smoke_ea_alu_dr smoke_div
A8_GLUE_FLAGS = -mcpu=cortex-a8 -marm -ffreestanding -nostdlib -g -Ipjit -Iplatform -I$(GEN) -Wa,--defsym,PJIT_A8=1 -Wa,--defsym,PJIT_A8_HZ=1000000000
A8_GLUE = $(A8DIR)/boot.o $(A8DIR)/semi.o $(A8DIR)/console.o $(A8DIR)/irq.o
$(A8DIR)/boot.o: platform/qemu_virt/boot.S | $(A8DIR)
	$(CC) $(A8_GLUE_FLAGS) -c $< -o $@
$(A8DIR)/semi.o: platform/qemu_virt/semihost_exit.c | $(A8DIR)
	$(CC) $(A8_GLUE_FLAGS) -O1 -c $< -o $@
$(A8DIR)/console.o: platform/qemu_a8/console_uart.c | $(A8DIR)
	$(CC) $(A8_GLUE_FLAGS) -O1 -c $< -o $@
$(A8DIR)/irq.o: platform/qemu_a8/irq_stub.c | $(A8DIR)
	$(CC) $(A8_GLUE_FLAGS) -O1 -c $< -o $@
$(A8DIR):
	@mkdir -p $@
$(A8DIR)/%.elf: $(BO)/tests/%.o $(BBB_CORE_OBJS) $(BBB_TABLE_OBJS) $(A8_GLUE) platform/qemu_a8/a8.ld
	$(CC) -mcpu=cortex-a8 -marm -nostdlib -Wl,--build-id=none -T platform/qemu_a8/a8.ld $(BBB_CORE_OBJS) $(BBB_TABLE_OBJS) $(A8_GLUE) $< -o $@ -lgcc
a8-test: toolchain-check $(patsubst %,$(A8DIR)/%.elf,$(A8_TESTS))
	@bash tests/run_a8.sh $(A8DIR) $(A8_TESTS)

# ---- the runtime (bootloader/), the staged boot's second stage ------------------------------------------------------------------
# Two images of the same source: asn (the one to flash) and asn_cal (also prints the clock-phase calibration). Output: build/bootloader/<BL>/bootloader.bin, and
# runtime.slot, the slot image (`make runtime-slot`: what XMODEM sends into runtime slot 1 and the JTAG installer stores).
# Steps: the GreenPAK register image (tools/buffee/gen_asn_image.py -> bootloader/greenpak/asn_image.h), the PRU firmware (pru-gcc -> bootloader/src/pru_*.c),
# then bootloader/makefile.   docs/getting-started.md says where to get pru-gcc.
BL ?= asn
# the release, in the boot banners
BL_VERSION ?= 1.1.1
# the interface version between the runtime and PJIT (bootloader/inc/stage.h): a runtime's slot header names its own, a PJIT slot's the one it needs
RT_IFACE := $(shell sed -n 's/^\#define RT_IFACE *\([0-9]*\)u.*/\1/p' bootloader/inc/stage.h)
BL_DEFS_asn =
BL_DEFS_asn_cal = -DASN_CAL_DIAG
BL_DIR = build/bootloader/$(BL)
PRU_GCC_ROOT ?= $(HOME)/Dev/pru-toolchain/install

build/bootloader/asn_image.stamp: tools/buffee/gen_asn_image.py bootloader/greenpak/buffee4.hex
	@mkdir -p build/bootloader
	python3 tools/buffee/gen_asn_image.py > /dev/null
	@touch $@

build/bootloader/pru.stamp: bootloader/pru/main_gp4.c tools/buffee/pru_gcc.sh
	@mkdir -p build/bootloader
	@if [ -x $(PRU_GCC_ROOT)/bin/pru-gcc ] || command -v pru-gcc >/dev/null 2>&1; then \
	    PRU_GCC_ROOT=$(PRU_GCC_ROOT) tools/buffee/pru_gcc.sh bootloader main_gp4.c; \
	elif [ -f bootloader/src/pru_text.c ] && [ -f bootloader/src/pru_data.c ]; then \
	    echo "pru-gcc not found: using the PRU firmware already generated in bootloader/src/pru_*.c"; \
	else echo "error: pru-gcc not found and no generated PRU firmware (docs/getting-started.md, 'Toolchain')"; exit 1; fi
	@touch $@

$(BL_DIR)/bootloader.bin: FORCE build/bootloader/asn_image.stamp build/bootloader/pru.stamp
	$(MAKE) -C bootloader OUTDIR=$(abspath build/bootloader) BUILD=$(BL) VERSION=$(BL_VERSION) DEFS="$(BL_DEFS_$(BL))" -j$(JOBS)
	@ls -l $@

bootloader: $(BL_DIR)/bootloader.bin

# the move from 1.1 (platform/buffee/move11.c): the Kickstart bundle carries the bootloader and the runtime, and installs them when 1.1's bootloader starts it.
# The bundle then has to fit 1.1's PJIT slots (448 KB with their header page): `make firmware` checks it.
MOVE_OBJS_buffee_boot = $(BO)/platform/buffee/move11.o $(BO)/platform/buffee/move_images.o
$(BBB)/buffee_boot.elf: $(MOVE_OBJS_buffee_boot)
$(BO)/platform/buffee/move_images.o: platform/buffee/move_images.S build/miniboot/miniboot.bin $(BL_DIR)/runtime.slot $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_ASFLAGS) '-DMOVE_BOOT="$(abspath build/miniboot/miniboot.bin)"' '-DMOVE_RT="$(abspath $(BL_DIR)/runtime.slot)"' -c $< -o $@
$(BO)/platform/buffee/move11.o: platform/buffee/move11.c $(BBB_STAMP)
	@mkdir -p $(dir $@)
	$(CC) $(BBB_CFLAGS) -MMD -MP -c $< -o $@

$(BL_DIR)/runtime.slot: $(BL_DIR)/bootloader.bin tools/buffee/mkslot.py
	python3 tools/buffee/mkslot.py --kind runtime --iface $(RT_IFACE) --build "runtime $(MB_BUILD)" $< $@
runtime-slot: $(BL_DIR)/runtime.slot

# a PJIT bundle as a slot image (`make build/<variant>/buffee/<name>.slot`): what XMODEM sends into PJIT slot 1
%.slot: %.lzt tools/buffee/mkslot.py
	python3 tools/buffee/mkslot.py --kind pjit --iface $(RT_IFACE) --build "PJIT $(MB_BUILD)" $< $@

# ---- make firmware ----------------------------------------------------------------------------------------------------------------
# What goes on a board (docs/buffee/BOOT_STAGES.md): the bootloader (flash offset 0), the runtime's slot image (runtime slot 1) and the standard Kickstart bundle's
# slot image (PJIT slot 1): the interpreter, slot cache and blocks, the Amiga window, the pace governor at 100% of a 68000, RAM code translated where the platform's
# map says.   -> build/firmware/{miniboot.bin,runtime.slot,buffee_boot.slot}, with the installers next to them: tools/buffee/install.py over the UART
# (docs/getting-started.md), buffee_jtag.py over JTAG (docs/getting-started-jtag.md). `make firmware-zip` packs them with the `buffee` floppy (make adf), the two
# bring-up guides, the release notes and the licence notices.
FIRMWARE_CEXTRA = -DCLEAN -DPACE=100
FIRMWARE_ASX    = -Wa,--defsym,PJIT_PACE=1
FIRMWARE_TOOLS  = tools/buffee/install.py tools/buffee/frame.py tools/buffee/uart.py tools/buffee/buffee_jtag.py
firmware: miniboot runtime-slot
	$(MAKE) VARIANT=fw BLK_CEXTRA='$(FIRMWARE_CEXTRA)' ASX='$(FIRMWARE_ASX)' bundle-boot build/fw/buffee/buffee_boot.slot
	@python3 -c "import os,sys; n = os.path.getsize('build/fw/buffee/buffee_boot.lzt'); sys.exit('the bundle is %d bytes: over the 458496 of a 1.1 PJIT slot, which the move from 1.1 needs' % n if n > 458496 else 0)"
	@rm -rf build/firmware && mkdir -p build/firmware
	cp build/miniboot/miniboot.bin $(BL_DIR)/runtime.slot build/fw/buffee/buffee_boot.slot build/fw/buffee/buffee_boot.lzt $(FIRMWARE_TOOLS) build/firmware/
	@ls -l build/firmware

FIRMWARE_ZIP = build/firmware/buffee-firmware.zip
firmware-zip: firmware adf
	rm -rf build/firmware/zip $(FIRMWARE_ZIP)
	mkdir -p build/firmware/zip/buffee-firmware
	cd build/firmware && cp miniboot.bin runtime.slot buffee_boot.slot buffee_boot.lzt $(notdir $(FIRMWARE_TOOLS)) zip/buffee-firmware/
	cp build/amiga/buffee.adf RELEASE_NOTES.md LICENSE NOTICE build/firmware/zip/buffee-firmware/
	cp -R LICENSES build/firmware/zip/buffee-firmware/
	cp docs/getting-started-jtag.md docs/getting-started.md build/firmware/zip/buffee-firmware/
	cd build/firmware/zip && zip -qr ../buffee-firmware.zip buffee-firmware
	@unzip -l $(FIRMWARE_ZIP)

.PHONY: bbb-all bootloader runtime-slot firmware firmware-zip a8-test
