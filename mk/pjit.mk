# ======================================================================================================================================
#  The translator core: what every image links and the switches that shape it.     Included by the top-level Makefile, first.
# ======================================================================================================================================

# ---- sources ---------------------------------------------------------------------------------------------------------------------
# The static tables (DT, OT, DRSR, ...) are $(GEN)/tables.s, written by tools/gen (mk/gen.mk) and assembled per platform.
# The interpreter, the slot cache and the blocks in one image: the slot cache first, hot code promoted to blocks (docs/design/TIERING.md).
PJIT_C_SRCS = pjit/cache.c pjit/pjit.c pjit/blkstate.c pjit/natfeat.c pjit/bcache.c pjit/blksched.c pjit/blktrans.c pjit/slotfill.c
PJIT_S_SRCS = pjit/handle_bcd.s pjit/handle_divw.s pjit/handle_movem.s pjit/handle_movem_r4.s pjit/handle_roxd.s pjit/runtime.s pjit/runtime_dr.s pjit/lzt.s \
              pjit/blk.s pjit/tier.s

PLATFORM_SRCS     = platform/pjit_libc.c platform/mmu_stub.c platform/arm_cache.c
PLATFORM_ASM_SRCS = platform/cp15.S platform/mem_be.S platform/timer.S platform/bogo_delay.S platform/divide.S

# ---- flags -----------------------------------------------------------------------------------------------------------------------
# -ffreestanding / -nostdlib: there is no libc (platform/pjit_libc.*) and the translator assumes no host OS.
# The translator's C (pjit/) is optimised harder than the platform and test code around it: it runs on every translation.
PJIT_COPT = -O2 $(BLK_C_OPTS)
# and per file, PJIT_COPT_<name>: the slot fill's switches stay compare chains (a table jump is predicted by its last target alone on the A8)
PJIT_COPT_slotfill = -fno-jump-tables
INCLUDES = -Ipjit -Iplatform -Itests/include -Itests/data -Itests/qemu -Itests/bbb -Itests/buffee
# the block runtime's switches: the translator's (C) and the router's (pjit/blk.s, as symbols)
BLK_C_OPTS   = -DPJIT_BLK_SCHED_MAX=$(BLK_SCHED_MAX) -DPJIT_BLK_SCHED_MIN=$(BLK_SCHED_MIN) -DPJIT_BLK_SCHED_LOG=$(BLK_SCHED_LOG) -DPJIT_BLK_PROF=$(BLK_PROF) \
               -DPJIT_BC_ALIGN=$(BLK_ALIGN) -DPJIT_TIER_T=$(TIER_T)
BLK_ASM_OPTS = -Wa,--defsym,PJIT_BLK_PROF=$(BLK_PROF)
CORE_ASM = -Wa,--defsym,PJIT_TIER_T=$(TIER_T) $(TIER_EXTRA) $(BLK_ASM_OPTS)
# Buffee payloads (FC=1): the function-code GPIO, the IPL GPIO the interrupt path re-reads, the exception log, and RESET ending the run (the platform pulses the line)
# GPIO2 at the address the platform maps it to (BUFFEE_IO(0x481AC000), platform/buffee/buffee.h; tools/gen/emitters/sr.py has it too); its DATAIN register holds IPL2-0
# (a comma inside $(if ...) would split its arguments: the switches live in a variable)
FC_ASM   = -Wa,--defsym,PJIT_GPIO2=0x1C6AC000 -Wa,--defsym,PJIT_IPL_GPIO=0x1C6AC138 -Wa,--defsym,PJIT_DLOG=1 -Wa,--defsym,PJIT_FC=1 -Wa,--defsym,PJIT_RESET_EXIT=1
BUFFEE_ASM = $(if $(filter 1,$(FC_KNOB)),$(FC_ASM))

# BE=1: big-endian C and data with code little-endian in memory (a BE8 link); PJIT_BE drops what only a little-endian build needs (pjit/byteorder.inc)
BE_AS = -mbig-endian -Wa,--defsym,PJIT_BE=1
BE_LD = -Wl,--be8
ENDIAN_C  = $(if $(filter 1,$(BE)),-mbig-endian)
ENDIAN_AS = $(if $(filter 1,$(BE)),$(BE_AS))
ENDIAN_LD = $(if $(filter 1,$(BE)),$(BE_LD))

LDFLAGS = -nostdlib -Wl,--build-id=none $(ENDIAN_LD)

# after each link of a big-endian image: it holds one SETEND, the start-up's (tools/pack/setends.py); SETENDS_<image> where a test has more (bbb_micro measures a pair, eight
# times over; bbb_lzt holds another image, its start-up included, as packed data, where its SETEND may or may not land on a word boundary)
SETENDS_bbb_micro = 17
SETENDS_bbb_lzt = 1-2
SETEND_CHECK = $(if $(filter 1,$(BE)),$(PY) tools/pack/setends.py $@ $(or $(SETENDS_$*),1) || { rm -f $@; exit 1; })

# $(call stamp,<file>,<text>): write <file> only when its contents change, so whatever depends on it is rebuilt only then.
# (FORCE makes the recipe run every time; the unchanged mtime tells make nothing happened.)
define stamp
	@echo '$(2)' | cmp -s - $(1) || echo '$(2)' > $(1)
endef

# ---- flag stamps -----------------------------------------------------------------------------------------------------------------
# make does not see -D flags: each object family depends on a file that holds its flags and is rewritten only when they change.
QEMU_STAMP = $(BUILD)/.qemu.flags
BBB_STAMP  = $(BUILD)/.bbb.flags
$(BUILD):
	@mkdir -p $@
