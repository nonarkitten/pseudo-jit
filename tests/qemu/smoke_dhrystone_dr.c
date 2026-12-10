/// @file smoke_dhrystone_dr.c
/// @brief Two cached Dhrystone runs (10 and 30), for instruction tracing (tools/study/cyclerun.py).
#define ONLY_DR 1
#define RUNS_A  10
#define RUNS_B  30
#include "smoke_dhrystone.c"
