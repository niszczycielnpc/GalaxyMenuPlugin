#include "nc_values.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

static const struct { int size; const char *name; } k_types[NC_TYPE_COUNT] = {
    {1, "uint8"}, {1, "int8"}, {2, "uint16"}, {2, "int16"}, {4, "uint32"},
    {4, "int32"}, {8, "uint64"}, {8, "int64"}, {4, "float"}, {8, "double"}};

static const struct { const char *name; int needs_value; int needs_previous; } k_cmps[NC_CMP_COUNT] = {
    {"Exact value", 1, 0},   {"About (fuzzy)", 1, 0}, {"Bigger than", 1, 0},
    {"Smaller than", 1, 0},  {"Between", 1, 0},       {"Increased", 0, 1},
    {"Increased by", 1, 1},  {"Decreased", 0, 1},     {"Decreased by", 1, 1},
    {"Changed", 0, 1},       {"Unchanged", 0, 1},     {"Unknown initial value", 0, 0}};

static int valid_type(int type) { return type >= 0 && type < NC_TYPE_COUNT; }
static int valid_cmp(int cmp) { return cmp >= 0 && cmp < NC_CMP_COUNT; }

int nc_type_size(int type) { return valid_type(type) ? k_types[type].size : 0; }
const char *nc_type_name(int type) { return valid_type(type) ? k_types[type].name : "?"; }
int nc_type_is_float(int type) { return type == NC_F32 || type == NC_F64; }
int nc_type_is_signed(int type) {
    return type == NC_I8 || type == NC_I16 || type == NC_I32 || type == NC_I64 ||
           nc_type_is_float(type);
}
const char *nc_cmp_name(int cmp) { return valid_cmp(cmp) ? k_cmps[cmp].name : "?"; }
int nc_cmp_needs_value(int cmp) { return valid_cmp(cmp) ? k_cmps[cmp].needs_value : 0; }
int nc_cmp_needs_previous(int cmp) { return valid_cmp(cmp) ? k_cmps[cmp].needs_previous : 0; }

int nc_spec_payload(const nc_spec *spec, uint8_t out[16]) {
    if (!nc_cmp_needs_value(spec->compare)) return 0;
    const int size = nc_type_size(spec->type);
    memcpy(out, spec->v1, (size_t)size);
    if (spec->compare != NC_CMP_BETWEEN) return size;
    memcpy(out + size, spec->v2, (size_t)size);
    return size * 2;
}

/* The server wants a non-zero lenData even when no value follows. */
uint32_t nc_spec_len_data(const nc_spec *spec) {
    uint8_t scratch[16];
    const int n = nc_spec_payload(spec, scratch);
    return (uint32_t)(n > 0 ? n : nc_type_size(spec->type));
}

static uint64_t load_le(const uint8_t *b, int size) {
    uint64_t v = 0;
    for (int i = size - 1; i >= 0; --i) v = (v << 8) | b[i];
    return v;
}

static void store_le(uint8_t *b, int size, uint64_t v) {
    for (int i = 0; i < size; ++i) { b[i] = (uint8_t)v; v >>= 8; }
}

static void format_real(double d, int single, char *out, size_t out_size) {
    if (__builtin_isnan(d)) { snprintf(out, out_size, "NaN"); return; }
    if (__builtin_isinf(d)) { snprintf(out, out_size, d < 0 ? "-Inf" : "Inf"); return; }
    if (d == rint(d) && fabs(d) < 1e9) { snprintf(out, out_size, "%.1f", d); return; }
    snprintf(out, out_size, single ? "%.7g" : "%.15g", d);
}

void nc_value_format(int type, const uint8_t *b, char *out, size_t out_size) {
    const uint64_t raw = load_le(b, nc_type_size(type));
    switch (type) {
    case NC_U8: case NC_U16: case NC_U32: case NC_U64:
        snprintf(out, out_size, "%llu", (unsigned long long)raw);
        break;
    case NC_I8: snprintf(out, out_size, "%d", (int)(int8_t)raw); break;
    case NC_I16: snprintf(out, out_size, "%d", (int)(int16_t)raw); break;
    case NC_I32: snprintf(out, out_size, "%d", (int)(int32_t)raw); break;
    case NC_I64: snprintf(out, out_size, "%lld", (long long)(int64_t)raw); break;
    case NC_F32: {
        float f;
        const uint32_t bits = (uint32_t)raw;
        memcpy(&f, &bits, sizeof(f));
        format_real(f, 1, out, out_size);
        break;
    }
    case NC_F64: {
        double d;
        memcpy(&d, &raw, sizeof(d));
        format_real(d, 0, out, out_size);
        break;
    }
    default: snprintf(out, out_size, "?"); break;
    }
}

void nc_format_count(uint64_t n, char *out, size_t out_size) {
    char digits[32];
    const int len = snprintf(digits, sizeof(digits), "%llu", (unsigned long long)n);
    size_t o = 0;
    for (int i = 0; i < len && o + 2 < out_size; ++i) {
        if (i > 0 && (len - i) % 3 == 0) out[o++] = ',';
        out[o++] = digits[i];
    }
    out[o] = '\0';
}

/* ---- pad number editor ---- */

static int editor_digits(int type) {
    switch (type) {
    case NC_U8: case NC_I8: return 3;
    case NC_U16: case NC_I16: return 5;
    case NC_U32: case NC_I32: return 10;
    case NC_U64: return 20;
    case NC_I64: return 19;
    default: return 8 + NC_EDIT_FRAC; /* 8 integer digits + fraction */
    }
}

static void set_digits(nc_editor *e, uint64_t magnitude) {
    for (int i = e->digit_count - 1; i >= 0; --i) {
        e->digits[i] = (uint8_t)(magnitude % 10);
        magnitude /= 10;
    }
}

void nc_editor_init(nc_editor *e, int type, const uint8_t *value) {
    memset(e, 0, sizeof(*e));
    e->type = type;
    e->digit_count = editor_digits(type);
    e->frac = nc_type_is_float(type) ? NC_EDIT_FRAC : 0;
    e->cursor = e->digit_count - e->frac - 1; /* the ones digit */
    if (!value) return;

    const uint64_t raw = load_le(value, nc_type_size(type));
    if (nc_type_is_float(type)) {
        double d;
        if (type == NC_F32) {
            float f;
            const uint32_t bits = (uint32_t)raw;
            memcpy(&f, &bits, sizeof(f));
            d = f;
        } else {
            memcpy(&d, &raw, sizeof(d));
        }
        if (__builtin_isnan(d) || __builtin_isinf(d)) d = 0;
        e->negative = d < 0;
        d = fabs(d);
        if (d > 99999999.9999) d = 99999999.9999;
        set_digits(e, (uint64_t)llround(d * 10000.0));
        return;
    }
    uint64_t magnitude = raw;
    if (nc_type_is_signed(type)) {
        const int bits = nc_type_size(type) * 8;
        int64_t s = (int64_t)(raw << (64 - bits)) >> (64 - bits);
        e->negative = s < 0;
        magnitude = s < 0 ? (uint64_t)0 - (uint64_t)s : (uint64_t)s;
    }
    set_digits(e, magnitude);
}

void nc_editor_move(nc_editor *e, int delta) {
    e->cursor += delta;
    if (e->cursor < 0) e->cursor = e->digit_count - 1;
    if (e->cursor >= e->digit_count) e->cursor = 0;
}

void nc_editor_step(nc_editor *e, int delta) {
    const int d = ((int)e->digits[e->cursor] + delta) % 10;
    e->digits[e->cursor] = (uint8_t)(d < 0 ? d + 10 : d);
}

void nc_editor_toggle_sign(nc_editor *e) {
    if (nc_type_is_signed(e->type)) e->negative = !e->negative;
}

void nc_editor_clear(nc_editor *e) {
    memset(e->digits, 0, sizeof(e->digits));
    e->negative = 0;
}

void nc_editor_value(const nc_editor *e, uint8_t out[8]) {
    memset(out, 0, 8);
    if (nc_type_is_float(e->type)) {
        double d = 0;
        for (int i = 0; i < e->digit_count; ++i) d = d * 10.0 + e->digits[i];
        d /= 10000.0;
        if (e->negative) d = -d;
        if (e->type == NC_F32) {
            const float f = (float)d;
            memcpy(out, &f, sizeof(f));
        } else {
            memcpy(out, &d, sizeof(d));
        }
        return;
    }

    /* Saturating decimal parse, then clamp to the type. */
    uint64_t magnitude = 0;
    int overflow = 0;
    for (int i = 0; i < e->digit_count; ++i) {
        if (magnitude > (UINT64_MAX - e->digits[i]) / 10) { overflow = 1; break; }
        magnitude = magnitude * 10 + e->digits[i];
    }
    if (overflow) magnitude = UINT64_MAX;

    const int size = nc_type_size(e->type);
    const int bits = size * 8;
    uint64_t raw;
    if (nc_type_is_signed(e->type)) {
        const uint64_t max_pos = (UINT64_C(1) << (bits - 1)) - 1;
        if (e->negative) {
            if (magnitude > max_pos + 1) magnitude = max_pos + 1;
            raw = (uint64_t)0 - magnitude;
        } else {
            if (magnitude > max_pos) magnitude = max_pos;
            raw = magnitude;
        }
    } else {
        const uint64_t max = bits == 64 ? UINT64_MAX : (UINT64_C(1) << bits) - 1;
        raw = magnitude > max ? max : magnitude;
    }
    store_le(out, size, raw);
}

void nc_editor_format(const nc_editor *e, char *out, size_t out_size) {
    size_t o = 0;
#define PUT(ch) do { if (o + 1 < out_size) out[o++] = (ch); } while (0)
    if (nc_type_is_signed(e->type)) { PUT(e->negative ? '-' : '+'); PUT(' '); }
    for (int i = 0; i < e->digit_count; ++i) {
        if (e->frac && i == e->digit_count - e->frac) { PUT('.'); PUT(' '); }
        if (i == e->cursor) PUT('[');
        PUT((char)('0' + e->digits[i]));
        if (i == e->cursor) PUT(']');
        PUT(' ');
    }
#undef PUT
    while (o > 0 && out[o - 1] == ' ') --o;
    out[o] = '\0';
}
