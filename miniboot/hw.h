/*
 * hw.h -- the little hardware the bootloader uses: the watchdog, a millisecond clock, UART0, the SPI flash, the board's reset.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#ifndef HW_H
#define HW_H
#include <stdarg.h>
#include <stdint.h>

void gp_supply_on(void); /* the GreenPAK's supply (ball M1) driven high, never turned off */

void wdt_start(void);
void wdt_feed(void);

void timer_start(void);
uint32_t ms_since(uint32_t t0); /* t0 from ticks() */
uint32_t ticks(void);

void uart_init(void);
void uart_putc(int c);
void uart_puts(const char *s);
void uart_printf(const char *fmt, ...); /* %s %c %u %d %x %08x, nothing else */

void spi_init(void);
void spi_abort(void);                                     /* a transfer the interrupted code may have left half done */
void flash_read(uint32_t addr, void *buf, uint32_t len);
void flash_erase4k(uint32_t addr);                        /* feeds the watchdog */
void flash_program(uint32_t addr, const void *buf, uint32_t len); /* within one 256-byte page */
void flash_write(uint32_t addr, const void *buf, uint32_t len);   /* any length, page by page, onto erased flash */
void flash_erase(uint32_t addr, uint32_t len);            /* whole 4 KB sectors, feeding the watchdog */

void board_reset(void) __attribute__((noreturn));         /* a warm software reset: PRM_RSTST says so at the next boot */

#endif
