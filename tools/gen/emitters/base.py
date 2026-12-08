"""The generator's switches (environment variables, set by the Makefile) and the sequence type."""

import os

# PJIT_D0_R4=1: the sequences for block code, which keeps D0 in r4 (like A0-A7 in r6-r13; mk/gen.mk sets it for btables.py). Otherwise D0 is in cpu_t
# like D1-D7, as the interpreter and the slots have it.
D0_R4 = os.environ.get("PJIT_D0_R4", "0") == "1"

# Buffee: the 68K function-code line FC2 (supervisor) is a GPIO (GPIO2_10 = LCD_DATA4) that every SR write
# updates (see _fc_sync); FC1 (IACK) is GPIO2_9, FC0 is tied high on the board
FC_GPIO = os.environ.get("PJIT_FC", "0") == "1"


class Seq(list):
    """A generated sequence. `split` > 0 marks the target layout of the 4-word DT: the first `split` words are
    the opcode's own (register numbers, slot addresses; they go
    in the DT entry and in the cache slot), the rest is a routine shared by every opcode of the family (it
    ends in `bx lr`; the DT entry's last word branches to it). Everything
    that only needs the flat sequence (the simulator, the rule checks, the block tables) sees an ordinary
    list.
    """

    def __init__(self, words=(), split=0):
        super().__init__(words)
        self.split = split
