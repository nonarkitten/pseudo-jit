/* settings_set.h -- the settings changed from text (settings_set.c): one numbered item at a time, and the numbers in a value. */
#ifndef SETTINGS_SET_H
#define SETTINGS_SET_H
#include <stdint.h>

#define ITEM_DEFAULTS 11                            /* the settings entry that restores the defaults; 1 .. ITEM_DEFAULTS - 1 are values */
int      SettingsSet(int item, const char* v);      /* one setting from what was typed: 1 if it changed */
int      ParseHex(const char* s, uint32_t* v);      /* hex digits, an optional leading $ or 0x: 1 if there were any */
int      SettingsFrame(uint16_t cmd, int eeprom);  /* the UART service's frame cmd (FRAME_CMD) applied to `settings` and saved, its answer printed: 0 when cmd is not one of
                                                       the settings' frames. eeprom: the board has one (0: answered FAIL) */
int      ParseFixed(const char* s, int scale, int32_t* v);  /* a decimal number with up to log10(scale) decimals, times scale ("7.09", 1000 -> 7090): 1 if there were digits */

#endif
