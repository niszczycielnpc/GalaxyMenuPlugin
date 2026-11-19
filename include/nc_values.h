/* Value types and compare modes as numbered on the ps5debug-NG wire. */
#pragma once

#include <stddef.h>
#include <stdint.h>

enum { NC_U8, NC_I8, NC_U16, NC_I16, NC_U32, NC_I32, NC_U64, NC_I64, NC_F32, NC_F64, NC_TYPE_COUNT };

enum {
    NC_CMP_EXACT, NC_CMP_FUZZY, NC_CMP_BIGGER, NC_CMP_SMALLER, NC_CMP_BETWEEN, NC_CMP_INCREASED,
    NC_CMP_INCREASED_BY, NC_CMP_DECREASED, NC_CMP_DECREASED_BY, NC_CMP_CHANGED, NC_CMP_UNCHANGED,
    NC_CMP_UNKNOWN, NC_CMP_COUNT
};

int nc_type_size(int type);
const char *nc_type_name(int type);
int nc_type_is_float(int type);
int nc_type_is_signed(int type);
const char *nc_cmp_name(int cmp);
int nc_cmp_needs_value(int cmp);
int nc_cmp_needs_previous(int cmp);

/* What one scan pass looks for. v1/v2 hold little-endian values of the type's size. */
typedef struct nc_spec {
    int type;
    int compare;
    uint8_t v1[8];
    uint8_t v2[8]; /* upper bound for NC_CMP_BETWEEN */
} nc_spec;

int nc_spec_payload(const nc_spec *spec, uint8_t out[16]); /* returns the byte count */
uint32_t nc_spec_len_data(const nc_spec *spec);

void nc_value_format(int type, const uint8_t *bytes, char *out, size_t out_size);
/* "1234567" -> "1,234,567" */
void nc_format_count(uint64_t n, char *out, size_t out_size);

/*
 * Pad-driven number entry: a fixed row of decimal digits the user steps through.
 * Floats use NC_EDIT_FRAC digits after the point.
 */
#define NC_EDIT_MAX_DIGITS 20
#define NC_EDIT_FRAC 4

typedef struct nc_editor {
    int type;
    int negative;
    int digit_count; /* digits shown, most significant first */
    int frac;        /* digits after the decimal point (0 for integers) */
    int cursor;      /* index into digits */
    uint8_t digits[NC_EDIT_MAX_DIGITS];
} nc_editor;

void nc_editor_init(nc_editor *e, int type, const uint8_t *value);
void nc_editor_move(nc_editor *e, int delta);
void nc_editor_step(nc_editor *e, int delta); /* +1 / -1 on the digit under the cursor */
void nc_editor_toggle_sign(nc_editor *e);
void nc_editor_clear(nc_editor *e);
/* Clamps to the type's range and writes the little-endian value. */
void nc_editor_value(const nc_editor *e, uint8_t out[8]);
/* "-0 0 1 [2] 5" */
void nc_editor_format(const nc_editor *e, char *out, size_t out_size);
