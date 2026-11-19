#include "nc_ui.h"

#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "plugin_config.h"

#define CONTRIBUTION_ID "galaxymenu.settings"

typedef struct option { const char *title; int value; } option;

static const option k_combos[] = {
    {"Off", NC_COMBO_OFF},
    {"L1 + R1 + Touchpad", NC_COMBO_L1_R1_TOUCHPAD},
    {"L2 + R2 + Options", NC_COMBO_L2_R2_OPTIONS},
    {"L3 + R3 + Touchpad", NC_COMBO_L3_R3_TOUCHPAD},
    {"L3 + R3", NC_COMBO_L3_R3}};
static const option k_freeze[] = {
    {"Very fast (30 ms)", 30}, {"Fast (50 ms)", 50}, {"Normal (100 ms)", 100},
    {"Slow (250 ms)", 250},    {"Very slow (500 ms)", 500}};

typedef enum field_kind { FIELD_TOGGLE, FIELD_LIST } field_kind;

typedef struct field {
    const char *id;
    const char *title;
    const char *description;
    field_kind kind;
    size_t offset;
    const option *options;
    size_t option_count;
} field;

#define OPTS(a) a, sizeof(a) / sizeof(a[0])
#define OFF(name) offsetof(nc_settings, name)
static const field k_fields[] = {
    {"renderer", "Galaxy menu on screen",
     "Loads the menu module into the system UI. Turns itself off if the UI restarts right after loading; switch it on again here.",
     FIELD_TOGGLE, OFF(renderer), NULL, 0},
    {"combo", "Button combo", "Hold these buttons for a moment to open or close the menu.",
     FIELD_LIST, OFF(combo), OPTS(k_combos)},
    {"pause", "Pause game while the menu is open",
     "Stops the game process so values hold still and your button presses do not reach the game.",
     FIELD_TOGGLE, OFF(pause), NULL, 0},
    {"freeze_ms", "Freeze speed", "How often frozen values are written back into the game.",
     FIELD_LIST, OFF(freeze_ms), OPTS(k_freeze)},
    {"skip_slow", "Skip slow graphics memory",
     "Leaves uncached GPU memory out of scans. Much faster; game values are almost never there.",
     FIELD_TOGGLE, OFF(skip_slow), NULL, 0},
};
#define FIELD_COUNT (sizeof(k_fields) / sizeof(k_fields[0]))

const char *nc_combo_name(int combo) {
    for (size_t i = 0; i < sizeof(k_combos) / sizeof(k_combos[0]); ++i) {
        if (k_combos[i].value == combo) return k_combos[i].title;
    }
    return "?";
}

static int get_field(const nc_settings *s, const field *f) {
    return *(const int *)((const char *)s + f->offset);
}

static void format_value(const field *f, int value, char *out, size_t out_size) {
    if (f->kind == FIELD_TOGGLE) snprintf(out, out_size, "%s", value ? "true" : "false");
    else snprintf(out, out_size, "%d", value);
}

/* Lists only show built-in steps; snap hand-edited INI values to the nearest one. */
static int nearest_option(const field *f, int value) {
    int best = f->options[0].value;
    for (size_t i = 1; i < f->option_count; ++i) {
        if (abs(f->options[i].value - value) < abs(best - value)) best = f->options[i].value;
    }
    return best;
}

static onion_ui_node_desc_v1 make_node(uint32_t kind, const char *id, const char *parent_id,
                                       const char *title) {
    onion_ui_node_desc_v1 node;
    memset(&node, 0, sizeof(node));
    node.struct_size = sizeof(node);
    node.abi_version = ONION_UI_ABI_VERSION;
    node.kind = kind;
    snprintf(node.id, sizeof(node.id), "%s", id);
    snprintf(node.parent_id, sizeof(node.parent_id), "%s", parent_id ? parent_id : "");
    snprintf(node.title, sizeof(node.title), "%s", title);
    return node;
}

static onion_status add_nodes(onion_ui_document *document, const nc_settings *s) {
    onion_ui_node_desc_v1 node = make_node(ONION_UI_NODE_PAGE, "main", NULL, PLUGIN_NAME);
    onion_status status = onion_ui_document_add_node(document, &node);

    for (size_t i = 0; status == ONION_OK && i < FIELD_COUNT; ++i) {
        const field *f = &k_fields[i];
        const int is_toggle = f->kind == FIELD_TOGGLE;
        const int value = is_toggle ? get_field(s, f) : nearest_option(f, get_field(s, f));

        node = make_node(is_toggle ? ONION_UI_NODE_TOGGLE : ONION_UI_NODE_LIST, f->id, "main", f->title);
        node.value_type = is_toggle ? ONION_UI_VALUE_BOOL : ONION_UI_VALUE_STRING;
        node.binding = ONION_UI_BINDING_EVENT;
        snprintf(node.binding_key, sizeof(node.binding_key), "%s_changed", f->id);
        snprintf(node.description, sizeof(node.description), "%s", f->description);
        format_value(f, value, node.value, sizeof(node.value));
        status = onion_ui_document_add_node(document, &node);

        for (size_t o = 0; status == ONION_OK && o < f->option_count; ++o) {
            char item_id[ONION_UI_NODE_ID_MAX];
            snprintf(item_id, sizeof(item_id), "%s_%d", f->id, f->options[o].value);
            node = make_node(ONION_UI_NODE_LIST_ITEM, item_id, f->id, f->options[o].title);
            node.value_type = ONION_UI_VALUE_STRING;
            snprintf(node.value, sizeof(node.value), "%d", f->options[o].value);
            status = onion_ui_document_add_node(document, &node);
        }
    }
    return status;
}

onion_status nc_ui_create(const nc_settings *s, onion_ui_document **out_document) {
    if (!s || !out_document) return ONION_E_INVALID_ARGUMENT;

    onion_ui_document_desc_v1 desc;
    memset(&desc, 0, sizeof(desc));
    desc.struct_size = sizeof(desc);
    desc.abi_version = ONION_UI_ABI_VERSION;
    desc.priority = 100;
    snprintf(desc.plugin_id, sizeof(desc.plugin_id), "%s", PLUGIN_ID);
    snprintf(desc.contribution_id, sizeof(desc.contribution_id), "%s", CONTRIBUTION_ID);
    snprintf(desc.title, sizeof(desc.title), "%s", PLUGIN_NAME);
    snprintf(desc.description, sizeof(desc.description),
             "All-in-one menu: Nitro Cheats, ScreenFX, music player, power and system tools.");
    snprintf(desc.root_page_id, sizeof(desc.root_page_id), "main");

    onion_status status = onion_ui_document_create(&desc, out_document);
    if (status != ONION_OK) return status;
    status = add_nodes(*out_document, s);
    if (status == ONION_OK) status = onion_ui_document_validate(*out_document);
    if (status != ONION_OK) {
        onion_ui_document_destroy(*out_document);
        *out_document = NULL;
    }
    return status;
}

onion_status nc_ui_apply_event(onion_ui_handle handle, const onion_ui_event_v1 *event, nc_settings *s) {
    if (handle == 0 || !event || !s) return ONION_E_INVALID_ARGUMENT;
    if (event->handle != handle || strcmp(event->contribution_id, CONTRIBUTION_ID) != 0) {
        return ONION_E_NOT_FOUND;
    }
    for (size_t i = 0; i < FIELD_COUNT; ++i) {
        const field *f = &k_fields[i];
        if (strcmp(event->node_id, f->id) != 0) continue;
        int value;
        if (f->kind == FIELD_TOGGLE) {
            value = strcmp(event->value, "true") == 0 || strcmp(event->value, "1") == 0;
        } else {
            char *end = NULL;
            const long parsed = strtol(event->value, &end, 10);
            if (end == event->value || *end != '\0') return ONION_E_INVALID_ARGUMENT;
            value = (int)parsed;
        }
        *(int *)((char *)s + f->offset) = value;
        nc_settings_clamp(s);
        return ONION_OK;
    }
    return ONION_E_NOT_FOUND;
}

void nc_ui_sync(const onion_host_services_v1 *services, onion_ui_handle handle, const nc_settings *s) {
    if (!services || handle == 0 || !s) return;
    for (size_t i = 0; i < FIELD_COUNT; ++i) {
        const field *f = &k_fields[i];
        const int is_toggle = f->kind == FIELD_TOGGLE;
        char value[32];
        format_value(f, is_toggle ? get_field(s, f) : nearest_option(f, get_field(s, f)), value,
                     sizeof(value));
        (void)onion_ui_set_value(services, handle, f->id,
                                 is_toggle ? ONION_UI_VALUE_BOOL : ONION_UI_VALUE_STRING, value);
    }
}
