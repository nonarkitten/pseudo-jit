/// @file bbb_blocks_cf.c
/// @brief bbb_blocks.c on the same 40 segments with constant folding applied (tools/study/blockbench.py --opts=cfold --like=...): what folding does on the
/// hardware. `make bbb-bbb_blocks_cf`.
#define SEGS_HEADER "blocks_data_cf.h"
#include "bbb_blocks.c"
