/*
 * pic.h -- included first in every file of the bootloader (mk/miniboot.mk): every symbol is local to the image, so position-independent code reaches it
 * from the PC rather than through a table of addresses.
 *
 * Copyright (c) 2026 Renee Cousins, the Buffee Project - http://www.buffee.ca
 * Licensed under Creative Commons Attribution-NonCommercial-ShareAlike 4.0 International (see LICENSE).
 */
#pragma GCC visibility push(hidden)
