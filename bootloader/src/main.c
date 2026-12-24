/*
 * main.c -- the runtime, the staged boot's second stage (docs/buffee/BOOT_STAGES.md): bring the hardware up, run the self-test, start PJIT from its slot.
 * With no PJIT in the flash it waits for one over XMODEM-1K and resets, whatever the test of the lines to the Amiga found; a failed self-test then stops the
 * boot, with the UART service still listening. Started from a debugger it serves the JTAG installer's requests instead. docs/buffee/BOOT_SEQUENCE.md
 * describes the steps.
 *
 * A first boot (the EEPROM had no settings, or the settings asked for it) runs the full self-test and prints the whole report; the first boot that passes switches
 * both off and saves that. Later boots run the short test and print one line.
 *
 * A board with no clock from a host is on a bench (a programming jig): it gets only what it needs to take its images. The DDR's and the flash's checks, PJIT over
 * XMODEM when the flash has none, and the UART service's frames; no full test, no Amiga, and nothing written to the EEPROM, so the first boot in an Amiga is
 * still the first boot.
 *
 * Copyright (c) 2020-2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "cp15.h"
#include "main.h"
#include "irq.h"
#include "gpak.h"
#include "post.h"
#include "busclock.h"
#include "payload.h"
#include "amiga.h"
#include "request.h"
#include "stage.h"
#include "frame.h"

const char* Version = STR(VERSION);
boot_t boot;
log_t console_log __attribute__((section(".log")));           /* everything printed, for a debugger: clib/init.s puts its address at 0x402F0424; in the OCMC RAM
                                                                   (linker.lds), which a debugger reads through the AHB-AP with the core running */
uint32_t jtag_entry[2] = { 1, 0 };                              /* r0, r1 at the entry (clib/init.s; initialised, so it is in .data and not cleared with .bss) */

static const char* const eeprom_why[] = { "", "blank", "damaged (CRC)", "not found" };     /* by CFG_* */

static const pin_muxing_t reset_pins[] = {
    { PINMUX_CONF_UART1_RTSN,  (PIN_CFG_INEN | PIN_CFG_PTUP | PIN_CFG_M7) }, /* HALT gpio0_13 */
    { PINMUX_CONF_MCASP0_AXR0, (PIN_CFG_INEN | PIN_CFG_PTUP | PIN_CFG_M7) }, /* RESET gpio3_16 */
    { 0xFFFFFFFF, 0xFFFFFFFF },
};

static const pin_muxing_t i2c_pins[] = {
    { PINMUX_CONF_I2C0_SCL, (PIN_CFG_INEN | PIN_CFG_PTUP | PIN_CFG_M0) },
    { PINMUX_CONF_I2C0_SDA, (PIN_CFG_INEN | PIN_CFG_PTUP | PIN_CFG_M0) },
    { 0xFFFFFFFF, 0xFFFFFFFF },
};

static const char* banner =
"              ____ ______________\n"
"  ______     |    |   \\__    ___/\n"
"  \\  __ \\    |    |   |#|    |###\n"
"  |  |_) )\\__|    |   |#|    |#\n"
"  |   __/\\________|___|#|____|#\n"
"  |__|###  #############  #####\n"
"    ###\n\n";

uint8_t _getchar(void) { return UART0Read(); }
void _putchar(uint8_t ch) { console_log.buf[console_log.head++ % LOG_SIZE] = ch; UART0Write(ch); }

static void InitResetHalt(void) {
    InitGPIO();
    GPSupplyOn();                                               /* the GreenPAK's supply on a v0.8 (ball M1): driven, not the pad's pull-up */
    AssertReset();
    config_mux(reset_pins);
}

static void InitI2C(int bps) {
    I2C0Init(bps);
    config_mux(i2c_pins);
}

static void Fail(const char* what) {
    printf("Self-test: %s\n", what);
    boot.post = POST_FAILED;
}

/* Nothing more to do: the UART service still takes frames (RN runs a bundle sent over XMODEM, EX resets the board), the watchdog is fed, an Amiga reset is
   still noticed. */
static void Idle(void) {
    for (;;) {
        IRQPoll();
        WatchdogFeed();
        if (stage_ho && stage_ho->request == FRAME_CMD('R', 'N')) PJITRunOnce();
        if (stage_ho && stage_ho->request == FRAME_CMD('E', 'X')) { UART0Flush(); Reset(); }
        StageFrame();
    }
}

int main(void) {
    int first, full, ready, looked, pjit, good, bench = 0, tried = 0, store_ok, jtag = jtag_entry[0] == JTAG_MAGIC;

    StageStart();
    if (console_log.magic != LOG_MAGIC || console_log.size != LOG_SIZE) console_log.head = 0;     /* (after a reset of the board the log goes on: dmesg) */
    console_log.magic = LOG_MAGIC;
    console_log.size = LOG_SIZE;
    InitResetHalt();
    InitDMTimer();
    InitPERPLL();
    InitL3L4Wakeup();
    InitUART0(115200);
    InitPRU();                                                  /* the PRU starts measuring the bus clock now */
    InitSPI(24000000);
    SetEcho(1);

    InitI2C(100000);
    boot.eeprom = LoadConfigEEPROM();
    if (boot.eeprom == CFG_LOADED && settings.trial_untested && !jtag) {     /* the settings trial, before anything uses them (the ARM's clock first) */
        if (settings.trial_tried) {
            printf(LoadConfigPrevious() ? "settings: the ones saved last did not boot: the defaults instead\n"
                                        : "settings: the ones saved last did not boot: back to the ones before\n");
            SaveConfigEEPROM();
        } else {
            settings.trial_tried = 1;
            tried = 1;
            SaveConfigEEPROM();
            printf("settings: on trial (new)\n");
        }
    }
    first = settings.first_boot;
    full = first || settings.post_full;
    console_verbose = first || settings.boot_verbose || jtag;
    printTimeStamp = console_verbose;
    if (console_verbose) printf("%s", banner);
    printf("\nBuffee runtime %s (%s %s) slot %lu\n", Version, __DATE__, __TIME__, stage_ho ? (unsigned long)stage_ho->rt_slot : 0ul);
    if (stage_ho) StageNote();                                 /* (into the log: the reset's cause and what the bootloader found) */
    if (boot.eeprom != CFG_LOADED) info("EEPROM %s: default settings\n", eeprom_why[boot.eeprom & 3]);
    if (first) info("First boot: the full self-test and this report; later boots are short and quiet\n");
    if (jtag) info("Started by a debugger: the flash's PJIT is not started\n");

    boot.greenpak = DetectGP();
    if (!boot.greenpak) Fail("no GreenPAK");
    else AmigaFindLanes();                                      /* the board kind from the EEPROM's record, if it has one: the right design before the bus runs */
    boot.pmic = DetectPMIC();                                   /* the ARM's clock: settings.dpll_mul MHz with the PMIC and a good last boot, 300 MHz otherwise */
    info("ARM at %d MHz\n", boot.pmic ? settings.dpll_mul : 300);

    /* The bus clock. The core PLL stays as the ROM set it: L3F 200 MHz, which the PRU and (halved) the GPMC run on, and the GPMC takes as many 20 ns units as fit in the
       host's 4 clocks (GPMCUnits). Every other L3F tried on an A500+ (the PLL set for the host, 198.6-199.3 MHz; 222 MHz through M4; docs/HISTORY.md) made the Kickstart's
       start hang in a bus access on a third to three quarters of the boots, against about 1 in 40 at 200 MHz. The switches below set them again for the tests. */
    boot.bus_mhz = BusClockMHz(full);
    bench = boot.bus_mhz == 0.0 && !jtag && BusClockNone();
    if (bench) printf("No clock from a host: a bench boot (the flash's images only; the first boot in an Amiga runs the full self-test)\n");
    else if (boot.bus_mhz == 0.0) Fail("bus clock");
    else {
        info("Hello %s!\n", HostName());
#if defined(CORE_M4)                                            /* -DCORE_M4=9: L3F = 2000 / CORE_M4 MHz, the divider changed on the fly with the DPLL locked */
#ifdef CORE_M4_VIA                                              /* -DCORE_M4_VIA=9: through that divider first (the same end state reached by two changes) */
        if (SetCoreM4(CORE_M4_VIA)) printf("M4 %d not acknowledged\n", CORE_M4_VIA);
#endif
        if (SetCoreM4(CORE_M4)) printf("M4 %d not acknowledged\n", CORE_M4);
#elif defined(CORE_PLL_HOST)                                    /* -DCORE_PLL_HOST: the DPLL relocked so that the units last the host's 4 clocks (CorePLLFor), after a good last boot */
        if (boot.pmic) {
            int units = GPMCUnits(boot.bus_mhz * 1000.0), mult, div;
            CorePLLFor(boot.bus_mhz * 1000.0, units, &mult, &div);
#ifdef CORE_PLL_M                                               /* -DCORE_PLL_M=952 -DCORE_PLL_N=23: a fixed M / N instead */
            mult = CORE_PLL_M; div = CORE_PLL_N;
#endif
            InitCorePLL(mult, div, 10);
        }
#endif
        {
            int units = GPMCUnits(boot.bus_mhz * 1000.0);
            info("L3F %.1f MHz: %d GPMC units = 4 bus clocks %+.2f%%\n", CoreM4kHz() / 1000.0, units, (1.0 - units * 4.0 / CoreM4kHz() * boot.bus_mhz * 1000.0 / 4.0) * 100.0);
        }
    }

    InitDDR();
    store_ok = 1;
    if (DDRLineTest()) { Fail("DDR"); store_ok = 0; }
    if (FlashIDTest()) { Fail("SPI flash"); store_ok = 0; }

    StartEClock();
    boot.bus = boot.greenpak && boot.bus_mhz != 0.0;            /* without the GreenPAK or the clock no bus cycle ends (nothing releases WAIT): the Amiga stays in reset */
    if (boot.bus) {
        InitGPMC((float)boot.bus_mhz);
        ReleaseReset();                                         /* the GreenPAK image, the PRU (E clock) and the bus pads are up: the Amiga's reset ends (its CIAs take writes ~200 ms later) */
    } else if (boot.greenpak) ReleaseReset();                   /* no usable clock: the bus stays off, but the host is not held in reset while the board waits (a MiniMig's controller gives up) */
    InitMMU();
    if (full && !bench && boot.post == POST_OK && DDRFullTest() == POST_FAILED) Fail("DDR");

    /* PJIT and a ROM image from the flash are loaded while the host still holds RESET (an Amiga's own power-on reset lasts 200-300 ms) and its chipset then ignores
       writes for about 200 ms: neither uses the Amiga's bus. A ROM copied through the bus waits for the calibration; the boot information, which carries the result of
       the data lines' check, is written once the host lets go. */
    looked = store_ok && boot.post == POST_OK && !jtag;         /* the DDR and the flash passed, nothing else failed: the flash's PJIT slots are searched */
    if (bench) looked = store_ok;                               /* (on a bench the GreenPAK does not matter) */
    pjit = looked && PJITLoad() == 0;
    ready = pjit && !bench && PreloadROM() == 0;
    if (boot.bus) WaitResetReleased(RESET_SETTLE_MS);          /* a host may hold RESET longer (a MiniMig loads its Kickstart first) */
    if (boot.bus) AmigaCheckLanes();                            /* before the first write to the Amiga: the Kickstart's word decides when nothing else did */
    if (ready && settings.maprom_src != MAPROM_RAM) ready = StageROM() == 0;
    if (boot.bus) ASNCalibrate();
    InitIRQ();
    if (boot.bus) irq_reset_cb = ASNCalibrate;
    if (boot.bus && !settings.post_nobus && boot.post == POST_OK && AmigaBusTest()) Fail("the lines to the Amiga");
    if (ready && settings.maprom_src == MAPROM_RAM) ready = boot.post == POST_OK && StageROM() == 0;

    /* A boot that passed ends a first boot; the result decides the ARM's clock next time. The EEPROM is written only when something changed. */
    good = boot.post == POST_OK;
    if (bench) {                                                /* nothing of this boot is the Amiga's: the EEPROM stays as it was (a trial started above is not counted) */
        if (tried) { settings.trial_tried = 0; SaveConfigEEPROM(); }
    } else {
        if (good && first) { settings.first_boot = 0; settings.boot_verbose = 0; settings.is_dirty = 1; }
        if (settings.last_boot_good != good) { settings.last_boot_good = good; settings.is_dirty = 1; }
        if (settings.is_dirty && boot.eeprom != CFG_NO_EEPROM && !jtag) SaveConfigEEPROM();     /* under the debugger only a request writes */
    }
    info("Boot took %0.3f s\n", ReadDMTimerSeconds());

    if (jtag) JTAGService();
    if (looked && !pjit) PJITFromXMODEM();                      /* nothing to start: asked for whatever the bus test found (neither the load nor the store uses the bus) */
    if (bench) { printf("Bench boot: %s; waiting for frames\n", !store_ok ? "the DDR or the flash failed" : "the flash holds a runtime and PJIT"); Idle(); }
    if (boot.post != POST_OK) { printf("The self-test failed: stopped\n"); Idle(); }
    if (!ready) { printf("The ROM image could not be staged: stopped\n"); Idle(); }
    StageGood();
    printf("Starting PJIT\n");
    printTimeStamp = false;
    PJITRun(0);                                                 /* the machine is as the calibration left it (overlay on, DMA off): no second RESET */
    printf("PJIT stopped: resetting the board\n");
    UART0Flush();
    Reset();
    return 0;
}
