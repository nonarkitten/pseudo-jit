/// @file buffee.c
/// @brief Buffee platform (OSD335x on an Amiga): the PJIT payload that the bootloader (bootloader/) unpacks into DRAM and calls. Same API as the BeagleBone's bbb.c so the
///        bbb_* tests run unchanged, but nothing here assumes U-Boot: the bootloader has already brought up the clocks, DDR, UART0, the GPMC, the PRU and the GreenPAK.
///        What this file adds: our own page table (the Amiga window, guest DRAM at 0x08000000, caches on), the console on UART0, the cycle counter, and the Amiga's
///        interrupt lines (IPL2..0, RESET, HALT) behind pjit_platform_irq(). boot.S (platform/beaglebone/boot.S) saves the bootloader's CPU state and hands it back at the end.
#include <stdint.h>
#include "bbb.h"
#include "cp15.h"
#include "pjit_libc.h"
#include "buffee.h"
#include "pjit.h"
#include "mem_be.h"
#include "blk.h"
#include "control.h"
#include "buffee_cmd.h"
#include "window.h"
#include "handoff.h"

#define REG32(a)        (*(volatile uint32_t *)(a))
#define UART0_BASE      BUFFEE_IO(0x44E09000u)
#define UART0_THR       REG32(UART0_BASE + 0x00)
#define UART0_SSR       REG32(UART0_BASE + 0x44)        // bit 0: TX FIFO full

// ---- console: the bootloader left UART0 at 115200 8N1 -----------------------------------------------------------------------------
void pjit_console_putc(char c)
{
    if (c == '\n') pjit_console_putc('\r');
    for (uint32_t spin = 0; (UART0_SSR & 1) && spin < 2000000; spin++) { }
    UART0_THR = (uint8_t)c;
}

void bbb_led(uint32_t mask) { (void)mask; }

// ---- performance monitor -----------------------------------------------------------------------------------------------------
#ifdef PMU_CACHE
// The cache study (-DPMU_CACHE=1 or 2): the four counters count these events whatever the caller asks for, and the exit report gives their totals since the start
// (64-bit, added up at every interrupt: one comes far more often than a 32-bit counter wraps).
//   1: L2 accesses (0x43), L2 cacheable misses (0x44), L1D refills (0x03), L1I refills (0x01);  2: L1I accesses (0x50), L1I refills, L1D accesses (0x04), L1D refills;
//   3: L2 accesses, L2 misses, AXI read and write data transfers (0x45, 0x46: what leaves the core, to the DDR or the Amiga's bus)
static const uint8_t pmu_cache_ev[3][4] = { { 0x43, 0x44, 0x03, 0x01 }, { 0x50, 0x01, 0x04, 0x03 }, { 0x43, 0x44, 0x45, 0x46 } };
static const char *const pmu_cache_name[3][4] = { { "L2 accesses", "L2 misses", "L1D refills", "L1I refills" }, { "L1I accesses", "L1I refills", "L1D accesses", "L1D refills" },
                                                  { "L2 accesses", "L2 misses", "AXI reads", "AXI writes" } };
static uint64_t pmu_sum[5];
static uint32_t pmu_last[5];
uint32_t bbb_pmu_cycles(void);
uint32_t bbb_pmu_event(int n);
static void pmu_accumulate(void)
{
    uint32_t v[5];
    for (int n = 0; n < 4; n++) v[n] = bbb_pmu_event(n);
    v[4] = bbb_pmu_cycles();
    for (int n = 0; n < 5; n++) { pmu_sum[n] += v[n] - pmu_last[n]; pmu_last[n] = v[n]; }
}
#endif
void bbb_pmu_start(const uint8_t events[4])
{
    uint32_t v;
#ifdef PMU_CACHE
    events = pmu_cache_ev[PMU_CACHE - 1];
    for (int n = 0; n < 5; n++) { pmu_sum[n] = 0; pmu_last[n] = 0; }
#endif
    __asm__ volatile ("mrc p15, 0, %0, c9, c12, 0" : "=r"(v));
    v |= 1u | 2u | 4u;
    v &= ~(1u << 3);
    __asm__ volatile ("mcr p15, 0, %0, c9, c12, 0" :: "r"(v));
    for (int n = 0; n < 4; n++) {
        __asm__ volatile ("mcr p15, 0, %0, c9, c12, 5" :: "r"(n));
        __asm__ volatile ("mcr p15, 0, %0, c9, c13, 1" :: "r"((uint32_t)events[n]));
    }
    __asm__ volatile ("mcr p15, 0, %0, c9, c12, 1" :: "r"(0x8000000Fu));
}
uint32_t bbb_pmu_cycles(void) { uint32_t v; __asm__ volatile ("mrc p15, 0, %0, c9, c13, 0" : "=r"(v)); return v; }
uint32_t bbb_pmu_event(int n)
{
    uint32_t v;
    __asm__ volatile ("mcr p15, 0, %0, c9, c12, 5" :: "r"(n));
    __asm__ volatile ("mrc p15, 0, %0, c9, c13, 2" : "=r"(v));
    return v;
}

// ---- MMU: 1 MB sections ---------------------------------------------------------------------------------------------------------
// The guest's address is the ARM's virtual address: the guest's code loads and stores through it directly.
// virtual 0x00000000-0x00FFFFFF   the Amiga's 16 MB address space: the GPMC window (physical 0x02000000), device memory (a halfword-wide bus: 16-bit accesses only), execute-never
// guest RAM regions (EEPROM: up to four, 1 MB aligned, power-of-two sizes; default 128 MB at $08000000 where Kickstart 3.1 looks for fast RAM): sections backed by consecutive megabytes of the
//                                 DDR from physical 0x80000000, cached, execute-never; code in them is translated (smc_xlat); see smc_regions_init(). With 24 address lines (always) every
//                                 further 16 MB repeats the first, as on a 68000.
// virtual 0x1B000000-0x1FFFFFFF   the platform's own megabytes (buffee.h): the bus alias, the peripherals, the custom-chip alias, the write-detection tables and the top of the DDR; only
//                                 the PJIT image, its bss and the slot cache are executable. The only holes in the repetition.
// boot.S enters through a bridge table (the bootloader's mapping plus the platform's megabytes) and leaves through it; mmu_init() replaces it with this one.
static uint32_t pagetable[4096] __attribute__((aligned(16384)));
#define SEC_DEVICE   0x0C06u            // AP=11, B=1
#define SEC_XN       0x0010u            // execute never: no instruction fetch, not even a speculative one (ARMv7 may fetch speculatively from Device memory without it),
                                        // so the core never starts a read of the Amiga's bus that the program did not ask for
#define SEC_DDR      0x1C0Eu            // TEX=001 C=1 B=1 (write-back, write-allocate)
#define SEC_GUEST    (SEC_DDR | SEC_XN) // DDR the guest sees: its code is 68K code, never run by the ARM
#define PAGE_GUEST   0x7Fu              // the same as a small page: TEX 1, C, B, AP 3, XN
#define BOOT_VERBOSE 1u                 // bootinfo boot_flags: the boot report is on
#define BOOT_NOSWAP  8u                 // bootinfo boot_flags (bootloader/inc/config.h): the board has no byte swapper
#define BOOT_RAMRUN  16u                // bootinfo boot_flags: a bundle run once from RAM (the RN frame), not a slot's
#define BUS_DOMAIN   (1u << 5)          // section descriptor domain 1: the Amiga's address space on a board without the byte swapper
#define DOMAIN_MASK  0x1E0u
#define DACR_NOSWAP  0x00000001u        // domain 0 client, every other domain no access: an access in domain 1 is a domain fault
#define BUS_ALIAS    BUFFEE_BUS_ALIAS   // the GPMC window in domain 0: how the emulation of a trapped access reaches the bus
extern char Entry[], _stack_top[], __bss_start[], __bss_end[];
_Static_assert(BUFFEE_IO(0x481AC000u) == 0x1C6AC000u, "GPIO2's address is also written in mk/pjit.mk (PJIT_GPIO2, PJIT_IPL_GPIO) and tools/gen/emitters/sr.py (_fc_sync)");   // the linker script: the image and its bss (all executable: the block ring is in the bss)

// A board without the byte-swapper board meets the Amiga's data lines straight (bootloader/hal/amiga.c). Its sections of the Amiga's address space are then in domain 1,
// where every access faults and buffee_bus_emulate() performs it with the bytes in the Amiga's order.
int buffee_noswap;
int buffee_verbose = 1;
uint32_t buffee_bus_traps, buffee_bus_traps_c;     // accesses emulated: all of them (the fast path in boot.S counts too), and those buffee_bus_emulate() did
static struct { uint32_t ins, psr, n; } bus_c_forms[32];   // the instruction words that came to buffee_bus_emulate() (with SPSR's E and mode bits): when full, a new one replaces the rarest
uint32_t buffee_bus_align;                                  // of them, alignment faults (a word or long at an address the ARM does not allow)
static uint32_t sec_bus = SEC_DEVICE | SEC_XN;   // the descriptor bits of a section of the Amiga's address space
#define WL_VA        0x1D000000u        // WTRACE's ring (below): 12 MB between the write-detection tables and the DDR mapping
static uint32_t ddr_lo, trk_pa, trk_mb;          // the lowest megabyte of the DDR mapping; the write-detection tables' physical address and megabytes

// An image whose bss lies below the top 17 MB (bench_dram.ld) maps the DDR from the bridge table's lowest megabyte: the benchmarks run translated code on made-up register
// contents, and their stray stores through pointers made of their own bytes (0x1D1D1D00) land in the DDR, as they did when the whole DDR was mapped one to one.
static inline uint32_t ddr_low(void) { return (uint32_t)__bss_start < BUFFEE_DDR_VA ? (uint32_t)BUFFEE_BRIDGE_DDR << 20 : BUFFEE_DDR_VA; }
uint32_t buffee_pa(const volatile void *p)
{
    uint32_t va = (uint32_t)p;
    if (va >= ddr_low() && va < 0x20000000u) return va + BUFFEE_DDR_SHIFT;
    if (va >= BUFFEE_TRK_VA && va - BUFFEE_TRK_VA < (trk_mb << 20)) return trk_pa + (va - BUFFEE_TRK_VA);
    return 0;
}
static uint32_t *trk_va(uint32_t pa) { return (uint32_t *)(BUFFEE_TRK_VA + (pa - trk_pa)); }
static int code_section(uint32_t s)              // a megabyte of the platform's DDR mapping that holds ARM code: the image, its bss, the slot cache
{
    uint32_t c = (BUFFEE_CACHE_TOP - DR_CACHE_BYTES) >> 20;
    return (s >= (uint32_t)Entry >> 20 && s <= ((uint32_t)_stack_top - 1) >> 20) || (s >= (uint32_t)__bss_start >> 20 && s <= ((uint32_t)__bss_end - 1) >> 20)
        || (s >= c && s < BUFFEE_CACHE_TOP >> 20);
}

static uint32_t window_l2tab[256] __attribute__((aligned(1024)));   // the platform window's pages (miniboot/window.c)
static void smc_regions_init(void);
static void smc_clear(void);
static void smc_xlat_rom(int on);
static void smc_xlat_low(int on);
static void mmu_init(void)
{
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;

    buffee_noswap = *(const volatile uint32_t *)bi == 0x544F4F42u && (bi[9] & BOOT_NOSWAP);
#ifdef CLEAN
    buffee_verbose = *(const volatile uint32_t *)bi != 0x544F4F42u || (bi[9] & BOOT_VERBOSE);   // a quiet boot reaches the guest sooner: the console runs at 115200 baud
#endif
    if (buffee_noswap) sec_bus = SEC_DEVICE | SEC_XN | BUS_DOMAIN;
    for (uint32_t i = 0; i < 4096; i++) pagetable[i] = 0;
    for (uint32_t i = 0x000; i < 0x020; i++) pagetable[i] = (((i & 0xF) | 0x020) << 20) | sec_bus;   // 0x01000000-0x01FFFFFF wraps onto the first 16 MB: a 68000 has 24 address lines
    for (uint32_t i = 0; i < 16; i++) pagetable[(BUS_ALIAS >> 20) + i] = ((0x020 + i) << 20) | SEC_DEVICE | SEC_XN;
    static const uint16_t io[] = { BUFFEE_IO_SECTIONS };
    for (unsigned k = 0; k < sizeof io / sizeof io[0]; k++) pagetable[(BUFFEE_IO_VA >> 20) + k] = ((uint32_t)io[k] << 20) | SEC_DEVICE | SEC_XN;
    ddr_lo = ddr_low() >> 20;
    for (uint32_t s = ddr_lo; s < 0x200; s++) pagetable[s] = ((s << 20) + BUFFEE_DDR_SHIFT) | SEC_DDR | (code_section(s) ? 0 : SEC_XN);
    window_l2(window_l2tab);                                              // the platform window over the DDR's top megabyte, which nothing of PJIT's uses
    pagetable[WINDOW_VA >> 20] = WINDOW_L1(buffee_pa(window_l2tab));
#ifdef WTRACE
    for (uint32_t k = 0; k < 12; k++) pagetable[(WL_VA >> 20) + k] = (0x92000000u + (k << 20)) | SEC_DDR | SEC_XN;
#endif
    smc_regions_init();                                                   // the guest RAM regions (EEPROM via the bootloader), the translate map and the code-tracking tables
    // The switch, with the MMU on: the bridge table that boot.S entered through maps the platform's megabytes as this one does, so the code and the stack stay where they are.
    CP15DCacheCleanFlush();
    CP15Ttb0Set(buffee_pa(pagetable));
    CP15TtbCtlTtb0Config();
    CP15DomainAccessClientSet();
    if (buffee_noswap) __asm__ volatile ("mcr p15, 0, %0, c3, c0, 0\n isb" :: "r"(DACR_NOSWAP) : "memory");
    CP15TlbInvalidate();
    CP15ICacheFlush();
    CP15BranchPredictorInvalidate();
    __asm__ volatile ("dsb sy\n isb" ::: "memory");
    CP15ICacheEnable();
    CP15DCacheEnable();
    CP15BranchPredictionEnable();
    smc_clear();                                                          // (the guest's low RAM and the tables are only mapped from here on)
}

/// Guest address 0..0xFFFFF is the 1 MB-aligned RAM at `addr` (the vectors and a low image): one of the platform's own addresses (a static array), or a physical one.
/// The cache is cleaned first so the table walk sees the new entry.
void bbb_map_low(uint32_t addr)
{
    uint32_t phys = buffee_pa((const void *)addr) ? buffee_pa((const void *)addr) : addr;
    pagetable[0] = pagetable[0x10] = (phys & 0xFFF00000u) | SEC_GUEST;
    smc_xlat_low(1);
    CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0], 4); CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0x10], 4);
    CP15TlbInvalidate();
    CP15BranchPredictorInvalidate();
}

/// MapROM: copies the Kickstart ROM (512 KB at $F80000, read through the GPMC window, halfword by halfword: 1.8 MB/s) into the DDR at BUFFEE_MAPROM_PHYS and maps the guest's
/// 1 MB section $F00000-$FFFFFF onto it (the half below the ROM reads 0xFF, as an empty bus mostly does). Guest reads of the ROM then run at DRAM speed and do not occupy the
/// Amiga's bus. Returns the sum of the ROM's 16-bit words as read (a check for the caller). `size` is 0x40000 / 0x80000 (a 256 KB ROM is mirrored in the 512 KB).
/* ---- the resident tag that adds our RAM regions to exec's memory list --------------------------------------------------------------------------
   Kickstart 3.1's coldstart scan (F80E42) walks $F80000-$FFFFFF and $F00000-$F7FFFF for RomTags (checked once with a ROM scanner against the 40.63 image). The lower half of the MapROM
   megabyte is ours, so a RomTag there is found without touching the Kickstart image. Its init (COLDSTART, priority 106: after expansion.library has configured the real boards, before
   'diag init') is 68K code that calls exec AddMemList for each accepted region from the table that follows it. Regions at the A500's slow RAM ($C00000-$DFFFFF) are left to exec's own probe.
   A region whose last byte exec already knows (TypeOfMem) is not added again: a RAM board on the bus that autoconfigured at the same addresses (a Kipper2k's 8 MB at $200000) is then
   the board's DRAM in the guest's eyes, and exec keeps the one entry it made for it while expansion.library ran (ExecBase moves there, as onto any early fast RAM). */
static struct { uint32_t base, size; } buffee_rg[4];
static unsigned buffee_nrg;
static void buffee_install_tag(void)
{
    uint8_t *t = (uint8_t *)BUFFEE_MAPROM + 0x100;                               // guest $F00100
    const uint32_t G = 0xF00100u;
    uint8_t *q = t;
#define B(v) (*q++ = (uint8_t)(v))
#define W(v) (B((v) >> 8), B(v))
#define L(v) (W((v) >> 16), W(v))
    static const char nm[] = "buffee.ram", id[] = "buffee.ram 1.0 (Buffee memory regions)";
    uint32_t nm_o = 26, id_o = nm_o + sizeof nm, code_o = (id_o + sizeof id + 1) & ~1u, tab_o = code_o + 62, end_o = tab_o + 12 * 5;
    W(0x4AFC); L(G); L(G + end_o); B(0x01); B(1); B(0); B(106); L(G + nm_o); L(G + id_o); L(G + code_o);
    for (unsigned i = 0; i < sizeof nm; i++) B(nm[i]);
    for (unsigned i = 0; i < sizeof id; i++) B(id[i]);
    while ((unsigned)(q - t) < code_o) B(0);
    W(0x48E7); W(0x2020);                                                          // movem.l d2/a2,-(a7)
    W(0x45FA); W(tab_o - (code_o + 6));                                            // lea tab(pc),a2
    W(0x202A); W(4);                                                               // l: move.l 4(a2),d0   (size; 0 ends)
    W(0x6728);                                                                     //    beq.s done
    W(0x2252);                                                                     //    movea.l (a2),a1
    W(0xD3C0);                                                                     //    adda.l d0,a1
    W(0x5389);                                                                     //    subq.l #1,a1      (the region's last byte: a MemHeader at the base is not in its own range)
    W(0x4EAE); W(0xFDEA);                                                          //    jsr -534(a6)      TypeOfMem
    W(0x4A80);                                                                     //    tst.l d0
    W(0x6614);                                                                     //    bne.s next        (exec has memory there already)
    W(0x222A); W(8);                                                               //    move.l 8(a2),d1   (attributes)
    W(0x202A); W(4);                                                               //    move.l 4(a2),d0   (size)
    W(0x7400);                                                                     //    moveq #0,d2       (priority)
    W(0x2052);                                                                     //    movea.l (a2),a0   (base)
    W(0x43FA); W(nm_o - (code_o + 42));                                            //    lea name(pc),a1
    W(0x4EAE); W(0xFD96);                                                          //    jsr -618(a6)      AddMemList
    W(0x45EA); W(12);                                                              // next: lea 12(a2),a2
    W(0x60D2);                                                                     //    bra.s l
    W(0x4CDF); W(0x0404);                                                          // done: movem.l (a7)+,d2/a2
    W(0x7000); W(0x4E75);                                                          //    moveq #0,d0 ; rts
    for (unsigned i = 0; i < buffee_nrg; i++) {
        uint32_t b = buffee_rg[i].base, sz = buffee_rg[i].size;
        L(b); L(sz); L(0x5);                                                                    // MEMF_PUBLIC | MEMF_FAST (no MEMF_24BITDMA: no DMA master can reach this RAM)
    }
    L(0); L(0); L(0);
#undef L
#undef W
#undef B
    CP15DCacheCleanFlushBuff((uint32_t)t, 0x400);
    buffee_info("[TAG] RomTag at $%06X, %u region(s)\n", (unsigned)G, buffee_nrg);
    {   uint8_t *c = (uint8_t *)BUFFEE_MAPROM + (BUFFEE_CMD_AT & 0xFFFFFu);    // the resident `buffee` command (amiga/buffee/resident.S): Kickstart 3.0 and later add it
        for (uint32_t i = 0; i < sizeof buffee_cmd; i++) c[i] = buffee_cmd[i];   // to the Shell's resident list once dos.library is up
        CP15DCacheCleanFlushBuff((uint32_t)c, sizeof buffee_cmd);
    }
}

/* The sealed MapROM megabyte: once the bootloader has staged a Kickstart (MapROM from the flash or a copy of the host's ROM), $F00000-$FFFFFF is read-only for the guest, as a
   ROM is, and a write there is dropped (maprom_drop). A MiniMig's boot program writes its own Kickstart into the ROM area; with MapROM on, ours stays. */
#define PAGE_RO      (1u << 9)             // small or large page descriptor: AP[2], read-only for every mode
#define LARGE_GUEST  0x903Du               // PAGE_GUEST as a 64 KB large page (16 equal entries): TEX 1 in bits 14:12, C, B, AP 3, XN in bit 15
#define CTL_ENTRY    ((BFC_PAGE >> 12) & 0xFFu)    // the control page's entry in the MapROM megabyte's page table
static int maprom_sealed;
uint32_t buffee_rom_writes;                // guest writes dropped there
int buffee_rom_on_bus;                     // MapROM off: $F80000-$FFFFFF is the host's own bus (below: the RomTag's half stays in the DRAM)
static uint32_t rom_l2[256] __attribute__((aligned(1024)));    // that megabyte's page table

uint32_t buffee_maprom(uint32_t size)
{
    volatile uint16_t *src = (volatile uint16_t *)0xF80000u;
    uint16_t *dst = (uint16_t *)(BUFFEE_MAPROM + 0x80000u);
    uint32_t sum = 0;
    // The bootloader may have staged the image already (EEPROM: MapROM from the flash or a copy of the Amiga's ROM; the rest of the megabyte is 0xFF): then only the mapping is left.
    const volatile uint32_t *bi = (const volatile uint32_t *)BUFFEE_BOOTINFO;  // bootinfo_t: magic 'BOOT', ..., byte 10 = rom_staged
    int staged = bi[0] == 0x544F4F42u && ((const volatile uint8_t *)bi)[10] == 1;
    int rom_off = bi[0] == 0x544F4F42u && ((const volatile uint8_t *)bi)[6] == 0;     // byte 6 = maprom_src, 0 = off
    if (staged) {
        for (uint32_t i = 0; i < 0x80000u / 2; i++) sum += __builtin_bswap16(dst[i]);
    } else if (rom_off) {                                                      // nothing copied: the host's ROM area is used where it is
        uint32_t *lo = (uint32_t *)BUFFEE_MAPROM;
        for (uint32_t i = 0; i < 0x80000u / 4; i++) lo[i] = 0xFFFFFFFFu;
    } else {
        for (uint32_t i = 0; i < 0x80000u / 2; i++) {
            uint16_t v = src[i % (size / 2)];
            dst[i] = v; sum += __builtin_bswap16(v);
        }
        uint32_t *lo = (uint32_t *)BUFFEE_MAPROM;
        for (uint32_t i = 0; i < 0x80000u / 4; i++) lo[i] = 0xFFFFFFFFu;
    }
    // $E00000-$EFFFFF (no extension ROM, and Zorro II autoconfig at $E80000): an empty bus reads 0xFF, which expansion.library takes for "no board". The Amiga's own bus floats
    // there on this accelerator (the previous cycle's data comes back: 0x001F, which looked like a board), so the section is a page of 0xFF in the DRAM.
    buffee_install_tag();
#ifdef FFPAGE
    uint32_t *ff = (uint32_t *)(BUFFEE_MAPROM - 0x100000u);
    for (uint32_t i = 0; i < 0x100000u / 4; i++) ff[i] = 0xFFFFFFFFu;
    CP15DCacheCleanFlushBuff(BUFFEE_MAPROM - 0x100000u, 0x100000u);
    pagetable[0x00E] = pagetable[0x01E] = ((BUFFEE_MAPROM_PHYS - 0x100000u) & 0xFFF00000u) | SEC_GUEST;
#else
    pagetable[0x00E] = pagetable[0x01E] = (0x02Eu << 20) | sec_bus;                     // the real bus: a Zorro II board in the machine configures itself here ($E80000); with none the pulled-up bus reads high nibbles of F, as the page of 0xFF did
#endif
    CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0x00E], 4); CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0x01E], 4);
    CP15DCacheCleanFlushBuff(BUFFEE_MAPROM, 0x100000u);
    maprom_sealed = staged;
    buffee_rom_on_bus = rom_off && !staged;
    {   uint8_t *cp = (uint8_t *)BUFFEE_MAPROM + (BFC_PAGE & 0xFFFFFu);         // the control page (control.h): its magic and version, read-only for the guest
        static const uint8_t head[8] = { 'B', 'U', 'F', 'C', BFC_VERSION >> 24, BFC_VERSION >> 16, BFC_VERSION >> 8, BFC_VERSION };
        for (uint32_t i = 0; i < 0x1000u; i++) cp[i] = i < 8 ? head[i] : 0;
        CP15DCacheCleanFlushBuff((uint32_t)cp, 0x1000u);
    }
    if (buffee_rom_on_bus) {
        /* MapROM off: $F80000-$FFFFFF is the host's bus, read and written there (a MiniMig's boot program fills its own ROM area), interpreted and paced like any bus
           code; $F00000-$F7FFFF stays in the DRAM for the RomTag. Small pages: the DRAM half normal cached, the bus half device memory, or on a board without the
           byte swapper no access at all, so that every access there traps into the bus emulation as the rest of the Amiga's space does. */
        for (uint32_t i = 0; i < 256; i++)
            rom_l2[i] = i < 128 ? ((BUFFEE_MAPROM_PHYS + (i << 12)) | PAGE_GUEST) : ((0x02F00000u + (i << 12)) | (buffee_noswap ? 0x07u : 0x37u));
        smc_xlat_rom(0);
    } else {
        /* The megabyte in the DRAM, read-only once a Kickstart is staged: 64 KB pages (as few TLB entries as the ROM's reads need), small ones for the 64 KB that
           holds the control page. */
        for (uint32_t i = 0; i < 256; i++) {
            uint32_t pa = BUFFEE_MAPROM_PHYS + (i << 12), ro = staged ? PAGE_RO : 0;
            rom_l2[i] = (i >> 4) == (CTL_ENTRY >> 4) ? (pa | PAGE_GUEST | ro) : ((pa & ~0xFFFFu) | LARGE_GUEST | ro);
        }
        smc_xlat_rom(1);                                                        // the ROM is translated code (not tracked for writes: it is read-only to the guest)
    }
    rom_l2[CTL_ENTRY] |= PAGE_RO;                                               // a write there is a request (ctl_page_fault)
    CP15DCacheCleanFlushBuff((uint32_t)rom_l2, sizeof rom_l2);
    pagetable[0x00F] = pagetable[0x01F] = (buffee_pa(rom_l2) & ~0x3FFu) | 1u;
    CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0x00F], 4); CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0x01F], 4);
    CP15TlbInvalidate();
    CP15BranchPredictorInvalidate();
    return sum;
}

// ---- the Amiga's interrupt lines --------------------------------------------------------------------------------------------------
// The bootloader's InitIRQ() set up the INTC and the GPIO banks (IPL2..0 on GPIO2_6..8, both edges; RESET GPIO3_16 and HALT GPIO0_13, falling edge). Our vector table
// replaces its IRQ vector, so this is the ISR: pjit_irq_entry calls pjit_platform_irq() in IRQ mode and takes the 68K level it returns.
#define INTC            BUFFEE_IO(0x48200000u)
#define INTC_SIR_IRQ    (INTC + 0x40)
#define INTC_CONTROL    (INTC + 0x48)
#define GPIO0           BUFFEE_IO(0x44E07000u)
#define GPIO2           BUFFEE_IO(0x481AC000u)
#define GPIO3           BUFFEE_IO(0x481AE000u)
#define G_IRQSTATUS0    0x2C
#define G_OE            0x134
#define G_DATAIN        0x138
#define G_CLEARDATAOUT  0x190
#define IPL_MASK        (7u << 6)
#define RESET_BIT       (1u << 16)
#define HALT_BIT        (1u << 13)

uint32_t pjit_flog[1 + 64];                  // runtime.s (PJIT_DLOG): per delivery {sp after the push, new SR, frame words read back}, big-endian; word 0 = byte offset of the next entry
uint32_t pjit_oddpc[11];                                     // runtime.s (PJIT_DLOG): the first address error on an odd PC {PC, A5, A6, A7, SR} (little-endian), then the six longs at A7 (big-endian)
uint32_t pjit_oddvec[9];                                     // runtime.s (PJIT_DLOG): the first and the last delivery whose handler address is odd {vector, entry address, address read, guest PC}, at 0 and 5; the count at 4
uint32_t pjit_xlog[32], pjit_xlog_pos;                        // runtime.s (PJIT_DLOG): the last 16 exceptions that are not interrupts / Supervisor(): (vector, guest PC after the instruction)
uint32_t pjit_dlog[256], pjit_dlog_pos, pjit_dlog_count;      // runtime.s (PJIT_DLOG): a ring of (vector, guest PC) of the exceptions delivered
volatile uint32_t buffee_reset_events, buffee_halt_events, buffee_ipl_events;
volatile uint32_t buffee_reset_pending;

/// The level on IPL2..0 now (active low, GPIO2_6 = IPL2). The three lines settle within a few ns of each other: read until two reads agree.
unsigned buffee_ipl(void)
{
    uint32_t a, b = REG32(GPIO2 + G_DATAIN);
    do { a = b; b = REG32(GPIO2 + G_DATAIN); } while (((a ^ b) & IPL_MASK) != 0);
    b = ~b;
    return ((b >> 6) & 1) << 2 | ((b >> 7) & 1) << 1 | ((b >> 8) & 1);
}

/// What a 68000's RESET instruction does to the bus: RESET (not HALT) low for 124 clocks, 17.5 us at a PAL Amiga's 7.09 MHz, then let go. Counted in cycles of a 1 GHz core, so a
/// slower core clock only makes the pulse longer. The line is open drain and rises on the host's pull-up; the falling edge is the board's own, so the host IRQ stays
/// masked through the pulse and the latched edge is cleared once the line is high again (or after 5 ms, when the host holds it: then it is the host's reset anyway).
void buffee_pulse_reset(void)
{
    uint32_t cpsr, t;

    __asm__ volatile("mrs %0, cpsr\n cpsid i" : "=r"(cpsr) :: "memory");
    REG32(GPIO3 + G_CLEARDATAOUT) = RESET_BIT;
    REG32(GPIO3 + G_OE) &= ~RESET_BIT;
    for (t = bbb_pmu_cycles(); bbb_pmu_cycles() - t < 17500u; ) { }
    REG32(GPIO3 + G_OE) |= RESET_BIT;
    for (t = bbb_pmu_cycles(); !(REG32(GPIO3 + G_DATAIN) & RESET_BIT) && bbb_pmu_cycles() - t < 5000000u; ) { }
    for (t = bbb_pmu_cycles(); bbb_pmu_cycles() - t < 2000u; ) { }                   // the edge detector's own delay
    REG32(GPIO3 + G_IRQSTATUS0) = RESET_BIT;
    __asm__ volatile("dsb\n msr cpsr_c, %0" :: "r"(cpsr) : "memory");
}

/// The lines are a level, not an event: whatever woke us, the answer is the level on the pins now (0 when the source was acknowledged). RESET posts the pseudo level 8: the router
/// ends pjit_run() with 0x100 and the C side restarts the machine. HALT is only counted.
uint32_t buffee_last_pc, buffee_last_r4, sample_stop, sample_verbose; volatile uint32_t buffee_sample_stopped;
static volatile uint32_t sample_period;               // cycles between PC samples (0 = off)
static volatile uint32_t sample_n;
static uint32_t prof_pace, prof_other, prof_slot, prof_blk, prof_mb[17];   // the sampler's tally: where the host was (the pace governor's hook, other host code: the interpreter, C, the
#ifndef PROF_TOP
#define PROF_TOP 64                                                      // (-DPROF_TOP=n: more lines kept, for a layout by heat)
#endif
static struct { uint32_t pc, n; } prof_top[PROF_TOP];                     // runtime; the slot cache; blocks), the guest megabyte behind it (16: above 16 MB), the commonest 64-byte lines of host code outside the caches
extern const char pjit_prefetch_pace[] __attribute__((weak)), pjit_prefetch_poll[] __attribute__((weak));
uint32_t buffee_irq_pc, buffee_irq_r4;                             // the interrupted host PC (set by the stub in boot.S)

/// The guest PC behind a host PC: inside the slot cache the tag of its line and the slot offset give it back (HOST2GUEST in runtime.s); elsewhere the interpreter's.
static uint32_t guest_pc_of(uint32_t host)
{
    uint32_t base = (uint32_t)cpu_state.cache_data;
    if (host - base < DR_CACHE_BYTES) {
        uint32_t off = host - base;
        return ((uint32_t)cpu_state.tags[off >> DR_HL_SHIFT] << DR_TAG_SHIFT) | (off >> DR_G2H_SHIFT);
    }
    return __builtin_bswap32(cpu_state.ipc);
}

/// One sample of the PC sampler into the tally the exit report prints (PROF).
static void prof_note(uint32_t h)
{
    uint32_t base = (uint32_t)cpu_state.cache_data, g, k, low = 0;

    if (h - base < DR_CACHE_BYTES) { prof_slot++; g = guest_pc_of(h); }
    else if (pjit_blk.bc.ring && h - pjit_blk.bc.ring <= pjit_blk.bc.mask) { prof_blk++; return; }
    else {
        if (pjit_prefetch_pace && h - (uint32_t)pjit_prefetch_pace < (uint32_t)(pjit_prefetch_poll - pjit_prefetch_pace)) prof_pace++;
        else prof_other++;
        g = __builtin_bswap32(cpu_state.ipc);
        h &= ~63u;
        for (k = 0; k < PROF_TOP; k++) {
            if (prof_top[k].n && prof_top[k].pc == h) break;
            if (prof_top[k].n < prof_top[low].n) low = k;
        }
        if (k == PROF_TOP) { k = low; prof_top[k].pc = h; }      // (the space-saving count: a newcomer takes the smallest count over, an upper bound of its own)
        prof_top[k].n++;
    }
    prof_mb[(g >> 20) < 16 ? g >> 20 : 16]++;
}

#ifdef FREEZEWATCH
/// The freeze watch (-DFREEZEWATCH=<cycles between ticks>, on the PC sampler's interrupt, which still comes while the guest takes none): more than 200 ms without an exception
/// delivered is a freeze (the pointer stops). Each is kept with the cycle counter where it began (the last delivery) and ended, where the host and the guest were at its first
/// tick, the SR, the level the runtime latched against the IPL pins, and the commonest host PCs while it lasted. A deliverable level on the pins that differs from the latched
/// one while no GPIO edge is waiting is a missed edge, counted on its own; a tick more than three periods after the previous one means the host interrupt was masked that long.
#define FW_FREEZE_CYCLES 200000000u
static struct { uint32_t c_begin, c_end, ticks, host, guest, sr, latched, pins, flag, intena, intreq; } fw_log[8];
static uint32_t fw_n, fw_last_count, fw_last_c, fw_frozen, fw_missed, fw_missed_c, fw_late, fw_late_max, fw_prev_c;
static struct { uint32_t pc, n; } fw_top[8];

static void freeze_tick(uint32_t h)
{
    uint32_t now = bbb_pmu_cycles(), count = pjit_dlog_count, pins = buffee_ipl(), latched = cpu_state.irq_level & 0xFF;
    uint32_t sr = __builtin_bswap16(cpu_state.sr), k, low = 0;

    if (fw_prev_c && now - fw_prev_c > 3u * (FREEZEWATCH)) { fw_late++; if (now - fw_prev_c > fw_late_max) fw_late_max = now - fw_prev_c; }
    fw_prev_c = now;
    if (pins && pins != latched && (pins == 7 || pins > ((sr >> 8) & 7)) && !(REG32(GPIO2 + G_IRQSTATUS0) & IPL_MASK)) { fw_missed++; fw_missed_c = now; }
    if (count != fw_last_count) {
        if (fw_frozen) { fw_log[(fw_n - 1) & 7].c_end = now; fw_frozen = 0; }
        fw_last_count = count;
        fw_last_c = now;
        return;
    }
    if (!fw_frozen && now - fw_last_c > FW_FREEZE_CYCLES) {
        k = fw_n++ & 7;
        fw_frozen = 1;
        fw_log[k].c_begin = fw_last_c; fw_log[k].c_end = 0; fw_log[k].ticks = 0; fw_log[k].host = h; fw_log[k].guest = guest_pc_of(h); fw_log[k].sr = sr;
        fw_log[k].latched = latched; fw_log[k].pins = pins; fw_log[k].flag = cpu_state.irq_flag & 0xFF;
        fw_log[k].intena = buffee_noswap ? 0 : __builtin_bswap16(*(volatile uint16_t *)0xDFF01C);       // (no swapper: the Amiga's space faults in the host's own modes)
        fw_log[k].intreq = buffee_noswap ? 0 : __builtin_bswap16(*(volatile uint16_t *)0xDFF01E);
    }
    if (!fw_frozen) return;
    fw_log[(fw_n - 1) & 7].ticks++;
    for (k = 0; k < 8; k++) {
        if (fw_top[k].n && fw_top[k].pc == h) break;
        if (fw_top[k].n < fw_top[low].n) low = k;
    }
    if (k == 8) { k = low; fw_top[k].pc = h; fw_top[k].n = 0; }
    fw_top[k].n++;
}
#endif

/// Starts the PC sampler: the ARM cycle counter's second event counter overflows every `cycles` and raises INTC line 3; the ISR prints where the guest is.
void buffee_sampler_start(uint32_t cycles)
{
    sample_period = cycles;
    REG32(INTC + 0x88) = 1u << 3;                                                   // MIR_CLEAR0: line 3 (the performance monitor)
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 5" :: "r"(1));
#ifndef PMU_CACHE
    __asm__ volatile("mcr p15, 0, %0, c9, c13, 1" :: "r"(0x11u));                   // counter 1 counts cycles
#endif                                                                              // (the cache study: it keeps its event, so a sample comes every `cycles` L2 misses or L1I refills)
    __asm__ volatile("mcr p15, 0, %0, c9, c13, 2" :: "r"(-cycles));
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 3" :: "r"(0xFFFFFFFFu));
    __asm__ volatile("mcr p15, 0, %0, c9, c14, 1" :: "r"(2));                       // PMINTENSET: counter 1
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 1" :: "r"(2));                       // PMCNTENSET: counter 1 on
}

void bbb_exit(uint32_t code);

// ---- the staged boot (docs/buffee/BOOT_STAGES.md) ---------------------------------------------------------------------------------------
// The runtime names the bootloader's handoff in the boot information. PJIT then maps the platform window (mmu_init), says where in the handoff, sends its IRQ vector to the
// bootloader's entry in the window (which serves the UART and passes every other interrupt on to pjit_irq_entry through irq_next), and runs the heartbeat: DMTimer2 at 4 Hz,
// whose interrupt sets pjit_beat; the routers' polls feed the watchdog (runtime.s, BEAT_POLL). At the third beat fed the slot PJIT came from is marked good. boot.S puts the
// handoff back as the runtime had it when PJIT returns. A bundle run once from RAM (RN: the lab's tests, many of them bare-metal, with IRQs masked and no guest
// to feed it) starts with the watchdog stopped; the first heartbeat, which comes only once guest code runs with IRQs on, starts it again.
#define INT_HEARTBEAT   68u                             // DMTimer2
#define HEARTBEAT_TICKS 6000000u                        // 0.25 s on the 24 MHz crystal
#define TIMER2(off)     REG32(BUFFEE_IO(0x48040000u) + (off))
_Static_assert(BUFFEE_IO(0x48040038u) == 0x1C540038u && BUFFEE_IO(0x482000CCu) == 0x1C7000CCu, "boot.S stops the heartbeat at these addresses");
volatile handoff_t *buffee_handoff;                     // 0: no bootloader in front of the runtime (boot.S reads it at the exit)
static int wdt_held;                                    // the watchdog was stopped for a bundle run from RAM, until the first heartbeat
#define WDT1(off) REG32(BUFFEE_IO(0x44E35000u) + (off))
static void wdt_spr(uint32_t a, uint32_t b) { WDT1(0x48) = a; while (WDT1(0x34)) ; WDT1(0x48) = b; while (WDT1(0x34)) ; }
uint32_t buffee_irq_next_before;                        // the runtime's handler in irq_next, back at the exit
extern uint32_t buffee_irq_target;                      // boot.S: where the IRQ vector goes
extern volatile uint32_t pjit_beat, pjit_beats, pjit_beat_wtgr;
extern void pjit_irq_entry(void);
void ReadSPIBlock(uint32_t addr, void *buffer, uint8_t len);        // the runtime's flash code (bootloader/hal/flash.c), built into the payload
void WriteSPIBlock(uint32_t addr, const void *buffer, uint8_t len);
void ctl_hw_init(void);                                             // control_board.c: the SPI flash and the I2C bus set up for it
int ctl_settings_good(void);                                        // control.c: the settings trial passed
void ctl_frame(uint16_t cmd);                                       // control.c: a frame of the UART service's for the settings

/* The runtime's log (bootloader/src/request.h, log_t), through the window: 'BLOG' and its address are the words at 0x402F0420 of the runtime's image. Every boot
   appends to it and a reset of the board keeps it, so the `buffee` command can show what happened (BFC_LOG). 0 when there is none. */
typedef struct { uint32_t magic, size, head; char buf[]; } rt_log_t;
static volatile rt_log_t *rt_log(void)
{
    const volatile uint32_t *p = (const volatile uint32_t *)(WINDOW_VA + WINDOW_SRAM(0x402F0420u));
    volatile rt_log_t *l;

    if (!buffee_handoff || p[0] != 0x474F4C42u || p[1] < 0x402F0400u || p[1] >= 0x4030C000u - 0x200Cu) return 0;
    l = (volatile rt_log_t *)(WINDOW_VA + WINDOW_SRAM(p[1]));
    return l->magic == 0x474F4C42u && l->size == 0x2000u ? l : 0;
}

/* A line to the console and into the runtime's log. */
static void staged_log(const char *fmt, ...)
{
    char b[160];
    va_list ap;
    volatile rt_log_t *l = rt_log();

    va_start(ap, fmt);
    vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    printf("%s", b);
    for (int i = 0; l && b[i]; i++) l->buf[l->head++ % l->size] = b[i];
}

uint32_t ctl_log(char *dst, uint32_t max)
{
    volatile rt_log_t *l = rt_log();
    uint32_t n, start;

    if (!l) return (uint32_t)snprintf(dst, max, "No log: the board did not start through the staged boot's runtime\n");
    n = l->head < l->size ? l->head : l->size;
    if (n > max) n = max;
    start = l->head - n;
    for (uint32_t i = 0; i < n; i++) dst[i] = l->buf[(start + i) % l->size];
    return n;
}

static void staged_start(void)
{
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;
    uint32_t pa;
    volatile handoff_t *h;

    if (*(const volatile uint32_t *)bi != 0x544F4F42u) return;
    pa = *(const volatile uint32_t *)(bi + 48);
    if (pa < 0x4030C000u || pa > 0x40310000u - sizeof(handoff_t)) return;
    h = (volatile handoff_t *)(WINDOW_VA + WINDOW_SRAM(pa));
    if (h->magic != HANDOFF_MAGIC || h->version != HANDOFF_VERSION) return;
    buffee_handoff = h;                                 // (IRQs are masked from boot.S until the guest runs)
    buffee_irq_next_before = h->irq_next;
    h->window = WINDOW_VA;
    h->irq_next = (uint32_t)pjit_irq_entry;
    h->stage = STAGE_PJIT;
    buffee_irq_target = WINDOW_VA + WINDOW_SRAM(0x4030C018u);
    REG32(BUFFEE_IO(0x44E00508u)) = 1;                  // CLKSEL_TIMER2_CLK: the 24 MHz crystal
    REG32(BUFFEE_IO(0x44E00080u)) = 2;                  // CM_PER_TIMER2_CLKCTRL: on
    while (REG32(BUFFEE_IO(0x44E00080u)) & (3u << 16)) ;
    TIMER2(0x10) = 1;                                   // TIOCP_CFG: soft reset
    while (TIMER2(0x10) & 1) ;
    TIMER2(0x40) = 0u - HEARTBEAT_TICKS;                // TLDR (TWPS: the posted writes)
    while (TIMER2(0x48)) ;
    TIMER2(0x3C) = 0u - HEARTBEAT_TICKS;                // TCRR
    while (TIMER2(0x48)) ;
    TIMER2(0x2C) = 2;                                   // IRQENABLE_SET: the overflow
    REG32(INTC + 0x100 + 4 * INT_HEARTBEAT) = 1u << 2;  // ILR: IRQ, priority 1 (the UART's is 0)
    REG32(INTC + 0x88 + 0x20 * (INT_HEARTBEAT >> 5)) = 1u << (INT_HEARTBEAT & 31);   // MIR_CLEAR
    pjit_beat_wtgr = BUFFEE_IO(0x44E35030u);            // WDT1's WTGR
    if (bi[9] & BOOT_RAMRUN) {
        wdt_spr(0xAAAA, 0x5555);                        // stopped until the guest runs
        wdt_held = 1;
    }
    TIMER2(0x38) = 3;                                   // TCLR: start, auto-reload
    while (TIMER2(0x48)) ;
    if (bi[9] & BOOT_RAMRUN) staged_log("Buffee PJIT (%s %s) from RAM\n", __DATE__, __TIME__);
    else staged_log("Buffee PJIT (%s %s) slot %u\n", __DATE__, __TIME__, (unsigned)h->pjit_slot);
}

// The third beat fed: the slot PJIT came from has proved itself (one byte of its header; the control page, which also uses the flash, runs with IRQs masked).
static void staged_good(void)
{
    static int done;
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;
    uint32_t off;
    uint8_t g, zero = 0;
    int k;

    if (done || !buffee_handoff || pjit_beats < 3) return;
    done = 1;
    k = bi[36];
    if (k > 1) return;
    off = k ? SLOT_PJIT2_OFF : SLOT_PJIT1_OFF;
    ctl_hw_init();
    ReadSPIBlock(off + SLOT_AT_GOOD, &g, 1);
    if (g) {
        WriteSPIBlock(off + SLOT_AT_GOOD, &zero, 1);
        staged_log("PJIT %d: good\n", k + 1);
    }
    buffee_handoff->pjit.view[k].good = 1;
    if (ctl_settings_good()) staged_log("settings: good\n");     /* the settings on trial (if they are) booted this far */
}

// The UART service's frames for PJIT (docs/buffee/BOOT_STAGES.md): EX prints the exit report and hands the CPU back (the runtime resets the board), RN hands it back
// for a bundle over XMODEM (bbb_return works from any mode: guest code and bare-metal loops alike stop here). Any other frame goes to control.c, which changes the
// settings for the next boot (the guest stopped meanwhile, as at the control page) and answers it.
#define RET_RUN  0x130u                                 // bootloader/src/payload.c
#define RET_STOP 0x1B0u
static void buffee_report(void);
static void staged_request(void)
{
    uint32_t r = buffee_handoff ? buffee_handoff->request : 0;

    if (!r) return;
    buffee_handoff->request = 0;
    if (r != ('E' << 8 | 'X') && r != ('R' << 8 | 'N')) { ctl_frame((uint16_t)r); return; }
    REG32(INTC_CONTROL) = 1; __asm__ volatile("dsb");  // (bbb_exit does not come back here to agree the next IRQ)
    staged_log("\n[BUFFEE] %s\n", r == ('E' << 8 | 'X') ? "EX: the exit report, then a reset" : "RN: back to the runtime for a bundle");
    bbb_exit(r == ('E' << 8 | 'X') ? RET_STOP : RET_RUN);
}

unsigned buffee_irq_c(void)
{
#ifdef PMU_CACHE
    pmu_accumulate();
#endif
    uint32_t n = REG32(INTC_SIR_IRQ) & 0x7F;
    unsigned lvl = 0;
    if (n == 3) {
        __asm__ volatile("mcr p15, 0, %0, c9, c12, 3" :: "r"(2));                   // PMOVSR: counter 1's overflow
        __asm__ volatile("mcr p15, 0, %0, c9, c12, 5" :: "r"(1));
        __asm__ volatile("mcr p15, 0, %0, c9, c13, 2" :: "r"(-sample_period));
        uint32_t h = buffee_irq_pc; ++sample_n;
        buffee_last_pc = h; buffee_last_r4 = buffee_irq_r4;
        prof_note(h);
#ifdef FREEZEWATCH
        freeze_tick(h);
#endif
        if (sample_stop && sample_n >= sample_stop) { buffee_sample_stopped = 1; lvl = 8; }        // ends pjit_run() like a RESET: the caller inspects the machine
        else lvl = buffee_ipl();
        if (sample_verbose) { printf("[PC %u] r4 %08X guest %08X host %08X\n", (unsigned)sample_n, buffee_irq_r4, guest_pc_of(h), h); }
        if (sample_verbose && sample_n % 10 == 0) buffee_smc_report();
    } else if (n == 32) {
        uint32_t st = REG32(GPIO2 + G_IRQSTATUS0) & IPL_MASK;
        REG32(GPIO2 + G_IRQSTATUS0) = st;
        buffee_ipl_events++;
        lvl = buffee_ipl();
    } else if (n == 62) {
        uint32_t st = REG32(GPIO3 + G_IRQSTATUS0) & RESET_BIT;
        REG32(GPIO3 + G_IRQSTATUS0) = st;
        if (st) { buffee_reset_events++; buffee_reset_pending = 1; lvl = 8; }     // level 8 = RESET: pjit_run() returns 0x100
        else lvl = buffee_ipl();
    } else if (n == INT_HEARTBEAT) {
        TIMER2(0x28) = 2;                               // IRQSTATUS: the overflow
        pjit_beat = 1;                                  // the next poll feeds the watchdog (runtime.s raises the latch for it)
        if (wdt_held) {                                 // a bundle run from RAM: the guest runs, the watchdog starts again (reloaded first)
            WDT1(0x30) = ~WDT1(0x30);
            while (WDT1(0x34)) ;
            wdt_spr(0xBBBB, 0x4444);
            wdt_held = 0;
        }
        staged_good();
        staged_request();
        lvl = buffee_ipl();
    } else if (n == 96) {
        uint32_t st = REG32(GPIO0 + G_IRQSTATUS0) & HALT_BIT;
        REG32(GPIO0 + G_IRQSTATUS0) = st;
        if (st) buffee_halt_events++;
        lvl = buffee_ipl();
    }
    REG32(INTC_CONTROL) = 1;                            // new IRQ agreement
    __asm__ volatile("dsb");
    return lvl;
}

// ---- unaligned longs on the Amiga window -------------------------------------------------------------------------------------------
/// A guest `ldr` / `str` (word) at an address that is not a multiple of 4 faults on Device memory (ARMv7: always). The 68000 allows it at any even address, so the abort
/// handler (boot.S) calls this with the saved registers: f[0] = the guest's r13, f[1] = r14, f[2+n] = r_n, f[15] = lr (the faulting instruction + 8). The access is redone as
/// two halfword accesses, big-endian as the guest sees them; the base register is written back as the instruction asked. Returns 0 for anything it does not understand.
static inline uint32_t gr(uint32_t *f, unsigned n) { return n < 13 ? f[2 + n] : n == 13 ? f[0] : f[1]; }
static inline void sr(uint32_t *f, unsigned n, uint32_t v) { if (n < 13) f[2 + n] = v; else if (n == 13) f[0] = v; else f[1] = v; }
uint16_t buffee_shadow[256];                                                // the last value the CPU wrote to each custom register (while tracing)
uint32_t buffee_wlog[2 * 4096], buffee_wlog_pos, buffee_wlog_on;      // debug: (address, value | size << 28) of the writes to the custom chips ($DFF000-$DFFFFF), when buffee_trace_custom() is on
uint32_t buffee_wlog_all;                                                    // 0: log only the blitter, DMACON and interrupt registers (the ring then holds a whole boot); 1: every custom register
extern uint32_t pjit_trace_frz __attribute__((weak));
#ifdef WTRACE
// WTRACE: a big ring (1 M entries) of the CPU's writes to the blitter registers ($040-$07F), DMACON and the interrupt registers, each with the size and the guest PC (cpu->ipc: exact in the interpreter), kept by
// buffee_trace_custom()'s permission faults and printed by the exit report: what did the guest write to the blitter, and from where
#define WL_N (1u << 20)                                   /* 1 M entries x 12 bytes = 12 MB of free DDR at physical 0x92000000 (above the xmodem buffer and the unpack scratch), mapped by mmu_init() */
#define buffee_wl ((uint32_t *)WL_VA)
uint32_t buffee_wl_pos;
static inline void wl_add(uint32_t a, uint32_t v, int size)
{
    uint32_t r = a & 0x1FE;
    if (*(volatile uint8_t *)&pjit_trace_frz) return;                        // frozen at the first exception outside the ROM (runtime.s, PJIT_ITRACE)
    if (!((r >= 0x040 && r < 0x09A) || (r >= 0x0E0 && r < 0x120))) return;                 // blitter, copper, DIW / DDF, DMACON; bitplane pointers, BPLCON / modulos (not INTENA / INTREQ: too noisy)
    uint32_t i = buffee_wl_pos++ & (WL_N - 1);
    buffee_wl[3 * i] = (a & 0xFFF) | (uint32_t)size << 28; buffee_wl[3 * i + 1] = v; buffee_wl[3 * i + 2] = __builtin_bswap32(cpu_state.ipc);
}
#else
#define wl_add(a, v, size) ((void)0)
#endif
#ifdef BLTIMM
// BLTIMM: 'immediate blitter' for a CPU that is much faster than a 68000 (WinUAE's 'wait for blitter'): after the CPU starts a blit (a write to BLTSIZE, or to ECS BLTSIZV / H) it waits until
// BBUSY clears. Programs written for a 68000 do other work while the blitter runs and test BBUSY afterwards (Planet Rocklobster's vector plots skip their blit setup when it is still busy),
// which only works if the CPU is as slow as the blitter expects. Needs the custom-chip section to fault on writes (buffee_trace_custom).
uint32_t buffee_blt_waits, buffee_blt_wait_long;
static void blt_imm(uint32_t a)
{
    uint32_t r = a & 0x1FE;
    if (r != 0x058 && r != 0x05C && r != 0x05E) return;
    volatile uint16_t *dmaconr = (volatile uint16_t *)(BUFFEE_CHIP_ALIAS | 0xFF002u);       // through the writable alias; the first read after the write may miss BBUSY, so look twice
    uint32_t n = 0;
    (void)*dmaconr;
    while ((__builtin_bswap16(*dmaconr) & 0x4000) && n < 4000000) n++;
    buffee_blt_waits++; if (n > 1000) buffee_blt_wait_long++;
}
#else
#define blt_imm(a) ((void)0)
#endif
static inline int wlog_keep(uint32_t a) { uint32_t r = a & 0x1FE; return buffee_wlog_all || (r >= 0x040 && r < 0x060) || r == 0x096; }
void buffee_trace_custom(void)
{
    if (buffee_noswap) { printf("custom-chip write trace: not on a board without the byte swapper (its accesses are trapped already)\n"); return; }
    pagetable[BUFFEE_CHIP_ALIAS >> 20] = (0x02Du << 20) | SEC_DEVICE | SEC_XN;  // an alias of the custom-chip section that can be written
    pagetable[0x00D] = pagetable[0x01D] = (0x02Du << 20) | 0x8C16u;   // privileged read-only: every write is a permission fault that buffee_unaligned() performs through the alias and logs
    CP15DCacheCleanFlushBuff((uint32_t)&pagetable[0], 0x200 * 4);
    CP15TlbInvalidate();
    buffee_wlog_on = 1;
}
static void rawc(char c) { for (uint32_t spin = 0; (UART0_SSR & 1) && spin < 2000000; spin++) { } UART0_THR = (uint8_t)c; }
static void rawh(const char *t, uint32_t v) { while (*t) rawc(*t++); for (int i = 28; i >= 0; i -= 4) rawc("0123456789ABCDEF"[v >> i & 15]); rawc(' '); }

// ---- self-modifying code: write detection by page protection ----------------------------------------------------------------------
// The translating tiers (slot cache, blocks) copy guest code into host sequences, so a guest write to code that was already translated must throw the translation away. A 68000 has no
// instruction cache, so Kickstart never says so (library jump tables, SetFunction, MakeLibrary ...). The runtime announces every range of guest code it translates (pjit_platform_code):
//   * the 128-byte lines of every page it touches are recorded in smc_lines (cpu->codebits: the slot router skips the announcement for a line that is already in, and a
//     link claims a free line only when its line is in: the page is then watched), and
//   * the 4 KB pages it touches become READ-ONLY in the guest page table (RAM only: chip RAM, the slow RAM window, the guest DRAM; a 1 MB section is split into 4 KB pages when the first
//     page in it is protected; ROM stays sections).
// A guest write to a protected page is a permission fault; the abort handler emulates the store (the page is made writable around it) and, if it overlaps a recorded line, calls
// pjit_post_flush(): both tiers are flushed at the router's next entry (the faulting store sits inside a translated slot, so the flush cannot run under it). A data write to a page that
// merely shares a page with code costs one fault, not a flush (library bases sit next to their jump tables); a page that takes many such faults while none of its code is in a block
// is opened instead (smc_store): writable, its code interpreted until the next flush. A store the handler cannot decode unprotects the page, posts the flush and
// is retried. The flush (pjit_platform_flush) unprotects every page and empties the records. DMA masters (blitter, disk) write behind the CPU's back and are not seen.
// Tracked space: the guest megabytes that are translated (a region's, plus the MapROM megabyte and the low RAM a test maps) are numbered 0..smc_nmb-1 in the order their backing is
// allocated; smc_xlat[guest megabyte] = that number + 1 (0: not translated: the interpreter runs it, no bitmaps). The runtime reads the same table (cpu->xlat) for its translate test and its
// bitmap offsets: a guest address's tracked offset is (number << 20) | (address & 0xFFFFF). The bitmaps and the 1 KB coarse tables (one per tracked megabyte, for the 4 KB protection) sit in the DDR
// right behind the last region (smc_regions_init), so their size follows the regions.
#define POOL_BASE    0x80000000u
#define POOL_MAX_MB  496u                                     // [0x80000000, 0x9F000000): everything below PJIT's 16 MB
uint8_t pjit_pace_mb[4096] __attribute__((aligned(64)));      // 1 = the megabyte runs unpaced (a zone with flag F), read by the pace governor
static uint16_t smc_xlat[4096] __attribute__((aligned(64)));
static uint16_t smc_inv[512];                                 // tracked megabyte -> guest megabyte
static uint32_t smc_nmb, smc_nregion_mb, smc_rom_idx = ~0u, smc_low_idx = ~0u;
static uint32_t *smc_lines, *smc_exact, *smc_open, *smc_blkpg, *smc_prot, (*smc_l2)[256], *smc_win;
static uint32_t smc_win_tag[256];                            // the guest page each of the store window's 256 pages shows (not page-aligned: none)
static unsigned smc_l2used, smc_l2n;
static inline uint32_t smc_fold(uint32_t a) { uint32_t x = smc_xlat[a >> 20]; return x ? (((x - 1) << 20) | (a & 0xFFFFFu)) : ~0u; }
static inline uint32_t smc_unfold(uint32_t f) { return ((uint32_t)smc_inv[f >> 20] << 20) | (f & 0xFFFFFu); }
static struct { uint32_t a, n, last, lastsize; } smc_hot_hit[24], smc_hot_page[24];     // where the hits (128-byte line) and the faults (page) land: the most frequent
static uint32_t smc_note_exact, smc_note_size;
static uint32_t smc_ring[4096], smc_ring_pos;                // the last 4096 faulting store addresses (the report's breakdown of the hottest pages)
static uint32_t smc_note(typeof(smc_hot_hit) h, uint32_t a)    // returns a's count
{
    int free_i = -1, min_i = 0;
    for (int i = 0; i < 24; i++) { if (h[i].n && h[i].a == a) { h[i].n++; h[i].last = smc_note_exact; h[i].lastsize = smc_note_size; return h[i].n; } if (!h[i].n && free_i < 0) free_i = i; if (h[i].n < h[min_i].n) min_i = i; }
    int k = free_i >= 0 ? free_i : min_i; h[k].a = a; h[k].n = 1; h[k].last = smc_note_exact; h[k].lastsize = smc_note_size;
    return 1;
}
static uint32_t smc_nd_ins[16], smc_nd_n[16], smc_nd_pc[16], smc_nd_addr;                      // the instruction words (and a host PC) of the stores that were not decoded, with counts
static void smc_nd_note(uint32_t ins, uint32_t pc) { int fr = -1; for (int i = 0; i < 16; i++) { if (smc_nd_n[i] && smc_nd_ins[i] == ins) { smc_nd_n[i]++; return; } if (!smc_nd_n[i] && fr < 0) fr = i; } if (fr >= 0) { smc_nd_ins[fr] = ins; smc_nd_n[fr] = 1; smc_nd_pc[fr] = pc; } }
uint32_t buffee_smc_faults, buffee_smc_hits, buffee_smc_retry, buffee_smc_flushes, buffee_smc_prot_pages, buffee_smc_opened, buffee_smc_refused;   // statistics
static int smc_keep_open;                                     // the flush that is posted was asked for by smc_store opening a page: the open pages stay open through it
extern void pjit_post_flush(void);
uint32_t *pjit_platform_codebits(void) { return smc_lines; }
uint32_t *pjit_platform_codeexact(void) { return smc_exact; }
uint16_t *pjit_platform_xlat(void) { return smc_xlat; }
static void smc_xlat_rom(int on) { if (smc_rom_idx != ~0u) smc_xlat[0xF] = smc_xlat[0x1F] = on ? smc_rom_idx + 1 : 0; }
static void smc_xlat_low(int on) { if (smc_low_idx != ~0u) smc_xlat[0] = smc_xlat[0x10] = on ? smc_low_idx + 1 : 0; }
static int smc_reserved(uint32_t s) { return s >= BUFFEE_VA_LOW >> 20 && s < 0x200; }     // guest megabytes the platform keeps for itself (buffee.h)
static struct { uint32_t base, mb; } smc_zero[4];             // the regions below 16 MB, zeroed by smc_clear()
static unsigned smc_nzero;
/// The guest RAM regions of the EEPROM (bootinfo, bytes 16..31: base in MB, log2 size, flags, four times; no bootinfo: 128 MB at $08000000): each is mapped as 1 MB sections onto consecutive
/// megabytes of the DDR from physical 0x80000000 and numbered in the tracked space. A region is rejected (and so is every later one) when it is not a power of two in 1 MB ... 512 MB, runs
/// past 4 GB, overlaps a megabyte the platform needs or another region, does not fit into the 496 MB pool, or its tracking tables do not fit their 960 KB in PJIT's 16 MB (1 KB coarse table, 1 KB of line bits,
/// 8 KB of group bits and 3 x 32 bytes of page bits per tracked megabyte: room for 94 megabytes). Two more tracked numbers are reserved for the MapROM megabyte and for the low RAM that
/// bbb_map_low() gives a test. The tables are mapped at BUFFEE_TRK_VA. Regions below 16 MB are zeroed when the board starts (exec probes memory there: stale contents of an earlier boot look
/// like RAM that was in use), and the ExecBase pointer at $4 with them, so that exec starts cold instead of trusting a memory list that pointed into them (or into the RAM board they now
/// stand in for). They are not zeroed when PJIT starts again after an Amiga reset: exec keeps ExecBase and a RAD: disk in fast RAM across a reset, and Kickstart 2.0 and later reset once to move
/// ExecBase into autoconfig RAM it has just found (a Kipper2k's 8 MB at $200000, which a region at the same addresses stands in for). That and the tables' zeroing wait for smc_clear(), once
/// this page table is the one in use.
static void smc_regions_init(void)
{
    struct { uint16_t base_mb; uint8_t l2, flags; } r[4] = { { 128, 27, 0 }, { 0, 0, 0 }, { 0, 0, 0 }, { 0, 0, 0 } };
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;
    if (*(const volatile uint32_t *)bi == 0x544F4F42u)
        for (int k = 0; k < 4; k++) { r[k].base_mb = bi[16 + 4 * k] | bi[17 + 4 * k] << 8; r[k].l2 = bi[18 + 4 * k]; r[k].flags = bi[19 + 4 * k]; }
#ifdef FORCEB
    r[0].base_mb = 2; r[0].l2 = 23; r[0].flags = 7; r[1].l2 = 0;                                    // test: 8 MB of bus RAM at $200000 whatever the EEPROM says
#endif
#ifdef NOREGIONS
    for (int k = 0; k < 4; k++) r[k].l2 = 0;                           // test: no host RAM for the guest at all (chip RAM over the bus only: a stock 68000's speed)
#endif
#ifdef BUFFEE_SLOWRAM
    for (int k = 0; k < 4; k++) if (!r[k].l2) { r[k].base_mb = 12; r[k].l2 = 20; break; }       // test: 1 MB where an A500's trapdoor ('slow') RAM sits, $C00000
#endif
    int mode24 = *(const volatile uint32_t *)bi == 0x544F4F42u && (bi[9] & 4);          // BOOT_24BIT
    for (uint32_t i = 0; i < 4096; i++) { smc_xlat[i] = 0; pjit_pace_mb[i] = 0; }
    smc_nregion_mb = 0; smc_l2used = 0; buffee_nrg = 0; smc_nzero = 0;
    uint32_t ntrk = 0;                                                    // tracked megabytes so far (host DRAM regions and bus regions, in the order they are given); smc_nregion_mb counts only the pool
    for (int k = 0; k < 4 && r[k].l2; k++) {
        if (r[k].l2 < 20 || r[k].l2 > 29) break;
        uint32_t mb = 1u << (r[k].l2 - 20), base = r[k].base_mb;
        int bus = (r[k].flags & 2) != 0;                              // flags bit 1: RAM on the Amiga bus (a Zorro II board: expansion.library adds it): no host DRAM, the megabytes stay the window, their code is translated and cached
        if (base + mb > 4096) break;
        if (mode24 && base + mb > 16) continue;                      // (a region above the 16 MB space is out of reach with 24 address lines)
        int bad = 0;
        for (uint32_t i = 0; i < mb; i++) if (smc_reserved(base + i) || smc_xlat[base + i]) bad = 1;
        uint32_t nmb = ntrk + mb + 2;
        if (bad || smc_nregion_mb + (bus ? 0 : mb) > POOL_MAX_MB || nmb * 10336u + 1088u > BUFFEE_TRK_MAX) break;
        for (uint32_t i = 0; i < mb; i++) {
            if (!bus) pagetable[base + i] = ((POOL_BASE >> 20) + smc_nregion_mb + i) << 20 | SEC_GUEST;
            else if (buffee_noswap) pagetable[base + i] &= ~DOMAIN_MASK;    // without the byte swapper: RAM that only the CPU reaches keeps the CPU's own byte order consistently (a word
                                                                            // stored reversed reads back reversed, a byte on the other lane reads back from it), so it needs no trap
            if (!(r[k].flags & 1)) smc_xlat[base + i] = ntrk + i + 1;          // flags bit 0 = interpret only: the memory is there, but its code is never translated (and so runs at the pace governor's speed)
            smc_inv[ntrk + i] = base + i;
            if (r[k].flags & 4) pjit_pace_mb[base + i] = 1;                    // flags bit 2 = unpaced (Fast RAM): interpreted at full speed, not at 68000 pace
        }
        if (!bus && base < 16) { smc_zero[smc_nzero].base = base; smc_zero[smc_nzero].mb = mb; smc_nzero++; }
        if (!bus && buffee_nrg < 4 && !(base * 0x100000ull < 0xE00000 && (base + mb) * 0x100000ull > 0xC00000)) { buffee_rg[buffee_nrg].base = base << 20; buffee_rg[buffee_nrg].size = mb << 20; buffee_nrg++; }
        if (!bus) smc_nregion_mb += mb;
        ntrk += mb;
    }
    if (mode24)                                                   // 24 address lines: A24-A31 are ignored, so every 16 MB block of the 4 GB is the first one (except what the platform needs at its own addresses)
        for (uint32_t i = 16; i < 4096; i++) if (!smc_reserved(i)) { pagetable[i] = pagetable[i & 15]; smc_xlat[i] = smc_xlat[i & 15]; pjit_pace_mb[i] = pjit_pace_mb[i & 15]; }
    smc_rom_idx = ntrk; smc_low_idx = ntrk + 1; smc_inv[smc_rom_idx] = 0xF; smc_inv[smc_low_idx] = 0;
    smc_nmb = ntrk + 2;
    uint32_t p = BUFFEE_TRK_VA, start = p;
    smc_win = (uint32_t *)p;           p += 1024u;
    smc_l2 = (uint32_t (*)[256])p;     p += smc_nmb * 1024u; smc_l2n = smc_nmb;
    smc_lines = (uint32_t *)p;         p += smc_nmb * 1024u;
    smc_exact = (uint32_t *)p;         p += smc_nmb * 8192u + 64u;
    smc_open = (uint32_t *)p;          p += smc_nmb * 32u;
    smc_blkpg = (uint32_t *)p;         p += smc_nmb * 32u;
    smc_prot = (uint32_t *)p;          p += smc_nmb * 32u;
    trk_pa = BUFFEE_TRK_PHYS; trk_mb = BUFFEE_TRK_MB;
    for (uint32_t k = 0; k < trk_mb; k++) pagetable[(BUFFEE_TRK_VA >> 20) + k] = (trk_pa + (k << 20)) | SEC_DDR | SEC_XN;
    pagetable[BUFFEE_SMC_WIN_VA >> 20] = trk_pa | 1u;                           // the store window: a coarse table (domain 0) whose pages smc_win_page() fills
    buffee_info("[MEM] %u MB of guest RAM regions, tracking tables %u KB (%u tracked megabytes)\n", (unsigned)smc_nregion_mb, (unsigned)((p - start) >> 10), (unsigned)smc_nmb);
}
static void smc_clear(void)
{
    for (volatile uint32_t *q = (volatile uint32_t *)BUFFEE_TRK_VA; q < (volatile uint32_t *)(smc_prot + smc_nmb * 8u); q++) *q = 0;
    for (int i = 0; i < 256; i++) smc_win_tag[i] = 1;
    smc_keep_open = 0;
    CP15TlbInvalidate();
    if (*BUFFEE_MAILBOX == 1) return;                                             // a restart after an Amiga reset: the RAM keeps what it holds, as a real board's does
    for (unsigned k = 0; k < smc_nzero; k++)
        for (volatile uint32_t *q = (volatile uint32_t *)(smc_zero[k].base << 20); q < (volatile uint32_t *)((smc_zero[k].base + smc_zero[k].mb) << 20); q++) *q = 0;
    if (smc_nzero) {                                                              // ExecBase ($4 in chip RAM) may describe memory that was just zeroed: exec starts cold
        *(volatile uint16_t *)(BUFFEE_BUS_ALIAS | 4) = 0;
        *(volatile uint16_t *)(BUFFEE_BUS_ALIAS | 6) = 0;
    }
}
static inline int smc_ram_section(uint32_t s) { uint32_t x = smc_xlat[s]; return x && x - 1 != smc_rom_idx; }       // translated, writable memory (the MapROM megabyte is not)
static uint32_t *smc_pte(uint32_t a)                          // the small-page descriptor of guest address a (splitting its section first), or 0 if it is not protectable
{
    uint32_t s = a >> 20;
    if (!smc_ram_section(s)) return 0;
    if ((pagetable[s] & 3) == 2) {
        if (smc_l2used >= smc_l2n) return 0;
        uint32_t d = pagetable[s], base = d & 0xFFF00000u, attr = (d & 0x1000u) ? PAGE_GUEST : 0x37u;   // normal cached (TEX 1, C, B, AP 3, XN) or device (B, AP 3, XN), small page
        uint32_t *t = smc_l2[smc_l2used++];
        for (uint32_t i = 0; i < 256; i++) t[i] = (base + (i << 12)) | attr;
        CP15DCacheCleanFlushBuff((uint32_t)t, 1024);
        pagetable[s] = (buffee_pa(t) & ~0x3FFu) | (d & DOMAIN_MASK) | 1u;           // (a coarse descriptor keeps the section's domain)
        CP15DCacheCleanFlushBuff((uint32_t)&pagetable[s], 4);
        CP15TlbInvalidate();
    }
    if ((pagetable[s] & 3) != 1) return 0;
    return trk_va(pagetable[s] & ~0x3FFu) + ((a >> 12) & 255);
}
static void smc_set(uint32_t a, int ro)
{
    uint32_t *e = smc_pte(a);
    if (!e) return;
    *e = ro ? (*e | 0x200u) : (*e & ~0x200u);                // APX: read-only for every mode
    __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1" :: "r"(e) : "memory");     // clean the descriptor
    __asm__ volatile ("dsb sy" ::: "memory");
    __asm__ volatile ("mcr p15, 0, %0, c8, c7, 1" :: "r"(a & ~0xFFFu) : "memory");  // TLBIMVA
    __asm__ volatile ("dsb sy\n isb" ::: "memory");
}
static void smc_announce(uint32_t start, uint32_t len);
#ifdef CRUMBS
/* hang diagnosis (-DCRUMBS): a ring of the last guest code ranges announced for translation and the last write faults, kept in DDR at 0x9F5FFC00 (it survives a watchdog reset; each entry is cleaned out of the data cache); read back by buffee_crumbs */
#define CRUMB_BASE ((volatile uint32_t *)BUFFEE_DDR(0x9F5FFC00u))
static void crumb(uint32_t tag, uint32_t a, uint32_t b) { uint32_t n = CRUMB_BASE[0]++; volatile uint32_t *e = CRUMB_BASE + 4 + 4 * (n & 15); e[0] = tag; e[1] = a; e[2] = b; e[3] = n; __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1\n mcr p15, 0, %1, c7, c10, 1\n dsb sy" :: "r"(e), "r"(CRUMB_BASE) : "memory"); }
#else
#define crumb(t, a, b) ((void)0)
#endif
static inline int smc_bit(const uint32_t *m, uint32_t pg) { return (m[pg >> 5] >> (pg & 31)) & 1; }
static int smc_open_in(uint32_t start, uint32_t end)            // does [start, end) touch an open page?
{
    for (uint32_t p = start & ~0xFFFu; p < end; p += 4096) { uint32_t f = smc_fold(p); if (f != ~0u && smc_bit(smc_open, f >> 12)) return 1; }
    return 0;
}
int pjit_platform_line(uint32_t start, uint32_t len)            // the slot router: a 128-byte line is about to be translated (its groups are marked by the fill itself); 0 = interpret it
{
    crumb(1, start, len);
    if (smc_fold(start) == ~0u || !len) return 1;
    if (smc_open_in(start, start + len)) { buffee_smc_refused++; return 0; }
    smc_announce(start, len);
    return 1;
}
void pjit_platform_code(uint32_t start, uint32_t len)           // the block translator: [start, start + len) was read as code
{
    crumb(2, start, len);
    if (smc_fold(start) == ~0u || !len) return;
    uint32_t e = start + len; if ((e - 1) >> 20 != start >> 20) e = (start | 0xFFFFFu) + 1;       // (stay in the same megabyte)
    for (uint32_t g = smc_fold(start) >> 4; g <= smc_fold(e - 1) >> 4; g++) smc_exact[g >> 5] |= 1u << (g & 31);
    for (uint32_t p = start & ~0xFFFu; p < e; p += 4096) { uint32_t pg = smc_fold(p) >> 12; smc_open[pg >> 5] &= ~(1u << (pg & 31)); smc_blkpg[pg >> 5] |= 1u << (pg & 31); }
    smc_announce(start, len);
}
static void smc_announce(uint32_t start, uint32_t len)
{
    if (smc_fold(start) == ~0u || !len) return;
    uint32_t end = start + len; if ((end - 1) >> 20 != start >> 20) end = (start | 0xFFFFFu) + 1;
    for (uint32_t p = start & ~0xFFFu; p < end; p += 4096) smc_lines[smc_fold(p) >> 12] = ~0u;     // (the whole page: it is protected whole)
    for (uint32_t p = start & ~0xFFFu; p < end; p += 4096) {
        uint32_t pg = smc_fold(p) >> 12;
        if (smc_prot[pg >> 5] & (1u << (pg & 31))) continue;
        if (!smc_ram_section(p >> 20) || !smc_pte(p)) continue;
        smc_set(p, 1); smc_prot[pg >> 5] |= 1u << (pg & 31); buffee_smc_prot_pages++;
    }
}
void pjit_platform_flush(void)                                // every translation is gone: nothing needs protecting
{
    buffee_smc_flushes++;
    for (uint32_t w = 0; w < smc_nmb * 8; w++) {
        uint32_t m = smc_prot[w];
        smc_blkpg[w] = 0;
        if (!smc_keep_open) smc_open[w] = 0;
        if (!m) continue;
        for (int b = 0; b < 32; b++) if (m & (1u << b)) smc_set(smc_unfold((w * 32 + b) << 12), 0);
        smc_prot[w] = 0;
        for (int b = 0; b < 32; b++) if (m & (1u << b)) { uint32_t pg = w * 32 + b; smc_lines[pg] = 0; for (int k = 0; k < 8; k++) smc_exact[pg * 8 + k] = 0; }
    }
    smc_keep_open = 0;
}
static inline int smc_protected(uint32_t a) { uint32_t f = smc_fold(a); return f != ~0u && (smc_prot[f >> 17] & (1u << ((f >> 12) & 31))); }
static int smc_line_hit(uint32_t a, uint32_t n)               // does [a, a + n) overlap a translated 16-byte group?
{
    for (uint32_t x = a & ~15u; x < a + n; x += 16) { uint32_t g = smc_fold(x); if (g == ~0u) continue; g >>= 4; if (smc_exact[g >> 5] & (1u << (g & 31))) return 1; }
    return 0;
}
// The store window (BUFFEE_SMC_WIN_VA) shows the protected page that holds guest address a, writable, at the same offset in the megabyte: its page (a >> 12) & 255
// holds a's page descriptor without the read-only bit, so it maps the same memory with the same attributes, and a store through it is a store to the guest's page. A
// page that the window already shows costs nothing; another one, one descriptor and the TLB entry of that window page. The guest's own mapping never changes, so it
// keeps its TLB entry and its protection.
static volatile uint8_t *smc_win_page(uint32_t a)
{
    uint32_t k = (a >> 12) & 255, pg = a & ~0xFFFu, wa = BUFFEE_SMC_WIN_VA | (a & 0xFFFFFu);
    if (smc_win_tag[k] != pg) {
        smc_win[k] = *smc_pte(a) & ~0x200u;
        __asm__ volatile ("mcr p15, 0, %0, c7, c10, 1\n dsb sy\n mcr p15, 0, %1, c8, c7, 1\n dsb sy\n isb" :: "r"(&smc_win[k]), "r"(wa & ~0xFFFu) : "memory");   // clean; TLBIMVA
        smc_win_tag[k] = pg;
    }
    return (volatile uint8_t *)wa;
}
// Performs a guest store of `size` bytes of the guest register value d (big-endian memory order) at a, through the store window where a page is protected. Returns 1 if it
// overlapped translated code: the flush has been posted, and the pages are left writable until it runs.
// A page that has taken a multiple of SMC_OPEN_FAULTS faults (smc_hot_page counts them) and has none of its code in a block is opened: the flush posted for it drops its translations and
// protection, and until a later flush the slot router interprets its code (pjit_platform_line refuses its lines). Its stores then cost nothing. This is for data
// at the end of one hunk on the page where the next hunk's code starts, which is cold there (a program's start-up code); a page whose code is hot enough for a
// block keeps its protection, and a block that reads code on an open page closes it.
#define SMC_OPEN_FAULTS 1024u
static int smc_store(uint32_t a, uint32_t d, int size)
{
    uint32_t p0 = a & ~0xFFFu, p1 = (a + size - 1) & ~0xFFFu;
    int hit = smc_line_hit(a, size);                              // (the fill marks the group after its own: an instruction's extension words are covered)
    int ro0 = smc_protected(p0), ro1 = p1 != p0 && smc_protected(p1);
    volatile uint8_t *w0 = ro0 ? smc_win_page(a) : (volatile uint8_t *)a;
    if (size == 4) {                                              // (a long at a 2-aligned address may cross into the next page)
        volatile uint8_t *w1 = (a + 2) >> 12 == a >> 12 ? w0 + 2 : ro1 ? smc_win_page(a + 2) : (volatile uint8_t *)(a + 2);
        *(volatile uint16_t *)w0 = __builtin_bswap16(d >> 16); *(volatile uint16_t *)w1 = __builtin_bswap16(d);
    }
    else if (size == 2) *(volatile uint16_t *)w0 = __builtin_bswap16(d);
    else *w0 = (uint8_t)d;
    __asm__ volatile ("dsb sy" ::: "memory");
    smc_note_exact = a; smc_note_size = size; uint32_t n = smc_note(smc_hot_page, p0); smc_ring[smc_ring_pos++ & 4095] = a;
    if (hit) { buffee_smc_hits++; smc_note(smc_hot_hit, a & ~127u); if (ro0) smc_set(p0, 0); if (ro1) smc_set(p1, 0); smc_keep_open = 0; pjit_post_flush(); }
    else if (ro0 && !(n & (SMC_OPEN_FAULTS - 1))) {
        uint32_t pg = smc_fold(p0) >> 12;
        if (!smc_bit(smc_blkpg, pg) && !smc_bit(smc_open, pg)) {
            smc_open[pg >> 5] |= 1u << (pg & 31); buffee_smc_opened++;
            if (!*(volatile uint32_t *)&cpu_state.flush_req) smc_keep_open = 1;
            pjit_post_flush();
        }
    }
    return hit;
}
static int buffee_smc_fault(uint32_t *f, uint32_t dfsr, uint32_t dfar);
static int ctl_page_fault(uint32_t *f, uint32_t spsr, uint32_t dfsr, uint32_t dfar);
// One of the pages that took the most write faults: which of its 16-byte groups hold translated code, where the last 4096 faults in it landed, and those groups' bytes
static void smc_page_detail(uint32_t pg)
{
    uint32_t f = smc_fold(pg);
    if (f == ~0u) return;
    printf("\n   page %06X code groups (16 bytes each, offset:words):", (unsigned)pg);
    for (int g = 0; g < 256; g++) {
        uint32_t x = (f >> 4) + g;
        if (smc_exact[x >> 5] & (1u << (x & 31))) { printf("\n     +%03X:", g * 16); for (int k = 0; k < 16; k += 2) printf(" %04X", __builtin_bswap16(*(volatile uint16_t *)(pg + g * 16 + k))); }
    }
    uint16_t cnt[256] = {0};
    for (uint32_t i = 0; i < 4096; i++) if ((smc_ring[i] & ~0xFFFu) == pg) cnt[(smc_ring[i] >> 4) & 255]++;
    printf("\n   page %06X writes by group (of the last 4096 faults):", (unsigned)pg);
    for (int r = 0; r < 8; r++) {
        int b = 0; for (int g = 1; g < 256; g++) if (cnt[g] > cnt[b]) b = g;
        if (!cnt[b]) break;
        printf("\n     +%03X x%u:", b * 16, cnt[b]); for (int k = 0; k < 16; k += 2) printf(" %04X", __builtin_bswap16(*(volatile uint16_t *)(pg + b * 16 + k)));
        cnt[b] = 0;
    }
    printf("\n");
}
void buffee_smc_report(void) { printf("SMC: %u write faults in protected pages (%u hit translated code, %u not decoded), %u flushes, %u pages protected so far, %u coarse tables; %u pages opened (lines interpreted %u times)\n", (unsigned)buffee_smc_faults, (unsigned)buffee_smc_hits, (unsigned)buffee_smc_retry, (unsigned)buffee_smc_flushes, (unsigned)buffee_smc_prot_pages, smc_l2used, (unsigned)buffee_smc_opened, (unsigned)buffee_smc_refused); 
    for (int pass = 0; pass < 2; pass++) { typeof(smc_hot_hit) *h = pass ? &smc_hot_page : &smc_hot_hit; printf("SMC top %s:", pass ? "pages" : "hit lines");
        for (int r = 0; r < 6; r++) { int b = 0; for (int i = 1; i < 24; i++) if ((*h)[i].n > (*h)[b].n) b = i; if (!(*h)[b].n) break; printf(" %06X x%u (last write %06X size %u)", (unsigned)(*h)[b].a, (unsigned)(*h)[b].n, (unsigned)(*h)[b].last, (unsigned)(*h)[b].lastsize); if (!pass && r < 3) { printf("\n   mem:"); for (uint32_t k = 0; k < 64; k += 2) printf(" %04X", __builtin_bswap16(*(volatile uint16_t *)((*h)[b].a + k))); printf("\n"); } if (pass && r < 2) smc_page_detail((*h)[b].a); (*h)[b].n = 0; } printf("\n"); }
    printf("SMC retried stores: %u address not decoded; undecoded forms (instruction word x count @ host pc):", (unsigned)smc_nd_addr);
    for (int i = 0; i < 16; i++) if (smc_nd_n[i]) printf(" %08X x%u @%08X", (unsigned)smc_nd_ins[i], (unsigned)smc_nd_n[i], (unsigned)smc_nd_pc[i]);
    printf("\n");
}
static int buffee_unaligned_inner(uint32_t *f, uint32_t spsr, uint32_t dfsr, uint32_t dfar);
static uint32_t dump_rd32(uint32_t a);
extern uint32_t pjit_trace[] __attribute__((weak)), pjit_trace_pos __attribute__((weak));
extern uint32_t pjit_trace_frz __attribute__((weak));
extern uint16_t pjit_xmem[320] __attribute__((weak));
#define pjit_trace_frz_p (&pjit_trace_frz)    // the interpreter's ring of (guest PC, opcode), big-endian words (tests/buffee/buffee_boot.c PCTRACE)
// ---- abort to exception ------------------------------------------------------------------------------------------------------------
// A data abort in guest code that nothing above emulates is what a 68000 calls a bus error (an unmapped address) or an address error (a word / long at an odd address): the guest gets
// the exception, with the group-0 frame (status word, access address, instruction word, SR, PC), instead of the host dying. The abort handler (boot.S) returns 'on to the next
// instruction' with the saved registers patched: r0 = the fault address, r1 = the function-code hint, lr = pjit_abort_bus / pjit_abort_addr (+4), so the exception return lands on an `svc`
// in System mode with the guest's registers and flags back (pjit/runtime.s). The guest PC: a fault in the interpreter has it in cpu->ipc; a fault in a slot is worked out from the slot's tag
// (the same recovery as the svc entry's: the end of the instruction whose last slot it is), also from the guest's lr when a shared body that a slot `bl`'d into faulted; a fault
// inside a translated BLOCK has no better PC than the last one stored in cpu->ipc (blocks only store it before sequences that can trap by themselves), so a bus error there reports
// that. A fault while a frame is being built (pjit_exc_begin..pjit_exc_end) is the 68000's double bus fault: HALT, here the fatal dump.
extern const char pjit_exc_begin[], pjit_exc_end[], pjit_abort_bus[], pjit_abort_addr[];
uint32_t buffee_abort_bus, buffee_abort_addr, buffee_abort_last_pc, buffee_abort_last_addr;
static int buffee_guest_abort(uint32_t *f, uint32_t spsr, uint32_t dfsr, uint32_t dfar)
{
    if ((spsr & 0x1F) != 0x1F) return 0;                                      // not the guest's world (System mode)
    if (f[2 + 5] != (uint32_t)pjit_arena.dt) return 0;                        // r5 is not the dispatch table: host code (a test payload's own C), not a guest
    uint32_t hpc = f[15] - 8;
    if (hpc - (uint32_t)pjit_exc_begin < (uint32_t)(pjit_exc_end - pjit_exc_begin)) return 0;     // a fault while delivering one
    int addr = (dfsr & 0x40F) == 1;                                           // alignment fault = an odd word / long access
    uint32_t base = (uint32_t)cpu->cache_data, off = hpc - base, lr = f[1], pc = 0;
    if (off >= DR_CACHE_BYTES) { off = ((lr + DR_SLOT_BYTES - 1) & ~(DR_SLOT_BYTES - 1u)) - base; off = off < DR_CACHE_BYTES ? off : ~0u; pc = off == ~0u ? 0 : 1; }
    else pc = 2;
    if (pc) {                                                                 // a slot, or a shared body called from one
        uint32_t tag = cpu->tags[off >> DR_HL_SHIFT];
        if (tag == 0xFFFF) pc = 0;
        else { uint32_t g = (off >> DR_G2H_SHIFT) | (tag << DR_TAG_SHIFT); pc = (pc == 2) ? (g & ~1u) + 2 : g; cpu->ipc = __builtin_bswap32(pc); }
    }
    extern const char pjit_blk_gvec[], pjit_blk_gvec_end[];
    if (hpc - pjit_blk.bc.ring <= pjit_blk.bc.mask || hpc - (uint32_t)pjit_blk_gvec < (uint32_t)(pjit_blk_gvec_end - pjit_blk_gvec))
        pjit_set_dn(0, f[2 + 4]);                                             // block code keeps D0 in r4 (pjit/blk.s), and so does a guard reading a vector
    cpu->spill[7] = 1;                                                        // 'cpu->ipc holds the PC' for the exception entry
    buffee_abort_last_pc = __builtin_bswap32(cpu->ipc); buffee_abort_last_addr = dfar;
    if (addr) buffee_abort_addr++; else buffee_abort_bus++;
    f[2] = dfar;                                                              // r0
    f[3] = (dfsr & 0x800) ? 0 : 0x10;                                         // r1: data space; bit 4 = read
    f[15] = (uint32_t)(addr ? pjit_abort_addr : pjit_abort_bus) + 4;
    return 1;
}
int buffee_unaligned(uint32_t *f, uint32_t spsr, uint32_t dfsr, uint32_t dfar)
{
#ifdef ABORT_TRACE
    rawh("\r\n[abt in] dfsr ", dfsr); rawh("dfar ", dfar); rawh("pc ", f[15] - 8); rawh("spsr ", spsr); rawh("r5 ", f[7]); rawh("lr ", f[1]); rawc('\r'); rawc('\n');
#endif
    int r = buffee_unaligned_inner(f, spsr, dfsr, dfar);
#ifndef NO_GUEST_ABORT
    if (!r) r = buffee_guest_abort(f, spsr, dfsr, dfar);
#endif
    if (!r) { rawh("\r\n[ABT] dfsr ", dfsr); rawh("dfar ", dfar); rawh("pc ", f[15] - 8); rawh("ins ", *(volatile uint32_t *)(f[15] - 8)); rawh("spsr ", spsr); rawh("sp ", f[0]); rawc('\r'); rawc('\n');
        if (f[0] < 0x200000) { rawh("guest stack:", 0); for (uint32_t k = 0; k < 24; k++) { volatile uint16_t *q = (volatile uint16_t *)(f[0] + 4 * k); rawh("", dump_rd32((uint32_t)q)); } rawc('\r'); rawc('\n'); }
        if (&pjit_trace_pos && pjit_trace_pos) { uint32_t pos = __builtin_bswap32(pjit_trace_pos); rawh("last guest PC / opcode (oldest first):", 0); rawc('\r'); rawc('\n');
            for (int k = 40; k >= 1; k--) { uint32_t o = (pos - 8u * k) & 0x7FFFF; rawh("  ", __builtin_bswap32(pjit_trace[o / 4])); rawh("", __builtin_bswap32(pjit_trace[o / 4 + 1]) & 0xFFFF); if (k % 4 == 1) { rawc('\r'); rawc('\n'); } } }
        rawh("exceptions delivered (vector, guest PC), oldest first:", 0); rawc('\r'); rawc('\n');
        for (int j = 16; j >= 1; j--) { uint32_t e = ((pjit_dlog_pos / 8 - j) & 31) * 2; rawh(" ", pjit_dlog[e]); rawh("@", pjit_dlog[e + 1]); if (j % 4 == 1) { rawc('\r'); rawc('\n'); } }
        { rawh("frames (sp after push, new SR, frame at push | frame now), oldest first:", 0); rawc('\r'); rawc('\n');
          uint32_t pos = __builtin_bswap32(pjit_flog[0]);
          for (int j = 6; j >= 1; j--) { uint32_t e = 1 + 4 * (((pos / 16) - j) & 15); uint32_t sp = __builtin_bswap32(pjit_flog[e]);
              rawh(" sp", sp); rawh("sr", __builtin_bswap32(pjit_flog[e + 1])); rawh("push", __builtin_bswap32(pjit_flog[e + 2])); rawh("", __builtin_bswap32(pjit_flog[e + 3]));
              if (sp < 0x200000) { volatile uint16_t *q = (volatile uint16_t *)sp; rawh("| now", dump_rd32((uint32_t)q)); rawh("", dump_rd32((uint32_t)q + 4)); }
              rawc('\r'); rawc('\n'); } }
        { rawh("guest 0x00-0x40:", 0); for (uint32_t a = 0; a < 0x40; a += 4) { volatile uint16_t *q = (volatile uint16_t *)a; rawh("", dump_rd32((uint32_t)q)); } rawc('\r'); rawc('\n'); }
        { uint32_t usp = __builtin_bswap32(cpu_state.usp), ssp = __builtin_bswap32(cpu_state.ssp); rawh("SR", __builtin_bswap16(cpu_state.sr)); rawh("USP", usp); rawh("SSP", ssp); rawc('\r'); rawc('\n');
          for (int w = 0; w < 2; w++) { uint32_t a = w ? ssp : usp; if (a < 0x200000) { rawh(w ? "SSP stack:" : "USP stack:", 0); for (uint32_t k = 0; k < 12; k++) { volatile uint16_t *q = (volatile uint16_t *)(a + 4 * k); rawh("", dump_rd32((uint32_t)q)); } rawc('\r'); rawc('\n'); } } }
        rawh("regs r0-r12:", 0); for (int k = 2; k < 15; k++) rawh("", f[k]); rawc('\r'); rawc('\n'); }
    return r;
}
static int buffee_smc_fault(uint32_t *f, uint32_t dfsr, uint32_t dfar)   // 0: not ours, 1: store emulated (skip it), 2: unprotected + flush posted (retry it)
{
    if (((dfsr & 0x40F) != 0xF && (dfsr & 0x40F) != 0xD) || (dfsr & 0x800) == 0 || !smc_protected(dfar)) return 0;     // a write (WnR) permission fault in a protected page
    buffee_smc_faults++;
    crumb(3, dfar, f[15]);
    uint32_t ins = *(volatile uint32_t *)(f[15] - 8);
    unsigned rn = ins >> 16 & 15, rt = ins >> 12 & 15;
    int half = ((ins >> 25) & 7) == 0 && ((ins >> 4) & 15) == 0xB && !(ins & (1u << 20));
    int word = ((ins >> 26) & 3) == 1 && !(ins & (1u << 20));
    int ok = (half || word) && rn != 15 && rt != 15;
    uint32_t off = 0;
    if (ok) {
        if (half) { if (ins & (1u << 22)) off = (ins >> 4 & 0xF0) | (ins & 0xF); else off = gr(f, ins & 15); }
        else if (ins & (1u << 25)) {
            uint32_t m = gr(f, ins & 15), sh = ins >> 7 & 31;
            switch (ins >> 5 & 3) { case 0: off = m << sh; break; case 1: off = sh ? m >> sh : 0; break; case 2: off = sh ? (uint32_t)((int32_t)m >> sh) : (uint32_t)((int32_t)m >> 31); break; default: ok = 0; }
        } else off = ins & 0xFFF;
    }
    if (!ok && ((ins >> 25) & 7) == 4 && !(ins & (1u << 20)) && !(ins & (1u << 22))) {      // STM (any of IA / IB / DA / DB; MOVEM.L regs,-(A7) is stmdb sp!): word by word, ascending registers
        unsigned rn2 = ins >> 16 & 15, list = ins & 0xFFFF, n = 0;
        for (unsigned m = list; m; m &= m - 1) n++;
        int up = (ins >> 23) & 1, pre = (ins >> 24) & 1, wb2 = (ins >> 21) & 1;
        if (rn2 != 15 && !(list & 0x8000) && n && !(wb2 && ((list >> rn2) & 1))) {
            uint32_t b = gr(f, rn2), start = up ? (pre ? b + 4 : b) : (pre ? b - 4 * n : b - 4 * n + 4);
            if (dfar - start < 4 * n) {                             // (the faulting word is one of the list's)
                uint32_t k = 0;
                for (unsigned r = 0; r < 15; r++) if (list >> r & 1) smc_store(start + 4 * k++, gr(f, r), 4);
                if (wb2) sr(f, rn2, up ? b + 4 * n : b - 4 * n);
                return 1;
            }
        }
    }
    if (!ok) {                                                  // a form not decoded here (STRD, other STMs ...): unprotect the page, flush, retry the instruction
        smc_nd_note(ins, f[15] - 8);
        smc_set(dfar & ~0xFFFu, 0); pjit_post_flush(); buffee_smc_retry++;
        return 2;
    }
    uint32_t base = gr(f, rn), nb = (ins & (1u << 23)) ? base + off : base - off;
    int pre = (ins & (1u << 24)) != 0, wb = !pre || (ins & (1u << 21));
    uint32_t a = pre ? nb : base;
    int size = half ? 2 : (ins & (1u << 22)) ? 1 : 4;
    if (dfar - a > 3) { smc_nd_addr++; smc_set(dfar & ~0xFFFu, 0); pjit_post_flush(); buffee_smc_retry++; return 2; }    // (not the address decoded: do not guess)
    smc_store(a, gr(f, rt), size);
    if (wb) sr(f, rn, nb);
    return 1;
}

/// The base register write-back of a store that is skipped (post-index, pre-index with `!`, STM with `!`), so the guest's address registers move as after a store that took place.
static void store_writeback(uint32_t *f, uint32_t ins)
{
    unsigned rn = ins >> 16 & 15;
    uint32_t off;

    if (rn == 15) return;
    if (((ins >> 25) & 7) == 4) {                                                  // STM
        unsigned n = 0;
        for (unsigned m = ins & 0xFFFF; m; m &= m - 1) n++;
        if ((ins >> 21) & 1) sr(f, rn, (ins >> 23 & 1) ? gr(f, rn) + 4 * n : gr(f, rn) - 4 * n);
        return;
    }
    int half = ((ins >> 25) & 7) == 0 && ((ins >> 4) & 15) == 0xB, word = ((ins >> 26) & 3) == 1;
    if (!half && !word) return;                                                    // (STRD and the rest: no write-back done)
    if (half) off = (ins & (1u << 22)) ? ((ins >> 4 & 0xF0) | (ins & 0xF)) : gr(f, ins & 15);
    else if (ins & (1u << 25)) {
        uint32_t m = gr(f, ins & 15), sh = ins >> 7 & 31;
        switch (ins >> 5 & 3) { case 0: off = m << sh; break; case 1: off = sh ? m >> sh : 0; break; case 2: off = sh ? (uint32_t)((int32_t)m >> sh) : (uint32_t)((int32_t)m >> 31); break; default: off = 0; }
    } else off = ins & 0xFFF;
    if (!(ins & (1u << 24)) || (ins & (1u << 21))) sr(f, rn, (ins & (1u << 23)) ? gr(f, rn) + off : gr(f, rn) - off);
}

/// A guest write into the sealed MapROM megabyte: dropped, as a write to a ROM is. Returns 1 (handled: skip the instruction) or 0 (not a write there).
static int maprom_drop(uint32_t *f, uint32_t dfsr, uint32_t dfar)
{
    uint32_t s = dfar >> 20;

    if (!maprom_sealed || (s != 0x00F && s != 0x01F) || ((dfsr & 0x40F) != 0xD && (dfsr & 0x40F) != 0xF) || !(dfsr & 0x800)) return 0;
    buffee_rom_writes++;
    store_writeback(f, *(volatile uint32_t *)(f[15] - 8));
    return 1;
}

// ---- boards without the byte swapper: every access to the Amiga's address space, emulated ---------------------------------------------
/// Whether a (faulting) instruction's condition holds for the flags in spsr.
static int cond_passed(uint32_t ins, uint32_t spsr)
{
    uint32_t n = spsr >> 31, z = spsr >> 30 & 1, c = spsr >> 29 & 1, v = spsr >> 28 & 1;

    switch (ins >> 28) {
    case 0: return z;               case 1: return !z;
    case 2: return c;               case 3: return !c;
    case 4: return n;               case 5: return !n;
    case 6: return v;               case 7: return !v;
    case 8: return c && !z;         case 9: return !c || z;
    case 10: return n == v;         case 11: return n != v;
    case 12: return !z && n == v;   case 13: return z || n != v;
    default: return 1;
    }
}

/// The offset of a load / store with a shifted register (bits 11:0): 0 for a form that is not one.
static int shifted_offset(uint32_t *f, uint32_t ins, uint32_t spsr, uint32_t *off)
{
    uint32_t m = gr(f, ins & 15), sh = ins >> 7 & 31;

    if ((ins & 15) == 15 || (ins & 0x10)) return 0;
    switch (ins >> 5 & 3) {
    case 0: *off = m << sh; break;
    case 1: *off = sh ? m >> sh : 0; break;
    case 2: *off = sh ? (uint32_t)((int32_t)m >> sh) : (uint32_t)((int32_t)m >> 31); break;
    default: *off = sh ? (m >> sh | m << (32 - sh)) : ((spsr >> 29 & 1) << 31 | m >> 1); break;      // ROR, RRX
    }
    return 1;
}

/* The bus as a board with the swapper would show it. Straight, a little-endian halfword load at an even address is the 68000's word (the byte at the even address in its
   high half); a byte is written at address ^ 1, whose strobe the no-swapper GreenPAK image raises. `be` is the faulting code's data endianness (CPSR.E: the guest's code is
   big-endian, the platform's C little-endian): a load returns what that code would have read from memory in the Amiga's byte order, a store writes what it meant. */
static inline uint16_t bus_rd16(uint32_t a) { return *(volatile uint16_t *)(BUS_ALIAS | (a & 0xFFFFFEu)); }
static inline void bus_wr16(uint32_t a, uint16_t v) { *(volatile uint16_t *)(BUS_ALIAS | (a & 0xFFFFFEu)) = v; }

static uint32_t bus_load(uint32_t a, int size, int be)
{
    uint32_t v;

    if (size == 1) { v = bus_rd16(a); return (a & 1) ? (v & 0xFF) : (v >> 8); }
    v = size == 2 ? bus_rd16(a) : (uint32_t)bus_rd16(a) << 16 | bus_rd16(a + 2);              // a long is always two 16-bit accesses
    if (!be) v = size == 2 ? __builtin_bswap16(v) : __builtin_bswap32(v);
    return v;
}

static void bus_store(uint32_t a, uint32_t v, int size, int be)
{
    if (size == 1) { *(volatile uint8_t *)(BUS_ALIAS | ((a ^ 1u) & 0xFFFFFFu)) = (uint8_t)v; return; }
    if (!be) v = size == 2 ? __builtin_bswap16(v) : __builtin_bswap32(v);
    if (size == 2) bus_wr16(a, v);
    else { bus_wr16(a, v >> 16); bus_wr16(a + 2, v); }
}

/// A store into bus RAM whose code was translated (a region with flag B) throws the translation away, as smc_store() does for host RAM.
static void bus_store_seen(uint32_t a, uint32_t n)
{
    if ((smc_protected(a) || smc_protected(a + n - 1)) && smc_line_hit(a, n)) { buffee_smc_hits++; pjit_post_flush(); }
}

static int bus_section(uint32_t a) { uint32_t d = pagetable[a >> 20]; return (d & 3) && (d & DOMAIN_MASK) == BUS_DOMAIN; }

/// LDM / STM (every direction, with or without write-back), word by word in ascending register order. The user-bank and PC forms are not guest accesses.
static int bus_multi(uint32_t *f, uint32_t ins, int be, uint32_t dfar)
{
    uint32_t list = ins & 0xFFFF, vals[15], b, start, n = 0, k = 0;
    unsigned rn = ins >> 16 & 15, r;
    int up = ins >> 23 & 1, pre = ins >> 24 & 1, wb = ins >> 21 & 1, load = ins >> 20 & 1;

    if ((ins & (1u << 22)) || rn == 15 || !list || (list & 0x8000)) return 0;
    for (r = list; r; r &= r - 1) n++;
    b = gr(f, rn);
    start = up ? (pre ? b + 4 : b) : (pre ? b - 4 * n : b - 4 * n + 4);
    if ((start & 1) || dfar - start >= 4 * n) return 0;
    for (r = 0; r < 15; r++) {
        if (!(list >> r & 1)) continue;
        if (load) vals[r] = bus_load(start + 4 * k, 4, be);
        else bus_store(start + 4 * k, gr(f, r), 4, be);
        k++;
    }
    if (!load) bus_store_seen(start, 4 * n);
    if (wb) sr(f, rn, up ? b + 4 * n : b - 4 * n);
    if (load) for (r = 0; r < 15; r++) if (list >> r & 1) sr(f, r, vals[r]);
    return 1;
}

/// The faulting load or store at f[15] - 8, performed on the bus. 1: done (resume after it), 0: not a form this knows, or an odd address (the 68000's address error).
static int buffee_bus_emulate(uint32_t *f, uint32_t spsr, uint32_t dfar)
{
    uint32_t ins = *(volatile uint32_t *)(f[15] - 8), base, off, nb, a, v, v2;
    unsigned rn = ins >> 16 & 15, rt = ins >> 12 & 15, sh, k, low;
    int be = spsr >> 9 & 1, load = ins >> 20 & 1, pre = ins >> 24 & 1, up = ins >> 23 & 1, wb, size, sign = 0, pair = 0;

    buffee_bus_traps++;
    buffee_bus_traps_c++;
    for (k = 0, low = 0; k < sizeof bus_c_forms / sizeof bus_c_forms[0]; k++) {
        if (bus_c_forms[k].n && bus_c_forms[k].ins == ins && bus_c_forms[k].psr == (spsr & 0x21F)) break;
        if (bus_c_forms[k].n < bus_c_forms[low].n) low = k;
    }
    if (k == sizeof bus_c_forms / sizeof bus_c_forms[0]) { k = low; bus_c_forms[k].ins = ins; bus_c_forms[k].psr = spsr & 0x21F; }
    bus_c_forms[k].n++;
    if (!cond_passed(ins, spsr)) return 1;
    switch (ins >> 25 & 7) {
    case 2:                                                                  // LDR / STR / LDRB / STRB, immediate offset
        off = ins & 0xFFF;
        size = (ins & (1u << 22)) ? 1 : 4;
        break;
    case 3:                                                                  // the same, register offset
        if (!shifted_offset(f, ins, spsr, &off)) return 0;
        size = (ins & (1u << 22)) ? 1 : 4;
        break;
    case 0:                                                                  // LDRH / STRH / LDRSB / LDRSH / LDRD / STRD
        if ((ins & 0x90) != 0x90 || !(ins & 0x60)) return 0;
        if (!(ins & (1u << 22)) && (ins & 15) == 15) return 0;
        off = (ins & (1u << 22)) ? ((ins >> 4 & 0xF0) | (ins & 0xF)) : gr(f, ins & 15);
        sh = ins >> 5 & 3;
        if (load) { size = sh == 2 ? 1 : 2; sign = sh != 1; }
        else if (sh == 1) size = 2;
        else { size = 4; pair = 1; load = sh == 2; }                          // LDRD is SH = 10 with L = 0, STRD SH = 11
        break;
    case 4:
        return bus_multi(f, ins, be, dfar);
    default:
        return 0;
    }
    if (rn == 15 || rt == 15 || (pair && ((rt & 1) || rt == 14))) return 0;
    base = gr(f, rn);
    nb = up ? base + off : base - off;
    a = pre ? nb : base;
    wb = !pre || (ins & (1u << 21));
    if ((size > 1 && (a & 1)) || dfar - a >= (uint32_t)(pair ? 8 : size)) return 0;
    if (pair && load) { v = bus_load(a, 4, be); v2 = bus_load(a + 4, 4, be); if (wb) sr(f, rn, nb); sr(f, rt, v); sr(f, rt + 1, v2); return 1; }
    if (pair) { bus_store(a, gr(f, rt), 4, be); bus_store(a + 4, gr(f, rt + 1), 4, be); bus_store_seen(a, 8); }
    else if (load) {
        v = bus_load(a, size, be);
        if (sign) v = size == 1 ? (uint32_t)(int8_t)v : (uint32_t)(int16_t)v;
        if (wb) sr(f, rn, nb);
        sr(f, rt, v);
        return 1;
    } else { bus_store(a, gr(f, rt), size, be); bus_store_seen(a, size); }
    if (wb) sr(f, rn, nb);
    return 1;
}

/// A guest long for the fatal-abort report, read without faulting again inside the abort handler.
static uint32_t dump_rd32(uint32_t a)
{
    volatile uint16_t *q = (volatile uint16_t *)a;

    if (buffee_noswap && bus_section(a)) return bus_load(a, 4, 1);
    return (uint32_t)__builtin_bswap16(q[0]) << 16 | __builtin_bswap16(q[1]);
}

/// A guest word for a report, read without faulting: the report may run inside the abort handler, where a second fault cannot be emulated (an odd or unmapped address
/// reads $EEEE; chip RAM on a board without the byte swapper is read on the bus here).
uint16_t buffee_peek16(uint32_t a)
{
    uint32_t d = pagetable[(a & 0xFFFFFFu) >> 20];
    if ((a & 1) || !(d & 3)) return 0xEEEE;
    if (buffee_noswap && bus_section(a)) return (uint16_t)bus_load(a, 2, 1);
    if (buffee_noswap && buffee_rom_on_bus && ((a >> 19) & 0x1F) == 0x1F) return (uint16_t)bus_load(a, 2, 1);       // (MapROM off: the host's ROM)
    return read_BE_word(a);
}

static int buffee_unaligned_inner(uint32_t *f, uint32_t spsr, uint32_t dfsr, uint32_t dfar)
{
    // a board without the byte swapper: a domain fault in the Amiga's address space, or an alignment fault there (it takes precedence over the domain)
    if (buffee_noswap && bus_section(dfar) && ((dfsr & 0x40F) == 0x9 || (dfsr & 0x40F) == 0xB || (dfsr & 0x40F) == 1)) { buffee_bus_align += (dfsr & 0x40F) == 1; return buffee_bus_emulate(f, spsr, dfar); }
    if (buffee_noswap && buffee_rom_on_bus && ((dfar >> 20) == 0x00F || (dfar >> 20) == 0x01F) && (dfar & 0x80000) && ((dfsr & 0x40F) == 0xF || (dfsr & 0x40F) == 1)) {
        buffee_bus_align += (dfsr & 0x40F) == 1;                                 // (MapROM off: the host's ROM area, no-access pages)
        return buffee_bus_emulate(f, spsr, dfar);
    }
    if (ctl_page_fault(f, spsr, dfsr, dfar)) return 1;
    if (maprom_drop(f, dfsr, dfar)) return 1;
    { int r = buffee_smc_fault(f, dfsr, dfar); if (r) return r; }
    if ((dfsr & 0x40F) == 0xD || (dfsr & 0x40F) == 0xF) {         // a write to a read-only custom-chip section (buffee_trace_custom)
        uint32_t ins = *(volatile uint32_t *)(f[15] - 8);
        unsigned rn = ins >> 16 & 15, rt = ins >> 12 & 15;
        int half = ((ins >> 25) & 7) == 0 && ((ins >> 4) & 15) == 0xB && !(ins & (1u << 20));
        int word = ((ins >> 26) & 3) == 1 && !(ins & (1u << 20));
        if (rn == 15 || rt == 15 || !(half || word)) return 0;
        uint32_t off;
        if (half) off = (ins & (1u << 22)) ? ((ins >> 4 & 0xF0) | (ins & 0xF)) : gr(f, ins & 15);
        else if (ins & (1u << 25)) {
            uint32_t m = gr(f, ins & 15), sh = ins >> 7 & 31;
            switch (ins >> 5 & 3) { case 0: off = m << sh; break; case 1: off = sh ? m >> sh : 0; break; case 2: off = sh ? (uint32_t)((int32_t)m >> sh) : (uint32_t)((int32_t)m >> 31); break; default: return 0; }
        } else off = ins & 0xFFF;
        uint32_t base = gr(f, rn), nb = (ins & (1u << 23)) ? base + off : base - off;
        int pre = (ins & (1u << 24)) != 0, wb = !pre || (ins & (1u << 21));
        uint32_t a = pre ? nb : base, d = gr(f, rt);
        if (dfar - a > 3) return 0;
        uint32_t alias = BUFFEE_CHIP_ALIAS | (a & 0xFFFFFu);
        int size = half ? 2 : (ins & (1u << 22)) ? 1 : 4;
        if (size == 4) { volatile uint16_t *p = (volatile uint16_t *)alias; p[0] = __builtin_bswap16(d >> 16); p[1] = __builtin_bswap16(d); }
        else if (size == 2) *(volatile uint16_t *)alias = __builtin_bswap16(d);
        else *(volatile uint8_t *)alias = (uint8_t)d;
        if (buffee_wlog_on && (a & 0xFFFFF) >= 0xFF000 && (a & 0xFFFFF) < 0xFF200) {
            uint32_t r = (a & 0x1FE) >> 1; if (size == 4) { buffee_shadow[r] = d >> 16; buffee_shadow[r + 1] = d; } else if (size == 2) buffee_shadow[r] = d;
            wl_add(a, size == 4 ? d : size == 2 ? (d & 0xFFFF) : (d & 0xFF), size);
            if (wlog_keep(a)) { uint32_t i = buffee_wlog_pos++ & 4095; buffee_wlog[2 * i] = a; buffee_wlog[2 * i + 1] = (size == 4 ? d : size == 2 ? (d & 0xFFFF) : (d & 0xFF)) ; buffee_wlog[2 * i] |= (uint32_t)size << 28; }
        }
        blt_imm(a);
        if (wb) sr(f, rn, nb);
        return 1;
    }
    if ((dfsr & 0x40F) != 1) return 0;                            // not an alignment fault
    uint32_t ins = *(volatile uint32_t *)(f[15] - 8);
    int ok = cond_passed(ins, spsr);
    if (((ins >> 26) & 3) != 1 || (ins & (1u << 22))) return 0;   // not a word LDR / STR
    unsigned rn = ins >> 16 & 15, rt = ins >> 12 & 15;
    if (rn == 15 || rt == 15) return 0;
    if (!ok) return 1;                                            // condition false: the instruction did nothing (it still faulted at decode on some cores)
    uint32_t off;
    if (ins & (1u << 25)) {
        uint32_t m = gr(f, ins & 15), sh = ins >> 7 & 31;
        switch (ins >> 5 & 3) { case 0: off = m << sh; break; case 1: off = sh ? m >> sh : 0; break; case 2: off = sh ? (uint32_t)((int32_t)m >> sh) : (uint32_t)((int32_t)m >> 31); break; default: return 0; }
    } else off = ins & 0xFFF;
    uint32_t base = gr(f, rn), nb = (ins & (1u << 23)) ? base + off : base - off;
    int pre = (ins & (1u << 24)) != 0, wb = !pre || (ins & (1u << 21));
    uint32_t a = pre ? nb : base;
    if (a & 1) return 0;                                          // an odd address: the 68000's address error (buffee_guest_abort)
    if (dfar - a > 3) return 0;                                   // (an access that straddles two sections reports the second one)
    volatile uint16_t *p = (volatile uint16_t *)((buffee_wlog_on && ((a & 0xFFF00000u) == 0xD00000u || (a & 0xFFF00000u) == 0x1D00000u)) ? (BUFFEE_CHIP_ALIAS | (a & 0xFFFFFu)) : a);   // (the custom chips are read-only while tracing: write through the alias)
    if (ins & (1u << 20)) sr(f, rt, (uint32_t)__builtin_bswap16(p[0]) << 16 | __builtin_bswap16(p[1]));
    else {
        uint32_t d = gr(f, rt);
        if (smc_protected(a) || smc_protected(a + 3)) smc_store(a, d, 4); else { p[0] = __builtin_bswap16(d >> 16); p[1] = __builtin_bswap16(d); }     // (a protected page would fault again inside the handler)
        if (buffee_wlog_on && (a & 0xFFFFF) >= 0xFF000 && (a & 0xFFFFF) < 0xFF200 && ((a & 0xFFF00000u) == 0xD00000u || (a & 0xFFF00000u) == 0x1D00000u)) { uint32_t r = (a & 0x1FE) >> 1; buffee_shadow[r] = d >> 16; buffee_shadow[r + 1] = d; wl_add(a, d, 4); if (wlog_keep(a)) { uint32_t i = buffee_wlog_pos++ & 4095; buffee_wlog[2 * i] = a | 4u << 28; buffee_wlog[2 * i + 1] = d; } }
    }
    if (wb) sr(f, rn, nb);
    return 1;
}

// ---- the control page (control.h, control.c) -------------------------------------------------------------------------------------
// A write to the read-only control page faults; a long written to its first word (one STR, or two STRHs, the high half first) is the address of a request, which control.c
// serves here with the guest stopped at the store. Every other write there is dropped. The request and its answer are guest memory: chip RAM through the bus (emulated on a
// board without the byte swapper), DRAM directly, and a page whose code is translated through the same path as a guest store into it (smc).
void bfc_serve(uint32_t a);
static uint32_t ctl_hi;

static int ctl_page_fault(uint32_t *f, uint32_t spsr, uint32_t dfsr, uint32_t dfar)
{
    if (((dfsr & 0x40F) != 0xD && (dfsr & 0x40F) != 0xF) || !(dfsr & 0x800) || (dfar & 0xFEFFF000u) != BFC_PAGE) return 0;
    uint32_t ins = *(volatile uint32_t *)(f[15] - 8), off = dfar & 0xFFFu;
    unsigned rt = ins >> 12 & 15;
    int half = ((ins >> 25) & 7) == 0 && ((ins >> 4) & 15) == 0xB && !(ins & (1u << 20));
    int word = ((ins >> 26) & 3) == 1 && !(ins & (1u << 20)) && !(ins & (1u << 22));
    int be = (spsr >> 9) & 1;                                                       // the store's endianness (CPSR.E): guest code stores big-endian
    store_writeback(f, ins);
    if (rt == 15) return 1;
    uint32_t v = gr(f, rt);
    if (word && off == 0) bfc_serve(be ? v : __builtin_bswap32(v));
    else if (half && off == 0) ctl_hi = be ? (v & 0xFFFFu) : __builtin_bswap16((uint16_t)v);
    else if (half && off == 2) bfc_serve(ctl_hi << 16 | (be ? (v & 0xFFFFu) : __builtin_bswap16((uint16_t)v)));
    return 1;
}

void ctl_guest_read(uint32_t a, void *dst, uint32_t n)
{
    uint8_t *d = dst;
    for (uint32_t i = 0; i < n; i++, a++) d[i] = (buffee_noswap && bus_section(a)) ? (uint8_t)bus_load(a, 1, 0) : *(volatile uint8_t *)a;
}

void ctl_guest_write(uint32_t a, const void *src, uint32_t n)
{
    const uint8_t *s = src;
    while (n) {
        uint32_t page = a & ~0xFFFu, k = 0x1000u - (a & 0xFFFu) < n ? 0x1000u - (a & 0xFFFu) : n;
        int ro = smc_protected(page), hit = ro && smc_line_hit(a, k);
        if (ro) smc_set(page, 0);
        for (uint32_t i = 0; i < k; i++) {
            if (buffee_noswap && bus_section(a + i)) bus_store(a + i, s[i], 1, 0);
            else *(volatile uint8_t *)(a + i) = s[i];
        }
        __asm__ volatile ("dsb sy" ::: "memory");
        if (hit) { buffee_smc_hits++; pjit_post_flush(); }                 // (a translated line was overwritten: the page stays writable until the flush has run)
        else if (ro) smc_set(page, 1);
        a += k; s += k; n -= k;
    }
}

void ctl_console(char c) { for (uint32_t spin = 0; (UART0_SSR & 1) && spin < 2000000; spin++) { } UART0_THR = (uint8_t)c; }
uint8_t *ctl_stage(void) { return (uint8_t *)BUFFEE_STAGE_VA; }
const volatile uint8_t *ctl_bootinfo(void) { return BUFFEE_BOOTINFO; }

/// The Amiga's own ROM through the bus, read twice and compared (a wobbling line shows as a difference); bytes in the Amiga's order.
int ctl_amiga_rom(uint32_t base, uint32_t size, uint8_t *dst)
{
    for (int pass = 0; pass < 2; pass++)
        for (uint32_t i = 0; i < size; i += 2) {
            uint16_t v = bus_rd16(base + i);
            uint8_t hi = buffee_noswap ? v >> 8 : (uint8_t)v, lo = buffee_noswap ? (uint8_t)v : v >> 8;
            if (pass == 0) { dst[i] = hi; dst[i + 1] = lo; }
            else if (dst[i] != hi || dst[i + 1] != lo) return -1;
        }
    return 0;
}

void ctl_board_status(void)
{
    int ctl_printf(const char *fmt, ...);
    const volatile uint8_t *bi = BUFFEE_BOOTINFO;
    uint32_t hz = *(const volatile uint32_t *)bi == 0x544F4F42u ? *(const volatile uint32_t *)(bi + 32) : 0;
    ctl_printf("Bus       %u.%03u MHz, %s byte swapper\n", (unsigned)(hz / 1000000u), (unsigned)(hz / 1000u % 1000u), buffee_noswap ? "no" : "with the");
    ctl_printf("Fast RAM  ");
    if (!buffee_nrg) ctl_printf("none");
    for (unsigned i = 0; i < buffee_nrg; i++) ctl_printf("%s%u MB at $%06X", i ? ", " : "", (unsigned)(buffee_rg[i].size >> 20), (unsigned)buffee_rg[i].base);
    ctl_printf("\nMapROM    %s\n", buffee_rom_on_bus ? "off (the Amiga's ROM)" : maprom_sealed ? "Kickstart in board RAM, read-only" : "board RAM");
}

// ---- 68K function codes ---------------------------------------------------------------------------------------------------------
// FC0 is tied high on the board (the GreenPAK drives it to 1), FC1 and FC2 are GPIOs behind the level shifters: LCD_DATA3 = GPIO2_9 = FC1, LCD_DATA4 = GPIO2_10 = FC2 (bodged from the strap-resistor pads).
// FC = 001 user data, 101 supervisor data, 111 interrupt acknowledge, so FC1 = IACK and FC2 = IACK || supervisor. The Amiga ignores the lines; an Atari ST's GLUE needs the supervisor bit
// for its I/O decode and the IACK to clear its interrupt latches and to reach the MFP, a Mac's glue the IACK for its autovectors. The supervisor bit is kept by the generated SR-write
// sequences and the exception entry (tools/gen/gen.py _fc_sync, pjit/runtime.s under PJIT_FC); the SET / CLEAR registers are single-bit writes, so the IPL interrupt on the same bank cannot race them.
#define GPIO2_BASE   BUFFEE_IO(0x481AC000u)
#define FC1_BIT      (1u << 9)
#define FC2_BIT      (1u << 10)
#define CTRL_LCD_DATA3 BUFFEE_IO(0x44E108ACu)
#define CTRL_LCD_DATA4 BUFFEE_IO(0x44E108B0u)
void buffee_fc_init(void)
{
    *(volatile uint32_t *)CTRL_LCD_DATA3 = 0x2Fu;                      // mode 7 (GPIO), pull disabled, receiver on (DATAIN reads the pad: a contention shows), output
    *(volatile uint32_t *)CTRL_LCD_DATA4 = 0x2Fu;
    *(volatile uint32_t *)(GPIO2_BASE + 0x190) = FC1_BIT;                // FC1 low (not an acknowledge)
    *(volatile uint32_t *)(GPIO2_BASE + 0x194) = FC2_BIT;                // FC2 high: the 68000 starts in supervisor state
    *(volatile uint32_t *)(GPIO2_BASE + 0x134) &= ~(FC1_BIT | FC2_BIT); // outputs
    __asm__ volatile ("dsb sy" : : : "memory");
}
unsigned buffee_fc_get(void) { return 1u | ((*(volatile uint32_t *)(GPIO2_BASE + 0x13C) & FC1_BIT) ? 2u : 0u) | ((*(volatile uint32_t *)(GPIO2_BASE + 0x13C) & FC2_BIT) ? 4u : 0u); }
void buffee_fc_supervisor(int on)
{
    *(volatile uint32_t *)(GPIO2_BASE + (on ? 0x194 : 0x190)) = FC2_BIT;
    __asm__ volatile ("dsb sy" : : : "memory");
}
// One interrupt-acknowledge bus cycle at `level` (1-7): FC = 111, address $FFFFF1 | level << 1 (A23-A4 high, A3-A1 the level; the byte read at an odd address comes from D7-D0, where a vectored device
// puts its vector; a glue that autovectors asserts VPA and the byte is not used). Read through the 24-bit alias of the window at $01FFFFF1 (the guest's $F00000 section may be the ROM). FC2 goes
// back to `supervisor` (the exception being processed runs in supervisor state, so 1).
uint8_t buffee_iack(unsigned level, int supervisor)
{
    *(volatile uint32_t *)(GPIO2_BASE + 0x194) = FC1_BIT | FC2_BIT;
    __asm__ volatile ("dsb sy" : : : "memory");
    uint8_t v = *(volatile uint8_t *)(0x01FFFFF1u | ((level & 7u) << 1));
    __asm__ volatile ("dsb sy" : : : "memory");
    *(volatile uint32_t *)(GPIO2_BASE + 0x190) = FC1_BIT;
    *(volatile uint32_t *)(GPIO2_BASE + (supervisor ? 0x194 : 0x190)) = FC2_BIT;
    __asm__ volatile ("dsb sy" : : : "memory");
    return v;
}

// ---- boot and exit ----------------------------------------------------------------------------------------------------------------
extern void bbb_return(uint32_t code);                  // boot.S

__attribute__((weak)) void buffee_move11(void) { }      // move11.c, in the Kickstart bundle only: a 1.1 board moves to the staged boot

void bbb_init(void)
{
    mmu_init();
    staged_start();
    buffee_move11();
    buffee_fc_init();
    {   // the bootloader may have SCTLR.A (alignment check) set; 68K code does word-aligned longword accesses that the A8 handles in hardware once A is clear
        uint32_t v; __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r"(v));
        v &= ~2u; __asm__ volatile ("mcr p15, 0, %0, c1, c0, 0\n isb" : : "r"(v));
    }
#ifdef L2_LOCK_WAYS
    {   // the cache study: the L2's ways 0..L2_LOCK_WAYS-1 locked against allocation, then emptied, so the L2 holds (8 - L2_LOCK_WAYS) / 8 of its 256 KB
        uint32_t m = (1u << L2_LOCK_WAYS) - 1, back;
        __asm__ volatile ("mcr p15, 1, %0, c9, c0, 0\n isb" :: "r"(m));
        CP15DCacheCleanFlush();
        __asm__ volatile ("mrc p15, 1, %0, c9, c0, 0" : "=r"(back));
        printf("[L2] lockdown register %02X: %u of 8 ways in use\n", (unsigned)back, 8u - (unsigned)__builtin_popcount(back & 0xFF));
    }
#else
    __asm__ volatile ("mcr p15, 1, %0, c9, c0, 0\n isb" :: "r"(0));   // every L2 way in use: the lockdown register outlives a payload (the bootloader starts the next without a reset)
#endif
    static const uint8_t ev[4] = { PMU_INSTR, PMU_BR_MISPRED, PMU_L1D_MISS, PMU_L1I_MISS };
    bbb_pmu_start(ev);
    buffee_info("[BUFFEE] up: SCTLR=%08X, IPL level %u\n", ({ uint32_t v; __asm__ volatile ("mrc p15, 0, %0, c1, c0, 0" : "=r"(v)); v; }), buffee_ipl());
}

/// The exit report of a payload that ran a guest: what the guest and the Amiga were doing (a bare test payload has no guest state to report).
static void buffee_report(void)
{
#ifdef PMU_CACHE
    pmu_accumulate();
    {   uint32_t actlr, l2aux; __asm__ volatile("mrc p15, 0, %0, c1, c0, 1" : "=r"(actlr)); __asm__ volatile("mrc p15, 1, %0, c9, c0, 2" : "=r"(l2aux));
        printf("PMU: ACTLR %08X (bit 1: the L2 on), L2 auxiliary control %08X\n", (unsigned)actlr, (unsigned)l2aux); }
    printf("PMU: since the start, in thousands: cycles %u", (unsigned)(pmu_sum[4] / 1000));
    for (int n = 0; n < 4; n++) if (n != 1 || !sample_period) printf(", %s %u", pmu_cache_name[PMU_CACHE - 1][n], (unsigned)(pmu_sum[n] / 1000));   // (counter 1 drives the sampler)
    printf("\n");
#endif
    buffee_smc_report();
    printf("LIVE: %u exceptions delivered in total, guest PC at the stop %08X (host PC %08X)\n", (unsigned)pjit_dlog_count, (unsigned)guest_pc_of(buffee_irq_pc), (unsigned)buffee_irq_pc);
    printf("REGS:"); for (int i = 0; i < 8; i++) printf(" D%d=%08X", i, (unsigned)__builtin_bswap32((&cpu_state.d0)[i])); for (int i = 0; i < 8; i++) printf(" A%d=%08X", i, (unsigned)__builtin_bswap32((&cpu_state.a0)[i])); printf("\n");   // (through the arena, not r5: a payload that never started a guest has not set r5, whatever it returns)
    if (pjit_oddpc[0]) {
        printf("ODD PC: the first address error on an odd PC: $%08X, A5 $%08X A6 $%08X A7 $%08X SR %04X; the longs at A7:", (unsigned)pjit_oddpc[0], (unsigned)pjit_oddpc[1],
               (unsigned)pjit_oddpc[2], (unsigned)pjit_oddpc[3], (unsigned)__builtin_bswap16((uint16_t)pjit_oddpc[4]));
        for (int k = 5; k < 11; k++) printf(" %08X", (unsigned)__builtin_bswap32(pjit_oddpc[k]));
        printf("\n");
        /* the code those longs return into (an even address in RAM: 32 bytes before, 16 after) and A6's base from +320 (a JSR d16(A6) into a routine the base holds) */
        uint32_t at[7]; int n = 0;
        for (int k = 5; k < 11; k++) { uint32_t v = __builtin_bswap32(pjit_oddpc[k]); if (!(v & 1) && v >= 0x400 && v < 0xA00000) at[n++] = v - 32; }
        at[n++] = pjit_oddpc[2] + 320;
        for (int k = 0; k < n; k++) {
            printf("  mem %06X:", (unsigned)at[k]);
            for (uint32_t a = at[k]; a < at[k] + 48; a += 2) printf(" %04X", buffee_peek16(a));
            printf("\n");
        }
    }
    if (pjit_oddvec[4]) printf("ODD VECTORS: %u deliveries to an odd handler address; the first: vector %u (entry $%06X) read $%08X, guest PC $%06X; the last: vector %u (entry $%06X) read $%08X, guest PC $%06X\n",
                               (unsigned)pjit_oddvec[4], (unsigned)pjit_oddvec[0], (unsigned)pjit_oddvec[1], (unsigned)pjit_oddvec[2], (unsigned)pjit_oddvec[3],
                               (unsigned)pjit_oddvec[5], (unsigned)pjit_oddvec[6], (unsigned)pjit_oddvec[7], (unsigned)pjit_oddvec[8]);
    printf("TRAPS (oldest first; vector@PC after the instruction, the words from PC-8 to PC+4):\n");
    for (int k = 16; k >= 1; k--) {
        uint32_t e = ((pjit_xlog_pos / 8 - k) & 15) * 2, pc = pjit_xlog[e + 1];
        if (!pjit_xlog[e] && !pc) continue;
        printf("  %X@%X:", (unsigned)pjit_xlog[e], (unsigned)pc);
        if (pc >= 8 && pc < 0x1000000) for (int d = -8; d <= 4; d += 2) printf(" %04X", (unsigned)buffee_peek16(pc + d));
        printf("\n");
        if (pc >= 0x1000 && pc < 0x200000) {                                  // the memory before the PC, to see whether the bad words are one or a pattern (a blit's rows, a stray store)
            printf("  mem %06X..%06X:", (unsigned)(pc - 256), (unsigned)(pc + 32));
            for (uint32_t a = pc - 256; a < pc + 32; a += 2) { if (((a - (pc - 256)) & 31) == 0) printf("\n   %06X:", (unsigned)a); printf(" %04X", (unsigned)buffee_peek16(a)); }
            printf("\n");
        }
    }
    if (pjit_trace && pjit_trace_frz_p) {
        printf("ITRACE (%s; oldest first, PC:opcode):", *pjit_trace_frz_p ? "frozen at the illegal instruction" : "NOT frozen: no trap outside the ROM yet");
        uint32_t end = __builtin_bswap32(pjit_trace_pos) / 8, run = 0;           // entries before `end`; skip a trailing run of equal opcodes at consecutive 4-byte steps (a guest sliding through a table / a blit's pattern)
        #define TR_PC(i)  (__builtin_bswap32(pjit_trace[(((i) & 0xFFFF)) * 2]) & 0xFFFFFF)
        #define TR_OP(i)  (__builtin_bswap32(pjit_trace[(((i) & 0xFFFF)) * 2 + 1]) & 0xFFFF)
        while (run < 60000 && TR_PC(end - 1 - run - 1) + 4 == TR_PC(end - 1 - run) && TR_OP(end - 1 - run - 1) == TR_OP(end - 1 - run)) run++;
        if (run > 4) printf(" [... %u sequential %04X at 4-byte steps, %06X..%06X ...]", (unsigned)run, (unsigned)TR_OP(end - 1), (unsigned)TR_PC(end - 1 - run), (unsigned)TR_PC(end - 1));
        else run = 0;
        for (int j = 128; j >= 1; j--) {
            uint32_t i = end - run - j, raw = __builtin_bswap32(pjit_trace[(i & 0xFFFF) * 2]);
            if (raw >> 31) {                                                    // the router's slow path (runtime_dr.s): {target | bit 31, the caller's lr}
                uint32_t lr = __builtin_bswap32(pjit_trace[(i & 0xFFFF) * 2 + 1]), off = lr - (uint32_t)cpu_state.cache_data;
                uint32_t tag = off < DR_CACHE_BYTES ? cpu_state.tags[off >> DR_HL_SHIFT] : 0xFFFF;
                printf(" >%06X(lr %08X", (unsigned)(raw & 0xFFFFFF), (unsigned)lr);        // the caller's guest address by today's tags (the line may have changed hands since)
                if (tag != 0xFFFF) printf(" ~%06X", (unsigned)(((off >> DR_G2H_SHIFT) | (tag << DR_TAG_SHIFT)) & 0xFFFFFF));
                printf(")");
            } else printf(" %06X:%04X", (unsigned)TR_PC(i), (unsigned)TR_OP(i));
        }
        printf("\n");
    }
#ifdef WTRACE
    {   uint32_t n = buffee_wl_pos, from = n;
        for (uint32_t got = 0; from > 0 && got < 600; ) { from--; got++; }
        printf("WTRACE (%s): %u blitter / copper / display register writes in all; the last %u, oldest first, reg=value/size@PC:", *(volatile uint8_t *)&pjit_trace_frz ? "frozen at the exception" : "NOT frozen", (unsigned)n, (unsigned)(n - from));
        for (uint32_t j = from; j < n; j++) { uint32_t i = j & (WL_N - 1), w = buffee_wl[3 * i]; if ((j - from) % 5 == 0) printf("\n "); printf(" %03X=%X/%u@%X", (unsigned)(w & 0xFFF), (unsigned)buffee_wl[3 * i + 1], (unsigned)(w >> 28), (unsigned)buffee_wl[3 * i + 2]); }
        printf("\n");
    }
#endif
#ifdef PACE
    { extern uint32_t pjit_pace_wraps __attribute__((weak)), pjit_pace_dl[8] __attribute__((weak)), pjit_pace_k __attribute__((weak)), pjit_pace_gap[34] __attribute__((weak));
      printf("PACE: %u counter-wrap resyncs (the guest was away from the interpreter for more than 2.1 s); K %u ARM cycles per 68000 cycle; the virtual clock is %d ns ahead (+) / behind (-) of the counter now\n",
             (unsigned)__builtin_bswap32(pjit_pace_wraps), (unsigned)__builtin_bswap32(pjit_pace_k), (int)(__builtin_bswap32(pjit_pace_dl[0]) - bbb_pmu_cycles()));
      printf("PACE lag: %u times more than 20 us behind the virtual 68000 (a lag is never paid back: the clock moves to now), %u us in total, the worst %u us after guest PC %X; %u of them over 1 ms\n", (unsigned)__builtin_bswap32(pjit_pace_dl[4]), (unsigned)__builtin_bswap32(pjit_pace_dl[3]), (unsigned)(__builtin_bswap32(pjit_pace_dl[5]) / 1000), (unsigned)__builtin_bswap32(pjit_pace_dl[6]), (unsigned)__builtin_bswap32(pjit_pace_dl[7]));
      uint32_t n = __builtin_bswap32(pjit_pace_gap[0]);
      printf("PACE gaps > 134 ms between two interpreted instructions: %u in all; the last %u, oldest first: gap ms @ guest PC of the instruction that took it:", (unsigned)n, (unsigned)(n > 16 ? 16 : n));
      for (uint32_t j = n > 16 ? n - 15 : 1; j <= n; j++) { uint32_t e = (j & 15) * 2 + 2; printf(" %u.%03u@%X", (unsigned)(__builtin_bswap32(pjit_pace_gap[e]) / 1000000), (unsigned)(__builtin_bswap32(pjit_pace_gap[e]) / 1000 % 1000), (unsigned)__builtin_bswap32(pjit_pace_gap[e + 1])); }
      printf("\n"); }
#endif
#ifdef VBLLOG
    { extern uint8_t pjit_vbl_ring[] __attribute__((weak)); extern uint32_t pjit_vbl_pos __attribute__((weak));
      uint32_t total = pjit_vbl_pos / 16, n = total > 16384 ? 16384 : total, first = total - n;
      #define VR(i, w) (((volatile uint32_t *)pjit_vbl_ring)[((((i) & 16383u) * 4) + (w))])
      /* 20 ms windows of the cycle counter (1 ns per count): the governor's lag in each, the gaps between deliveries */
      uint32_t gl[8] = {0}, gt[8] = {0}, gpc[8] = {0}, hist[6] = {0}, gaps[4] = {0}, nwin = 0, wl[16] = {0}, wt[16] = {0}, wpc[16] = {0}, wdt[16] = {0};
      uint32_t t0 = 0, lag0 = 0, tw = 0; int started = 0;
      for (uint32_t i = first; i < total; i++) {
          uint32_t t = VR(i, 0), lag = __builtin_bswap32(VR(i, 3));
          if (!started) { t0 = tw = t; lag0 = lag; started = 1; continue; }
          uint32_t gap = t - VR(i - 1, 0);
          { int w = 0; for (int k = 1; k < 8; k++) if (gl[k] < gl[w]) w = k; if (gap > gl[w]) { gl[w] = gap; gt[w] = (t - t0) / 1000000; gpc[w] = VR(i - 1, 2); } }
          if (gap > 25000000u) gaps[0]++;
          if (gap > 40000000u) gaps[1]++;
          if (gap > 100000000u) gaps[2]++;
          if (t - tw >= 20000000u) {
              uint32_t l = lag - lag0; nwin++;
              hist[l < 100 ? 0 : l < 500 ? 1 : l < 2000 ? 2 : l < 5000 ? 3 : l < 10000 ? 4 : 5]++;
              int w = 0; for (int k = 1; k < 16; k++) if (wl[k] < wl[w]) w = k;
              if (l > wl[w]) { wl[w] = l; wt[w] = (t - t0) / 1000000; wpc[w] = VR(i, 2); wdt[w] = t - tw; }
              tw = t; lag0 = lag;
          }
      }
      printf("VBLLOG: %u exceptions delivered (%u kept); in %u windows of 20 ms the governor lost (us): <100 %u, <500 %u, <2000 %u, <5000 %u, <10000 %u, more %u; gaps between deliveries: >25 ms %u, >40 ms %u, >100 ms %u\n",
             (unsigned)total, (unsigned)n, (unsigned)nwin, (unsigned)hist[0], (unsigned)hist[1], (unsigned)hist[2], (unsigned)hist[3], (unsigned)hist[4], (unsigned)hist[5], (unsigned)gaps[0], (unsigned)gaps[1], (unsigned)gaps[2]);
      printf("VBLLOG worst windows (us lost @ ms into the kept span, window ms, PC of the delivery that closed it):");
      for (int k = 0; k < 16; k++) if (wl[k]) printf(" %u@%u/%ums/%X", (unsigned)wl[k], (unsigned)wt[k], (unsigned)(wdt[k] / 1000000), (unsigned)wpc[k]);
      printf("\n");
      /* the 160 deliveries before the end: time since the previous one in us, vector, PC */
      printf("VBLLOG longest gaps between deliveries (ms @ ms into the span, PC of the delivery before):");
      for (int k = 0; k < 8; k++) if (gl[k]) printf(" %u@%u/%X", (unsigned)(gl[k] / 1000000), (unsigned)gt[k], (unsigned)gpc[k]);
      printf("\n");
      printf("VBLLOG last 40 (dt us:vector@PC):");
      for (uint32_t i = total - (total > 40 ? 40 : total) + 1; i < total; i++) printf(" %u:%X@%X", (unsigned)((VR(i, 0) - VR(i - 1, 0)) / 1000), (unsigned)VR(i, 1), (unsigned)VR(i, 2));
      printf("\n"); }
#endif
#ifdef BLTIMM
    printf("BLTIMM: the CPU waited for the blitter %u times after BLTSIZE writes (%u of them for more than ~1000 polls)\n", (unsigned)buffee_blt_waits, (unsigned)buffee_blt_wait_long);
#endif
    if (pjit_xmem && pjit_trace_frz_p && *(volatile uint8_t *)&pjit_trace_frz) {
        uint32_t pc = 0; for (int k = 1; k <= 16; k++) { uint32_t e = ((pjit_xlog_pos / 8 - k) & 15) * 2; if (pjit_xlog[e] && !(pjit_xlog[e + 1] - 0xF80000 < 0x80000)) { pc = pjit_xlog[e + 1]; break; } }
        printf("SNAPSHOT of guest memory at the exception, %06X..%06X (PC %06X at +512):", (unsigned)(pc - 512), (unsigned)(pc + 128), (unsigned)pc);
        for (int i = 0; i < 320; i++) { if (i % 16 == 0) printf("\n   %06X:", (unsigned)(pc - 512 + 2 * i)); printf(" %04X", (unsigned)__builtin_bswap16(pjit_xmem[i])); }
        printf("\n");
    }
    { printf("VECTORS (guest $00..$7E, chip RAM):"); for (uint32_t a = 0; a < 0x80; a += 2) { if (a % 32 == 0) printf("\n   %02X:", (unsigned)a); printf(" %04X", (unsigned)buffee_peek16(a)); } printf("\n"); }
    { extern uint32_t pjit_vdbg[] __attribute__((weak)); if (pjit_vdbg) { printf("VECREAD (vector: first/second read, recorded when they differ or are 0xAAAAxxxx):"); for (int v = 0; v < 256; v++) { uint32_t a = __builtin_bswap32(pjit_vdbg[2 * v]), b = __builtin_bswap32(pjit_vdbg[2 * v + 1]); if (a || b) printf(" %X:%08X/%08X", v, (unsigned)a, (unsigned)b); } printf("\n"); } }
    {                                                                            // exec's memory list: what the guest found (chip RAM, expansion boards, our region tag)
#define RL(x) ((uint32_t)buffee_peek16(x) << 16 | buffee_peek16((x) + 2))
#define PTR_OK(p) ((p) >= 0x400 && (p) < 0x1000000 && !((p) & 1))                  /* a pointer read from chip RAM worth following (a guest that died early leaves garbage) */
        uint32_t eb = RL(4); printf("MEMLIST (ExecBase %06X):", (unsigned)eb);
        if (PTR_OK(eb)) {
            uint32_t n = RL(eb + 0x142);
            for (int k = 0; k < 10 && n < 0x10000000 && !(n & 1) && n && RL(n); k++, n = RL(n)) printf(" [%06X-%06X attr %04X free %u KB pri %d]", (unsigned)RL(n + 20), (unsigned)RL(n + 24), (unsigned)buffee_peek16(n + 14), (unsigned)(RL(n + 28) >> 10), (int)(int8_t)(buffee_peek16(n + 8) >> 8));
        }
        printf("\n");
#ifdef TASKSTACKS
        /* -DTASKSTACKS: exec's waiting and ready tasks with the top of each stack (Task: type +8 (1 a task, 13 a process), name +10, tc_TrapCode +50, tc_SPReg +54, tc_SPLower +58, tc_SPUpper +62). A task
           that trapped and sits behind a "Program failed" requester still has the return address of the call that went wrong on its stack. */
        for (int w = 0; w < 2 && PTR_OK(eb); w++) {
            uint32_t t = RL(eb + (w ? 0x196 : 0x1A4));
            for (int k = 0; k < 40 && PTR_OK(t) && RL(t); k++, t = RL(t)) {
                uint32_t nm = RL(t + 10), sp = RL(t + 54), up = RL(t + 62);
                printf("TASK %06X %s \"", (unsigned)t, w ? "ready" : "waiting");
                for (int i = 0; i < 24 && PTR_OK(nm & ~1u); i++) { uint8_t c = (uint8_t)(buffee_peek16((nm + i) & ~1u) >> ((nm + i) & 1 ? 0 : 8)); if (!c) break; printf("%c", c >= 32 && c < 127 ? c : '.'); }
                printf("\" type %u SP %06X (stack %06X-%06X%s) trap code %06X:", (unsigned)(buffee_peek16(t + 8) >> 8), (unsigned)sp, (unsigned)RL(t + 58), (unsigned)up,
                       smc_protected(sp) || smc_protected(up - 2) ? ", in a write-protected page" : "", (unsigned)RL(t + 50));
                for (uint32_t a = sp; PTR_OK(sp) && a < sp + 4 * (TASKSTACKS) && a < up; a += 4) printf(" %08X", (unsigned)RL(a));
                printf("\n");
            }
        }
#endif
        {   uint32_t q = PTR_OK(eb) ? RL(eb + 0x17A) : 0, xb = 0;               // expansion.library's BoardList: the boards it found (ConfigDev: flags +14, ExpansionRom +16, BoardAddr +32, BoardSize +36)
            for (int k = 0; k < 40 && PTR_OK(q) && RL(q); k++, q = RL(q)) { uint32_t nm = RL(q + 10); if (PTR_OK(nm) && RL(nm) == 0x65787061u) { xb = q; break; } }       // "expa"
            printf("EXPANSION.LIBRARY %06X:", (unsigned)xb);
            if (xb) { uint32_t c = RL(xb + 0x3C); for (int k = 0; k < 8 && PTR_OK(c) && RL(c); k++, c = RL(c)) printf(" [ConfigDev %06X flags %02X type %02X prod %02X mfr %04X addr %06X size %06X]", (unsigned)c, (unsigned)(buffee_peek16(c + 14) >> 8), (unsigned)(buffee_peek16(c + 16) >> 8), (unsigned)(buffee_peek16(c + 16) & 0xFF), (unsigned)buffee_peek16(c + 20), (unsigned)RL(c + 32), (unsigned)RL(c + 36)); }
            printf("\n"); }
        printf("AUTOCONFIG after the run, $E80000:"); for (uint32_t a = 0xE80000; a < 0xE80010; a += 2) printf(" %04X", read_BE_word(a));
        printf("; first word of $200000..$9FFFFF by megabyte (value, R = write / read-back works):"); for (uint32_t mb = 2; mb < 10; mb++) { uint32_t ad = mb * 0x100000 + 0x1000; uint16_t o = read_BE_word(ad), t; write_BE_word(ad, 0x5A5A); t = read_BE_word(ad); if (t == 0x5A5A) { write_BE_word(ad, 0xA5A5); t = read_BE_word(ad) == 0xA5A5 ? 1 : 0; } else t = 0; write_BE_word(ad, o); printf(" %04X%s", o, t ? "R" : ""); } printf("\n");
        { uint32_t first = 0, last = 0, hits = 0;                                    // every 64 KB of the Zorro II space (+ the slow RAM window): write / read-back
          for (uint32_t ad = 0x200000; ad < 0xE00000; ad += 0x10000) { uint32_t q = ad + 0x2000; uint16_t o = read_BE_word(q); write_BE_word(q, 0x5A5A); int ok = read_BE_word(q) == 0x5A5A; if (ok) { write_BE_word(q, 0xA5A5); ok = read_BE_word(q) == 0xA5A5; } write_BE_word(q, o); if (ok) { if (!hits++) first = ad; last = ad; } }
          printf("RAM64K: %u of the 64 KB blocks in $200000-$DFFFFF hold RAM (first %06X last %06X)\n", (unsigned)hits, (unsigned)first, (unsigned)last); }
    }
    printf("LASTEXC (oldest first):"); for (int k = 16; k >= 1; k--) { uint32_t e = ((pjit_dlog_pos / 8 - k) & 31) * 2; printf(" %X@%X", (unsigned)pjit_dlog[e], (unsigned)pjit_dlog[e + 1]); } printf("\n");
    printf("MAPROM: %s; %u guest writes there dropped\n", maprom_sealed ? "sealed (a staged Kickstart)" : buffee_rom_on_bus ? "off ($F80000-$FFFFFF is the host's bus)" : "writable (the host's ROM area copied)", (unsigned)buffee_rom_writes);
    printf("ABORTS: %u bus errors, %u address errors delivered to the guest; the last at guest PC %08X, address %08X\n", (unsigned)buffee_abort_bus, (unsigned)buffee_abort_addr, (unsigned)buffee_abort_last_pc, (unsigned)buffee_abort_last_addr);
    if (sample_n) {
        unsigned k;

        printf("PROF: %u samples: pace governor %u, other host code %u, slot cache %u, blocks %u; guest megabytes (not blocks):", (unsigned)sample_n, (unsigned)prof_pace,
               (unsigned)prof_other, (unsigned)prof_slot, (unsigned)prof_blk);
        for (k = 0; k < 17; k++) if (prof_mb[k]) printf(" %X:%u", k, (unsigned)prof_mb[k]);
        printf("; host PCs outside the caches:");
        for (unsigned i = 0; i < PROF_TOP; i++) {                     // (most first)
            unsigned b = 0;
            for (k = 1; k < PROF_TOP; k++) if (prof_top[k].n > prof_top[b].n) b = k;
            if (!prof_top[b].n) break;
            printf(" %08X x%u", (unsigned)prof_top[b].pc, (unsigned)prof_top[b].n);
            prof_top[b].n = 0;
        }
        printf("\n");
    }
#ifdef FREEZEWATCH
    printf("FREEZE: %u stretches of over 200 ms without an exception delivered, %u missed IPL edges (the last at cycle %08X), %u ticks late (the worst %u ms); the last 8, oldest first:\n",
           (unsigned)fw_n, (unsigned)fw_missed, (unsigned)fw_missed_c, (unsigned)fw_late, (unsigned)(fw_late_max / 1000000u));
    for (uint32_t j = fw_n > 8 ? fw_n - 8 : 0; j < fw_n; j++) {
        uint32_t k = j & 7;
        printf("  cycles %08X..%08X (%u ms), %u ticks; first tick: host PC %08X, guest PC %06X, SR %04X, latched level %u, IPL pins %u, irq_flag %u, INTENAR %04X INTREQR %04X\n",
               (unsigned)fw_log[k].c_begin, (unsigned)fw_log[k].c_end, fw_log[k].c_end ? (unsigned)((fw_log[k].c_end - fw_log[k].c_begin) / 1000000u) : 0u, (unsigned)fw_log[k].ticks,
               (unsigned)fw_log[k].host, (unsigned)fw_log[k].guest, (unsigned)fw_log[k].sr, (unsigned)fw_log[k].latched, (unsigned)fw_log[k].pins, (unsigned)fw_log[k].flag,
               (unsigned)fw_log[k].intena, (unsigned)fw_log[k].intreq);
    }
    printf("FREEZE host PCs while frozen:");
    for (uint32_t k = 0; k < 8; k++) if (fw_top[k].n) printf(" %08X x%u", (unsigned)fw_top[k].pc, (unsigned)fw_top[k].n);
    printf("\n");
#endif
    {

        printf("TIER: blocks translated %u, tier builds %u rebuilds %u, promotions refused for now %u, router %u, interpret-one %u; short branches predicated %u, not %u\n",
               (unsigned)pjit_blk.n_translated, (unsigned)pjit_blk.tier_builds, (unsigned)pjit_blk.tier_rebuilds, (unsigned)pjit_blk.tier_pause, (unsigned)pjit_blk.n_route,
               (unsigned)pjit_blk.n_one, (unsigned)pjit_blk.n_pred, (unsigned)pjit_blk.n_pred_no);
    }
#ifdef FILLSTAT
    {
        // per instruction filled: n guest words, w ARM words of its slots that are not NOPs. In 2n words a span holds w <= 2n; a longer one keeps 2n - 1 words in place,
        // a `b` to an overflow area that holds the rest and a `b` back: 2n + (w - 2n + 2) words.
        extern uint32_t pjit_fillstat[6][32];
        uint32_t total = 0, fits = 0, now = 0, dense = 0, used = 0;

        printf("FILLSTAT: instructions filled by guest words (n) and ARM words that are not padding (w)\n");
        for (uint32_t n = 1; n <= 5; n++) {
            uint32_t row = 0;
            for (uint32_t w = 0; w < 32; w++) row += pjit_fillstat[n][w];
            if (!row) continue;
            printf("  n=%u%s: %u, w =", (unsigned)n, n == 5 ? "+" : "", (unsigned)row);
            for (uint32_t w = 0; w < 32; w++)
                if (pjit_fillstat[n][w]) printf(" %u:%u", (unsigned)w, (unsigned)pjit_fillstat[n][w]);
            printf("\n");
            for (uint32_t w = 0; w < 32; w++) {
                uint32_t c = pjit_fillstat[n][w];
                total += c;
                used += c * w;
                now += c * (DR_SLOT_BYTES / 4) * n;
                if (w <= 2 * n) fits += c, dense += c * 2 * n;
                else dense += c * (w + 2);
            }
        }
        if (total)
            printf("FILLSTAT: %u instructions, %u (%u%%) fit 2 words per halfword; %u words of code, %u words of slots now, %u with 2-word slots and overflow (%u%%)\n",
                   (unsigned)total, (unsigned)fits, (unsigned)(fits * 100u / total), (unsigned)used, (unsigned)now, (unsigned)dense, (unsigned)(dense * 100u / now));
    }
#endif
    printf("SLOTS: 2-word; %u instructions placed, %u longer than their span (interpreted, the last %04X)\n", (unsigned)pjit_place.fit, (unsigned)pjit_place.interp, (unsigned)pjit_place.op);
    printf("LINKS: %u direct links written, %u lines evicted by another address, %u lines invalidated with them (they held links), %u lines hold links now\n",
           (unsigned)pjit_arena.links.made, (unsigned)pjit_arena.links.evictions, (unsigned)pjit_arena.links.invalidated, (unsigned)pjit_arena.links.count);
    if (buffee_noswap) {
        unsigned j, k, best;

        printf("BUS: no byte swapper; %u accesses to the Amiga's address space emulated, %u of them in C (%u alignment faults):", (unsigned)buffee_bus_traps, (unsigned)buffee_bus_traps_c, (unsigned)buffee_bus_align);
        for (j = 0; j < 10; j++) {                                    // the ten most frequent
            for (best = 0, k = 1; k < sizeof bus_c_forms / sizeof bus_c_forms[0]; k++) if (bus_c_forms[k].n > bus_c_forms[best].n) best = k;
            if (!bus_c_forms[best].n) break;
            printf(" %08X/%03X x%u", (unsigned)bus_c_forms[best].ins, (unsigned)bus_c_forms[best].psr, (unsigned)bus_c_forms[best].n);
            bus_c_forms[best].n = 0;
        }
        printf("\n");
    }
    printf("STATE: guest SR %04X, irq_level %u, irq_flag %u, flush_req %u, IPL pins %u; Amiga INTENAR %04X INTREQR %04X DMACONR %04X VPOSR %04X\n", (unsigned)__builtin_bswap16(cpu_state.sr), (unsigned)(cpu_state.irq_level & 0xFF), (unsigned)(cpu_state.irq_flag & 0xFF), (unsigned)(cpu_state.flush_req & 0xFF), buffee_ipl(),
           (unsigned)__builtin_bswap16(*(volatile uint16_t *)0xDFF01C), (unsigned)__builtin_bswap16(*(volatile uint16_t *)0xDFF01E), (unsigned)__builtin_bswap16(*(volatile uint16_t *)0xDFF002), (unsigned)__builtin_bswap16(*(volatile uint16_t *)0xDFF004));
}

void bbb_exit(uint32_t code)
{
    static uint32_t exits;                                                          // (bss: zero again when the payload restarts)
    void WatchdogFeed(void);
    WatchdogFeed();                                                                 // (the report runs with IRQs masked: no heartbeat)
    printf("[BUFFEE] exit %u\n", (unsigned)code);
    if (!exits++ && pjit_dt == pjit_arena.dt) buffee_report();
    WatchdogFeed();                      // a fault inside the report comes back here: no second report, straight back to the bootloader                                  // r5 is the dispatch table only once a guest was set up (pjit_cache_init)
    /* the PC sampler (INTC line 3, the PMU counter overflow) must not outlive the payload: the bootloader's IRQ handler does not know line 3 and would take it forever */
    __asm__ volatile("mcr p15, 0, %0, c9, c14, 2" :: "r"(0xFFFFFFFFu));              // PMINTENCLR: no counter raises an interrupt
    __asm__ volatile("mcr p15, 0, %0, c9, c12, 3" :: "r"(0xFFFFFFFFu));              // PMOVSR: clear the overflow flags
    REG32(INTC + 0x8C) = 1u << 3;                                                    // MIR_SET0: line 3 masked again
    CP15DCacheCleanFlush();
    bbb_return(code);
    for (;;) { }
}

void bbb_fault_dump(const uint32_t *regs)
{
    for (int i = 2; i < 13; i += 4) {
        for (int k = i; k < i + 4 && k < 13; k++) printf(" r%d=%08X", k, (unsigned)regs[k]);
        printf("\n");
    }
    const uint32_t *pc = (const uint32_t *)(regs[1] - 8);
    for (int k = -6; k <= 2; k++) printf("[FAULT] %08X: %08X%s\n", (unsigned)(pc + k), (unsigned)pc[k], k == 0 ? "  <--" : "");
}
void bbb_fault_exit(void) { bbb_exit(1); }
void qemu_exit(void) { bbb_exit(0); }
__attribute__((weak)) void pjit_test_exit(unsigned d0) { (void)d0; }
