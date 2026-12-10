/*
 * settings.c -- the settings page of the menu: the EEPROM settings (config.h) as a numbered list, one value changed at a time. Changes are used from then on
 * (by the next PJIT started from the menu); leaving the page offers to save them in the EEPROM, otherwise they last until the board is reset. What a typed
 * value means: settings_set.c.
 *
 * Copyright (c) 2020-2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#include "console.h"
#include "main.h"

#define MAX_REGIONS 4

static const char *const maprom_names[] = {"off", "flash", "copy"}; /* by MAPROM_* */

/* the regions as they are typed, into out (room for MAX_REGIONS of them) */
static void ShowRegions(char *out) {
    uint8_t f;
    int k;

    if (!settings.mem_region[0].size_log2) {
        sprintf(out, "none");
        return;
    }
    for (k = 0; k < MAX_REGIONS && settings.mem_region[k].size_log2; k++) {
        f = settings.mem_region[k].flags;
        out += sprintf(out, "%s%lX/%lu%s%s%s", k ? "," : "", (unsigned long)settings.mem_region[k].base_mb << 20,
            (unsigned long)(1ul << (settings.mem_region[k].size_log2 - 20)), (f & 2) ? "B" : "", (f & 1) ? "I" : "", (f & 4) ? "F" : "");
    }
}

void SettingsShow(void) {
    uint32_t base = (uint32_t)settings.maprom_base_64k << 16, size = 1u << settings.maprom_size_log2;
    char v[72];

    printf("\nSETTINGS\n");
    printf(" 1. MapROM              %-20s [off|flash|copy]\n", maprom_names[settings.maprom_src % 3]);
    sprintf(v, "%06lX", (unsigned long)base);
    printf(" 2. MapROM address      %-20s [hex]\n", v);
    sprintf(v, "%lu KB", (unsigned long)(size >> 10));
    printf(" 3. MapROM size         %-20s [64|128|256|512|1024]\n", v);
    ShowRegions(v);
    printf(" 4. Fast RAM            %-20s [0|BASE/MB[B][I][F],...]\n", v);
    sprintf(v, "%u %%", (unsigned)settings.pace);
    printf(" 5. Pace                %-20s [0-255]\n", v);
    sprintf(v, settings.post_checkclk ? "measured %0.3f MHz" : "%0.3f MHz", settings.kHz * 0.001);
    printf(" 6. Bus clock           %-20s [0|5-16 MHz]\n", v);
    sprintf(v, "%u MHz", (unsigned)settings.dpll_mul);
    printf(" 7. ARM clock           %-20s [300-1100]\n", v);
    sprintf(v, "%u.%02u V", settings.pmic_voltage / 100, settings.pmic_voltage % 100);
    printf(" 8. ARM core voltage    %-20s [0.90-1.45]\n", v);
    printf(" 9. Boot report         %-20s [quiet|verbose]\n", settings.boot_verbose ? "verbose" : "quiet");
    sprintf(v, "%s %s", settings.post_full ? "full" : "short", settings.post_nobus ? "nobus" : "bus");
    printf("10. Self-test           %-20s [short|full] [bus|nobus]\n", v);
    printf("11. Restore the defaults\n");
    printf(" 0. Back\n");
}

void SettingsMenu(void) {
    char v[48];
    int changed = 0, item;

    for (;;) {
        SettingsShow();
        item = MenuChoice();
        if (item == 0) break;
        if (item == ITEM_DEFAULTS) {
            if (Confirm("Restore the default settings")) {
                config_set_defaults(&settings);
                changed = 1;
            }
        } else if (item >= 1 && item < ITEM_DEFAULTS) {
            changed |= SettingsSet(item, Ask("New value: ", v, sizeof v));
        }
    }
    if (!changed) return;
    if (Confirm("Save the settings in the EEPROM")) SaveConfigEEPROM();
    else
        printf("Kept until the board is reset\n");
}
