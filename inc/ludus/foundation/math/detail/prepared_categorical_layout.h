#pragma once

// Version of the prepared categorical shader upload layout and ticket interpretation.
#define LUDUS_PREPARED_CATEGORICAL_VERSION 1u
// Maximum number of ordered categories in one table.
#define LUDUS_PREPARED_CATEGORICAL_CAPACITY 16u
// Number of equiprobable tickets, matching the addressed random unit-float grid.
#define LUDUS_PREPARED_CATEGORICAL_TICKET_COUNT (1u << 24u)
// Word holding the version. Zero marks an unprepared table.
#define LUDUS_PREPARED_CATEGORICAL_VERSION_WORD 0u
// Word holding the number of categories, including zero-weight entries.
#define LUDUS_PREPARED_CATEGORICAL_COUNT_WORD 1u
// First word of the cumulative, exclusive upper ticket bounds.
#define LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD 2u
// Number of uint32 words in one shader structured-buffer element.
#define LUDUS_PREPARED_CATEGORICAL_WORD_COUNT                                                                          \
    (LUDUS_PREPARED_CATEGORICAL_FIRST_BOUND_WORD + LUDUS_PREPARED_CATEGORICAL_CAPACITY)
