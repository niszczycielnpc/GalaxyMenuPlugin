/* Unit checks for value formatting and the pad number editor. */
#include <stdio.h>
#include <string.h>

#include "nc_values.h"

static int failures;
#define CHECK_STR(got, want) do { if (strcmp((got), (want)) != 0) { \
    printf("FAIL line %d: got \"%s\" want \"%s\"\n", __LINE__, (got), (want)); ++failures; } } while (0)

static const char *edited(int type, const char *start_value_keys, char *out, size_t n) {
    /* keys: l/r move, u/d step, s sign, z zero */
    nc_editor e;
    uint8_t bytes[8];
    nc_editor_init(&e, type, NULL);
    for (const char *k = start_value_keys; *k; ++k) {
        if (*k == 'l') nc_editor_move(&e, -1);
        else if (*k == 'r') nc_editor_move(&e, 1);
        else if (*k == 'u') nc_editor_step(&e, 1);
        else if (*k == 'd') nc_editor_step(&e, -1);
        else if (*k == 's') nc_editor_toggle_sign(&e);
        else if (*k == 'z') nc_editor_clear(&e);
    }
    nc_editor_value(&e, bytes);
    nc_value_format(type, bytes, out, n);
    return out;
}

int main(void) {
    char text[64];
    uint8_t v[8];
    nc_editor e;

    CHECK_STR(edited(NC_I32, "llu", text, sizeof(text)), "100");
    CHECK_STR(edited(NC_I32, "us", text, sizeof(text)), "-1");
    CHECK_STR(edited(NC_U8, "lld", text, sizeof(text)), "255");          /* 900 clamps */
    CHECK_STR(edited(NC_I8, "lus", text, sizeof(text)), "-10");
    CHECK_STR(edited(NC_I8, "llus", text, sizeof(text)), "-100");
    CHECK_STR(edited(NC_I8, "lluruuu", text, sizeof(text)), "127");      /* 130 clamps */
    CHECK_STR(edited(NC_I16, "lllld", text, sizeof(text)), "32767");     /* 90000 clamps */
    CHECK_STR(edited(NC_I16, "lllllds", text, sizeof(text)), "-9");      /* wraps to ones */
    CHECK_STR(edited(NC_U64, "rd", text, sizeof(text)), "18446744073709551615"); /* 9e19 clamps */
    CHECK_STR(edited(NC_I64, "rds", text, sizeof(text)), "-9000000000000000000");
    CHECK_STR(edited(NC_F32, "uuuru", text, sizeof(text)), "3.1");
    CHECK_STR(edited(NC_F64, "lus", text, sizeof(text)), "-10.0");
    CHECK_STR(edited(NC_U32, "uuuz", text, sizeof(text)), "0");

    /* init from an existing value keeps it */
    const int32_t minus = -12345;
    memcpy(v, &minus, 4);
    nc_editor_init(&e, NC_I32, v);
    nc_editor_format(&e, text, sizeof(text));
    CHECK_STR(text, "- 0 0 0 0 0 1 2 3 4 [5]");
    nc_editor_value(&e, v);
    nc_value_format(NC_I32, v, text, sizeof(text));
    CHECK_STR(text, "-12345");

    const float f = 12.5f;
    memset(v, 0, 8);
    memcpy(v, &f, 4);
    nc_editor_init(&e, NC_F32, v);
    nc_editor_format(&e, text, sizeof(text));
    CHECK_STR(text, "+ 0 0 0 0 0 0 1 [2] . 5 0 0 0");
    nc_editor_value(&e, v);
    nc_value_format(NC_F32, v, text, sizeof(text));
    CHECK_STR(text, "12.5");

    const uint64_t big = 18446744073709551615ull;
    memcpy(v, &big, 8);
    nc_editor_init(&e, NC_U64, v);
    nc_editor_value(&e, v);
    nc_value_format(NC_U64, v, text, sizeof(text));
    CHECK_STR(text, "18446744073709551615");
    const int64_t low = INT64_MIN;
    memcpy(v, &low, 8);
    nc_editor_init(&e, NC_I64, v);
    nc_editor_value(&e, v);
    nc_value_format(NC_I64, v, text, sizeof(text));
    CHECK_STR(text, "-9223372036854775808");

    nc_format_count(1234567, text, sizeof(text));
    CHECK_STR(text, "1,234,567");
    nc_format_count(999, text, sizeof(text));
    CHECK_STR(text, "999");
    nc_format_count(1000, text, sizeof(text));
    CHECK_STR(text, "1,000");

    printf(failures ? "%d FAILED\n" : "values: all passed\n", failures);
    return failures != 0;
}
