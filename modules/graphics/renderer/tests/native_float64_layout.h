#pragma once

// Each slot is a uint4 with the low/high binary64 words of the real then imaginary component.
#define LUDUS_FP64_VALUE 0
#define LUDUS_FP64_OTHER 1
#define LUDUS_FP64_SUM 2
#define LUDUS_FP64_DIFFERENCE 3
#define LUDUS_FP64_PRODUCT 4
#define LUDUS_FP64_QUOTIENT 5
#define LUDUS_FP64_CONJUGATE 6
#define LUDUS_FP64_SCALED 7
#define LUDUS_FP64_MODULI 8
#define LUDUS_FP64_ROOT 9
#define LUDUS_FP64_PHASE 10
#define LUDUS_FP64_EXPONENTIAL 11
#define LUDUS_FP64_POLAR 12
#define LUDUS_FP64_SLOT_COUNT 13
