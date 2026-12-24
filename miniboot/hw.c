/*
 * hw.c -- the bootloader's hardware (hw.h). The registers are in regs.h.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "hw.h"
#include "regs.h"

/* ---- the watchdog ---- */

static void wdt_wait(uint32_t bits) {
    while (WDT_WWPS & bits) ;
}

void wdt_start(void) {
    WDT_WSPR = 0xAAAA; /* stopped while it is set up */
    wdt_wait(1u << 4);
    WDT_WSPR = 0x5555;
    wdt_wait(1u << 4);
    WDT_WCLR = 0; /* no prescaler */
    wdt_wait(1u << 0);
    WDT_WLDR = 0xFFFFFFFFu - WDT_TIMEOUT_TICKS + 1;
    wdt_wait(1u << 2);
    WDT_WCRR = 0xFFFFFFFFu - WDT_TIMEOUT_TICKS + 1;
    wdt_wait(1u << 1);
    WDT_WSPR = 0xBBBB;
    wdt_wait(1u << 4);
    WDT_WSPR = 0x4444;
    wdt_wait(1u << 4);
}

void wdt_feed(void) {
    static uint32_t n;
    if (WDT_WWPS & (1u << 3)) return; /* the last one is still on its way: that is fed enough */
    WDT_WTGR = ++n;                   /* any new value reloads the counter */
}

/* ---- time ---- */

void timer_start(void) {
    CM_WKUP_TIMER1_CLKCTRL = CLKCTRL_ENABLE;
    while (CM_WKUP_TIMER1_CLKCTRL & CLKCTRL_IDLEST) ;
    TIMER1_TIOCP_CFG = 2; /* soft reset */
    while (!(TIMER1_TISTAT & 1)) ;
    TIMER1_TLDR = 0;
    TIMER1_TCRR = 0;
    TIMER1_TCLR = 3; /* start, auto-reload: free running on the 24 MHz crystal */
}

uint32_t ticks(void) {
    return TIMER1_TCRR;
}

uint32_t ms_since(uint32_t t0) {
    return (TIMER1_TCRR - t0) / TICKS_PER_MS;
}

/* ---- UART0: 115200 8N1 from the 48 MHz clock ---- */

static int uart_on;

void uart_init(void) {
    CM_WKUP_UART0_CLKCTRL = CLKCTRL_ENABLE;
    while (CM_WKUP_UART0_CLKCTRL & CLKCTRL_IDLEST) ;
    CONF_UART0_RXD = PAD_RXACTIVE | PAD_PULLUP;
    CONF_UART0_TXD = PAD_PULLUP | PAD_PULL_OFF;
    UART_SYSC = 2; /* soft reset */
    while (!(UART_SYSS & 1)) ;
    UART_IER = 0;
    UART_MDR1 = 7; /* disabled while the divisor is set */
    UART_LCR = 0x83;
    UART_RHR = 26; /* DLL: 48 MHz / 16 / 115200 = 26.04 */
    UART_IER = 0;  /* DLH */
    UART_LCR = 0x03;
    UART_MCR = 0x03;
    UART_FCR = 0x07; /* FIFOs on and cleared */
    UART_MDR1 = 0;   /* 16x */
    uart_on = 1;
}

void uart_putc(int c) {
    while (UART_SSR & SSR_TX_FULL) ;
    UART_RHR = (uint8_t)c;
}

void uart_puts(const char *s) {
    while (*s) {
        if (*s == '\n') uart_putc('\r');
        uart_putc(*s++);
    }
}

static void put_num(uint32_t v, unsigned base, int width) { /* (no division by a variable: there is no libgcc) */
    char b[12];
    int n = 0;
    do {
        if (base == 16) {
            b[n++] = "0123456789ABCDEF"[v & 15];
            v >>= 4;
        } else {
            uint32_t q = (uint32_t)((uint64_t)v * 0xCCCCCCCDu >> 35); /* v / 10, as -Os would otherwise call the library for it */
            b[n++] = (char)('0' + v - q * 10);
            v = q;
        }
    } while (v);
    while (n < width) b[n++] = '0';
    while (n) uart_putc(b[--n]);
}

void uart_printf(const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    for (; *fmt; fmt++) {
        if (*fmt != '%') {
            if (*fmt == '\n') uart_putc('\r');
            uart_putc(*fmt);
            continue;
        }
        int width = 0;
        fmt++;
        while (*fmt >= '0' && *fmt <= '9') width = width * 10 + *fmt++ - '0';
        switch (*fmt) {
        case 's': uart_puts(va_arg(ap, const char *)); break;
        case 'c': uart_putc(va_arg(ap, int)); break;
        case 'u': put_num(va_arg(ap, uint32_t), 10, width); break;
        case 'd': {
            int32_t v = va_arg(ap, int32_t);
            if (v < 0) uart_putc('-'), v = -v;
            put_num((uint32_t)v, 10, width);
            break;
        }
        case 'x': put_num(va_arg(ap, uint32_t), 16, width); break;
        default: uart_putc(*fmt); break;
        }
    }
    va_end(ap);
}

/* ---- the SPI flash on McSPI0, channel 0, 48 MHz, 8-bit words, the chip select held by FORCE for a whole command ---- */

static uint32_t conf;

void spi_init(void) {
    CM_PER_SPI0_CLKCTRL = CLKCTRL_ENABLE;
    while (CM_PER_SPI0_CLKCTRL & CLKCTRL_IDLEST) ;
    CONF_SPI0_SCLK = PAD_RXACTIVE;
    CONF_SPI0_D0 = PAD_RXACTIVE | PAD_PULLUP;
    CONF_SPI0_D1 = PAD_RXACTIVE | PAD_PULLUP;
    CONF_SPI0_CS0 = PAD_RXACTIVE;
    spi_abort();
}

void spi_abort(void) {
    SPI_SYSCONFIG = 2; /* soft reset: whatever was half done ends here */
    while (!(SPI_SYSSTATUS & 1)) ;
    SPI_SYSCONFIG = 0x308;  /* clocks always on, no idle */
    SPI_MODULCTRL = 1;      /* master, one channel, the chip select by SPIEN */
    SPI_XFERLEVEL = 0;
    conf = 3u << 25          /* chip-select time 2.5 clocks */
           | 1u << 16        /* transmit on D1, receive on D0 */
           | (8u - 1) << 7   /* 8-bit words */
           | 1u << 6;        /* chip select active low; clock divider 0: 48 MHz; mode 0 */
    SPI_CH0CONF = conf;
}

static void cs(int on) {
    if (on) {
        SPI_CH0CTRL = 1;
        SPI_CH0CONF = conf | CONF_FORCE;
    } else {
        SPI_CH0CONF = conf;
        SPI_CH0CTRL = 0;
    }
}

static uint8_t xfer(uint8_t b) {
    while (!(SPI_CH0STAT & STAT_TXS)) ;
    SPI_TX0 = b;
    while (!(SPI_CH0STAT & STAT_RXS)) ;
    return (uint8_t)SPI_RX0;
}

static void cmd_addr(uint8_t cmd, uint32_t addr) {
    xfer(cmd);
    xfer(addr >> 16);
    xfer(addr >> 8);
    xfer(addr);
}

static uint8_t status(void) {
    cs(1);
    xfer(0x05);
    uint8_t s = xfer(0);
    cs(0);
    return s;
}

static void wait_ready(void) { /* write in progress: a page program takes about 1 ms, a 4 KB erase up to 0.4 s */
    while (status() & 1) wdt_feed();
}

static void write_enable(void) {
    cs(1);
    xfer(0x06);
    cs(0);
}

void flash_read(uint32_t addr, void *buf, uint32_t len) {
    uint8_t *p = buf;
    wait_ready();
    cs(1);
    cmd_addr(0x0B, addr); /* fast read: the command every flash takes at 48 MHz */
    xfer(0);              /* its dummy byte */
    while (len--) *p++ = xfer(0);
    cs(0);
}

void flash_erase4k(uint32_t addr) {
    wait_ready();
    write_enable();
    cs(1);
    cmd_addr(0x20, addr & ~0xFFFu);
    cs(0);
    wait_ready();
}

void flash_program(uint32_t addr, const void *buf, uint32_t len) {
    const uint8_t *p = buf;
    wait_ready();
    write_enable();
    cs(1);
    cmd_addr(0x02, addr);
    while (len--) xfer(*p++);
    cs(0);
    wait_ready();
}

void flash_write(uint32_t addr, const void *buf, uint32_t len) {
    const uint8_t *p = buf;
    while (len) {
        uint32_t n = 256 - (addr & 255);
        if (n > len) n = len;
        flash_program(addr, p, n);
        addr += n, p += n, len -= n;
        wdt_feed();
    }
}

void flash_erase(uint32_t addr, uint32_t len) {
    for (uint32_t a = addr & ~0xFFFu; a < addr + len; a += 0x1000) {
        flash_erase4k(a);
        wdt_feed();
    }
}

/* ---- the GreenPAK's supply ----
   Ball M1 powers a v0.8's GreenPAK (it is not connected on a v0.6). A reset of the board tri-states it, and until it is driven the GreenPAK has only the pad's
   pull-up, while the Amiga's lines, pulled up to 5 V, push current into its pins through their protection diodes: more than the 1 mA an input pin takes.
   So it is the first thing the bootloader does, and nothing drives it low or lets it go again. Its level first, then the output: the pull-up already holds
   it high. */

void gp_supply_on(void) {
    CM_PER_GPIO2_CLKCTRL = CLKCTRL_ENABLE;
    while (CM_PER_GPIO2_CLKCTRL & CLKCTRL_IDLEST);
    GPIO2_SETDATAOUT = GP_SUPPLY;
    GPIO2_OE &= ~GP_SUPPLY;
}

/* ---- reset ---- */

void board_reset(void) {
    for (uint32_t t0 = uart_on ? ticks() : 0; uart_on && !(UART_LSR & LSR_TX_EMPTY) && ms_since(t0) < 50;) ; /* what is said before the reset gets out */
    PRM_RSTCTRL = RSTCTRL_WARM_SW;
    for (;;) ;
}

/* what the compiler may call for a structure copy or a zeroed array */
void *memcpy(void *d, const void *s, unsigned n) {
    uint8_t *a = d;
    const uint8_t *b = s;
    while (n--) *a++ = *b++;
    return d;
}

void *memset(void *d, int c, unsigned n) {
    uint8_t *a = d;
    while (n--) *a++ = (uint8_t)c;
    return d;
}
