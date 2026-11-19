/* The plugin's page in the OnionHEN Toolbox. */
#pragma once

#include <onion/services.h>
#include <onion/status.h>
#include <onion/ui.h>

#include "nc_app.h"

onion_status nc_ui_create(const nc_settings *s, onion_ui_document **out_document);
/* ONION_E_NOT_FOUND when the event is not one of ours. */
onion_status nc_ui_apply_event(onion_ui_handle handle, const onion_ui_event_v1 *event, nc_settings *s);
/* Pushes the current values to the page (after the in-game menu changed one). */
void nc_ui_sync(const onion_host_services_v1 *services, onion_ui_handle handle, const nc_settings *s);
const char *nc_combo_name(int combo);
