// Drives scope_core and scope_http from commands on stdin; see scope.test.mjs.
#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scope_core.h"
#include "scope_http.h"

static scope_core_t core;
static scope_view_t view = {.cx = 184, .cy = 200, .radius = 168, .range_nm = 40};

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
        } else if (strncmp(line, "fetch", 5) == 0) {  // fetch <port>
            const scope_http_result_t result = scope_http_fetch(&http, "127.0.0.1", (uint16_t)atoi(arg));
            printf("{\"result\":%d,\"length\":%zu,\"connects\":%" PRIu32 ",\"newLink\":%d,\"error\":\"%s\",\"valid\":%d}\n", result,
                   http.body_length, http.connects, http.new_link, http.error ? http.error : "",
                   result == SCOPE_HTTP_FRAME && memcmp(http.body, "SCOP", 4) == 0);
        }
        fflush(stdout);
    }
    return 0;
}
