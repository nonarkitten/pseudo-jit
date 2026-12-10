/* busclock.h -- the Amiga's bus clock (CLK7) as the PRU measures it, the host it identifies, and the E clock the PRU makes from it. */
#ifndef BUSCLOCK_H
#define BUSCLOCK_H

double BusClockMHz(int full, int (*stop)(void)); /* the bus clock for the GPMC timing, per the settings (full: always the 40 ms measurement), after waiting as
                                                    long as it takes for a steady one above 4 MHz (stop(): ESC); 0 when stopped */
double BusClockWhileHeld(int (*stop)(void));     /* measured again and again until the host lets RESET and HALT go: the last steady kHz, 0 none, -1 stopped */
const char *HostName(void);                      /* the machine the stored clock identifies */
int HostIsAmiga(void);                           /* that machine is an Amiga (PAL, NTSC, or an AdSPEED's doubled clock) */
void StartEClock(void);                          /* ends the measurement, starts the PRU's main loop (the E clock, VMA / VPA) */
void RestartPRU(void);                           /* resets the PRU and starts it again */

#endif
