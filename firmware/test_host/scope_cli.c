// SPDX-FileCopyrightText: 2026 Ioannis Dressos
// SPDX-License-Identifier: Apache-2.0

// Drives scope_core and scope_http from commands on stdin; see scope.test.mjs.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "alert.h"
#include "flat_json.h"
#include "gesture.h"
#include "orientation.h"
#include "scope_core.h"
#include "scope_http.h"

static scope_core_t core;
static scope_view_t view = {.cx = 184, .cy = 200, .radius = 168, .range_nm = 40, .label_left = 2, .label_right = 366, .label_top = 28, .label_bottom = 372};

int main(void)
{
    static scope_http_t http;
    static _Alignas(4) uint8_t frame[4096];
    char line[9000];
    scope_http_init(&http);
    while (fgets(line, sizeof(line), stdin)) {
        char *arg = strchr(line, ' ');
        arg = arg ? arg + 1 : line;
        if (strncmp(line, "accept", 6) == 0) {  // accept <ms> <new_link> <hex>
            const int64_t now = strtoll(arg, &arg, 10) * 1000;
            const int new_link = (int)strtol(arg, &arg, 10);
            arg += strspn(arg, " ");
            size_t n = 0;
            for (unsigned byte; n < sizeof(frame) && sscanf(arg + 2 * n, "%2x", &byte) == 1; n++) {
                frame[n] = (uint8_t)byte;
            }
            const scope_result_t result = scope_accept(&core, frame, n, now, new_link);
            if (result == SCOPE_ACCEPTED) {
                scope_place_labels(&core, &view, now);
            }
            printf("%d\n", result);
        } else if (strncmp(line, "range", 5) == 0) {
            view.range_nm = (int16_t)atoi(arg);
            printf("ok\n");
        } else if (strncmp(line, "layout", 6) == 0) {  // layout <ms>
            scope_item_t items[SCOPE_PROTO_MAX_TARGETS];
            const int count = scope_layout(&core, &view, strtoll(arg, NULL, 10) * 1000, items);
            printf("[");
            for (int i = 0; i < count; i++) {
                const scope_item_t *t = &items[i];
                const scope_box_t b = scope_item_box(t), l = scope_label_box(t);
                printf("%s{\"icao\":%" PRIu32 ",\"x\":%d,\"y\":%d,\"lead\":[%d,%d],\"heading\":%d,\"slot\":%d,\"coasting\":%d,"
                       "\"label\":\"%s\",\"box\":[%d,%d,%d,%d],\"labelBox\":[%d,%d,%d,%d]}", i ? "," : "", t->icao, t->x, t->y,
                       t->lead_x, t->lead_y, t->heading, t->label_slot, t->coasting, t->label, b.x1, b.y1, b.x2, b.y2, l.x1, l.y1, l.x2, l.y2);
            }
            printf("]\n");
        } else if (strncmp(line, "fetch", 5) == 0) {  // fetch <port> [path]
            char path[64] = "/scope.bin";
            const int port = (int)strtol(arg, &arg, 10);
            sscanf(arg, " %63s", path);
            const scope_http_result_t result = scope_http_fetch(&http, "127.0.0.1", (uint16_t)port, path, strcmp(path, "/scope.bin") == 0);
            printf("{\"result\":%d,\"length\":%zu,\"connects\":%" PRIu32 ",\"newLink\":%d,\"error\":\"%s\",\"valid\":%d}\n", result,
                   http.body_length, http.connects, http.new_link, http.error ? http.error : "",
                   result == SCOPE_HTTP_BODY && memcmp(http.body, "SCOP", 4) == 0);
        } else if (strncmp(line, "json", 4) == 0) {  // json <key>: from the last body fetched
            char value[64];
            arg[strcspn(arg, "\n")] = '\0';
            const bool found = flat_json_get((const char *)http.body, arg, value, sizeof(value));
            printf(found ? "\"%s\"\n" : "null\n", value);
        } else if (strncmp(line, "select", 6) == 0) {
            core.selected = (uint32_t)strtoul(arg, NULL, 10);
            printf("%d\n", scope_find(&core, core.selected) ? scope_distance_tenths(&core, scope_find(&core, core.selected), 0) : -1);
        } else if (strncmp(line, "pick", 4) == 0) {  // pick <x> <y>
            const int x = (int)strtol(arg, &arg, 10), y = (int)strtol(arg, &arg, 10);
            printf("%" PRIu32 "\n", scope_pick(&core, &view, 0, x, y, 20));
        } else if (strncmp(line, "step", 4) == 0) {  // step <icao> <direction> <all>
            const uint32_t icao = (uint32_t)strtoul(arg, &arg, 10);
            const int direction = (int)strtol(arg, &arg, 10);
            printf("%" PRIu32 "\n", scope_step(&core, atoi(arg) ? NULL : &view, 0, icao, direction));
        } else if (strncmp(line, "touch", 5) == 0) {  // touch <ms>,<x>,<y> ...; x of -1 is no touch
            gesture_state_t state = {0};
            const char *separator = "";
            printf("[");
            for (char *p = strtok(arg, " \n"); p; p = strtok(NULL, " \n")) {
                long ms;
                int x, y;
                sscanf(p, "%ld,%d,%d", &ms, &x, &y);
                const gesture_t g = gesture_feed(&state, ms * 1000LL, x >= 0, x, y);
                if (g.type != GESTURE_NONE) {
                    printf("%s[%d,%d,%d]", separator, g.type, g.x, g.y);
                    separator = ",";
                }
            }
            printf("]\n");
        } else if (strncmp(line, "alert", 5) == 0) {  // alert <ms> <squawk><watchlist><descent><orbit> <fresh>
            static alert_state_t alerts;
            const int64_t now = strtoll(arg, &arg, 10) * 1000;
            if (strncmp(arg, " ack", 4) == 0) {
                alert_acknowledge(&alerts, now);
                printf("null\n");
            } else {
                const alert_enabled_t on = {arg[1] == '1', arg[2] == '1', arg[3] == '1', arg[4] == '1'};
                const bool raised = alert_update(&alerts, &core, &on, arg[6] == '1', now);
                printf("[%d,\"%s\",\"%s\"]\n", raised, alert_title(&alerts.active), alerts.active.kind ? alerts.active.name : "");
            }
        } else if (strncmp(line, "zoom", 4) == 0) {  // zoom <start> <pixels> ...
            int32_t precise = (int32_t)strtol(arg, &arg, 10) << 16;
            const char *separator = "";
            printf("[");
            for (char *p = strtok(arg, " \n"); p; p = strtok(NULL, " \n")) {
                printf("%s%d", separator, scope_zoom(&precise, atoi(p)));
                separator = ",";
            }
            printf("]\n");
        } else if (strncmp(line, "tilt", 4) == 0) {  // tilt <ms>,<x>,<y> ...
            orientation_state_t state = {0};
            const char *separator = "";
            printf("[");
            for (char *p = strtok(arg, " \n"); p; p = strtok(NULL, " \n")) {
                long ms;
                int x, y;
                sscanf(p, "%ld,%d,%d", &ms, &x, &y);
                if (orientation_feed(&state, ms * 1000LL, x, y)) {
                    printf("%s[%ld,%d]", separator, ms, state.current);
                    separator = ",";
                }
            }
            printf("]\n");
        } else if (strncmp(line, "turn", 4) == 0) {  // turn <orientation> <x> <y> <w> <h>: does every pixel land where a touch says it is?
            const orientation_t o = (orientation_t)strtol(arg, &arg, 10);
            int x = (int)strtol(arg, &arg, 10), y = (int)strtol(arg, &arg, 10), w = (int)strtol(arg, &arg, 10), h = (int)strtol(arg, &arg, 10);
            static uint16_t screen[448 * 16], panel[448 * 16];
            const int sx = x, sy = y, sw = w, sh = h;
            for (int i = 0; i < w * h; i++) {
                screen[i] = (uint16_t)i;
            }
            orientation_turn_pixels(o, screen, w, h, panel);
            orientation_rect_to_panel(o, &x, &y, &w, &h);
            bool right = x >= 0 && y >= 0 && x + w <= PANEL_W && y + h <= PANEL_H && w * h == sw * sh;
            for (int i = 0; i < w * h && right; i++) {
                int px = x + i % w, py = y + i / w;
                orientation_to_screen(o, &px, &py);
                right = panel[i] == (py - sy) * sw + (px - sx);
            }
            printf("[%d,%d,%d,%d,%d]\n", x, y, w, h, right);
        } else if (strncmp(line, "button", 6) == 0) {  // button <ms>,<level> ...
            button_state_t state = {0};
            const char *separator = "";
            printf("[");
            for (char *p = strtok(arg, " \n"); p; p = strtok(NULL, " \n")) {
                long ms;
                int level;
                sscanf(p, "%ld,%d", &ms, &level);
                const button_event_t e = button_feed(&state, ms * 1000LL, level);
                if (e) {
                    printf("%s%d", separator, e);
                    separator = ",";
                }
            }
            printf("]\n");
        }
        fflush(stdout);
    }
    return 0;
}
