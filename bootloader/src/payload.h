/* payload.h -- PJIT, the program the runtime starts: loading it from the flash (or storing one received over XMODEM), the MapROM image and the boot
   information it reads, starting it. */
#ifndef PAYLOAD_H
#define PAYLOAD_H
#include <stdint.h>

#define RX_BUF 0x90000000u              /* where a bundle or an image is received or read from the flash before it is unpacked or stored */

enum { SLOT_EMPTY, SLOT_GOOD, SLOT_BAD, SLOT_NONE = 0xFF };
typedef struct { uint8_t state[2], booted; uint32_t seq[2]; } pjit_slots_t;     /* [0] PJIT slot 1, [1] slot 2 (miniboot/slot.h) */
extern pjit_slots_t pjit_slots;

int  PJITLoad(void);                    /* the staged boot's choice of slot, unpacked: 0 when it is ready to run (otherwise the reason is printed) */
void PJITScanSlots(void);               /* pjit_slots from the slots' headers */
uint32_t PJITNextSeq(void);             /* the sequence number for the next bundle stored */
int  PJITStore(int slot, const void* src, uint32_t len, uint32_t iface, const char* build);   /* slot 0 or 1 (PJIT 1, 2); iface 0: this runtime's */
void PJITEraseSlot(int slot);
int  PJITFromMemory(const void* src, uint32_t len);        /* a bundle already in the DRAM, unpacked (not stored): 0 when it is ready to run */
void PJITFromXMODEM(void);              /* none in the flash: slot 1 over XMODEM-1K, stored, then a reset */
int  PreloadROM(void);                  /* a MapROM image from the flash into the DRAM ahead of StageROM (it uses no bus); none there: this boot runs the Amiga's own ROM */
int  StageROM(void);                    /* the MapROM image into the DRAM (unless PreloadROM put it there) and the boot information for the payload: 0 when done or not wanted */
void PJITRunOnce(void);                 /* the RN frame: a bundle over XMODEM run from RAM; ends in a reset of the board */
void PJITRun(int clean_reset);          /* runs the loaded payload, again after each Amiga reset; clean_reset: pulse the Amiga's RESET and calibrate first */

#endif
