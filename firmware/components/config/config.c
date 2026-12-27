#include "config.h"

#include <ctype.h>
#include <errno.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"

typedef enum { T_TRANSPORT, T_TEXT, T_INT, T_BOOL } field_type_t;

typedef struct {
    const char  *name;
    field_type_t type;
    size_t       offset;
    size_t       size;            // text: buffer size
    int32_t      min, max;        // int: limits
    bool       (*check)(const char *text);
    const char  *rule;            // shown when a value is refused
    bool         secret;
} field_t;

static bool check_password(const char *s)
{
    const size_t n = strlen(s);
    if (n == 64) {
        return strspn(s, "0123456789abcdefABCDEF") == 64;
    }
    return n == 0 || (n >= 8 && n <= 63);
}

static bool check_hostname(const char *s)
{
    const size_t n = strlen(s);
    if (n == 0 || s[0] == '-' || s[n - 1] == '-') {
        return false;
    }
    for (; *s; s++) {
        if (!isalnum((unsigned char)*s) && *s != '-') {
            return false;
        }
    }
    return true;
}

static bool check_not_empty(const char *s)
{
    return *s != '\0';
}

static bool check_pin(const char *s)
{
    return *s == '\0' || (strlen(s) == 6 && strspn(s, "0123456789") == 6);
}

static bool is_range(int32_t nm)
{
    return nm == 5 || nm == 10 || nm == 20 || nm == 40 || nm == 80 || nm == 160;
}

#define TEXT(name, member, check, rule, secret) \
    {name, T_TEXT, offsetof(config_t, member), sizeof(((config_t *)0)->member), 0, 0, check, rule, secret}
#define INT(name, member, min, max, rule) {name, T_INT, offsetof(config_t, member), 0, min, max, NULL, rule, false}
#define BOOL(name, member) {name, T_BOOL, offsetof(config_t, member), 0, 0, 0, NULL, "must be true or false", false}

static const field_t fields[] = {
    {"transport", T_TRANSPORT, offsetof(config_t, transport), 0, 0, 0, NULL, "must be wifi or ble", false},
    TEXT("wifi.ssid", wifi_ssid, NULL, "must be at most 32 bytes", false),
    TEXT("wifi.password", wifi_password, check_password, "must be 8 to 63 characters, or empty", true),
    TEXT("wifi.hostname", wifi_hostname, check_hostname, "must be 1 to 32 letters, digits or hyphens", false),
    TEXT("server.host", server_host, NULL, "must be at most 253 characters", false),
    INT("server.port", server_port, 1, 65535, "must be 1 to 65535"),
    INT("server.poll_ms", server_poll_ms, 1000, 60000, "must be 1000 to 60000"),
    TEXT("ble.device_name", ble_device_name, check_not_empty, "must be 1 to 29 bytes", false),
    TEXT("ble.pairing_pin", ble_pairing_pin, check_pin, "must be six digits, or empty", true),
    INT("display.brightness", brightness, 0, 255, "must be 0 to 255"),
    INT("display.idle_dim_s", idle_dim_s, 0, 86400, "must be 0 to 86400"),
    INT("display.default_range_nm", default_range_nm, 5, 160, "must be 5, 10, 20, 40, 80 or 160"),
    BOOL("alerts.squawk", alert_squawk),
    BOOL("alerts.watchlist", alert_watchlist),
    BOOL("alerts.rapid_descent", alert_rapid_descent),
    BOOL("alerts.orbiting", alert_orbiting),
};
#define FIELD_COUNT ((int)(sizeof(fields) / sizeof(fields[0])))

static bool fail(char *err, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    vsnprintf(err, CONFIG_ERR_MAX, format, args);
    va_end(args);
    return false;
}

static void *member(const config_t *config, const field_t *field)
{
    return (char *)config + field->offset;
}

static bool store_text(config_t *config, const field_t *f, const char *text, char *err)
{
    for (const char *p = text; *p; p++) {
        if (iscntrl((unsigned char)*p)) {
            return fail(err, "%s contains a control character", f->name);
        }
    }
    if (strlen(text) >= f->size || (f->check && !f->check(text))) {
        return fail(err, "%s %s", f->name, f->rule);
    }
    strcpy(member(config, f), text);
    return true;
}

static bool store_int(config_t *config, const field_t *f, double value, char *err)
{
    if (value < f->min || value > f->max || value != (int32_t)value
        || (f->offset == offsetof(config_t, default_range_nm) && !is_range((int32_t)value))) {
        return fail(err, "%s %s", f->name, f->rule);
    }
    *(int32_t *)member(config, f) = (int32_t)value;
    return true;
}

static bool store_transport(config_t *config, const field_t *f, const char *text, char *err)
{
    if (strcmp(text, "wifi") != 0 && strcmp(text, "ble") != 0) {
        return fail(err, "%s %s", f->name, f->rule);
    }
    config->transport = text[0] == 'w' ? TRANSPORT_WIFI : TRANSPORT_BLE;
    return true;
}

void config_defaults(config_t *config)
{
    *config = (config_t) {
        .transport = TRANSPORT_WIFI,
        .wifi_hostname = "adsb-scope",
        .server_port = 8080,
        .server_poll_ms = 1000,
        .ble_device_name = "adsb-scope",
        .brightness = 200,
        .idle_dim_s = 300,
        .default_range_nm = 40,
        .alert_squawk = true,
        .alert_watchlist = true,
    };
}

int config_field_count(void)
{
    return FIELD_COUNT;
}

const char *config_field_name(int index)
{
    return fields[index].name;
}

int config_field_index(const char *name)
{
    for (int i = 0; i < FIELD_COUNT; i++) {
        if (strcmp(fields[i].name, name) == 0) {
            return i;
        }
    }
    return -1;
}

void config_field_text(const config_t *config, int index, char *out, size_t size)
{
    const field_t *f = &fields[index];
    const void *value = member(config, f);
    switch (f->type) {
    case T_TRANSPORT:
        snprintf(out, size, "%s", *(const int32_t *)value == TRANSPORT_BLE ? "ble" : "wifi");
        break;
    case T_TEXT:
        snprintf(out, size, "%s", !f->secret ? (const char *)value : *(const char *)value ? "(set)" : "(empty)");
        break;
    case T_INT:
        snprintf(out, size, "%ld", (long)*(const int32_t *)value);
        break;
    case T_BOOL:
        snprintf(out, size, "%s", *(const bool *)value ? "true" : "false");
        break;
    }
}

bool config_set(config_t *config, const char *name, const char *value, char err[CONFIG_ERR_MAX])
{
    const int index = config_field_index(name);
    if (index < 0) {
        return fail(err, "unknown setting \"%.40s\"", name);
    }
    const field_t *f = &fields[index];
    switch (f->type) {
    case T_TRANSPORT:
        return store_transport(config, f, value, err);
    case T_TEXT:
        return store_text(config, f, value, err);
    case T_INT: {
        char *end;
        errno = 0;
        const long number = strtol(value, &end, 10);
        if (errno || end == value || *end) {
            return fail(err, "%s %s", f->name, f->rule);
        }
        return store_int(config, f, (double)number, err);
    }
    case T_BOOL:
        if (strcmp(value, "true") != 0 && strcmp(value, "false") != 0) {
            return fail(err, "%s %s", f->name, f->rule);
        }
        *(bool *)member(config, f) = value[0] == 't';
        return true;
    }
    return false;
}

// Blank out // and /* */ comments, keeping newlines so that line numbers stay right.
static void strip_comments(char *p)
{
    bool in_string = false;
    while (*p) {
        if (in_string) {
            if (*p == '\\' && p[1]) {
                p++;
            } else if (*p == '"') {
                in_string = false;
            }
            p++;
        } else if (*p == '"') {
            in_string = true;
            p++;
        } else if (p[0] == '/' && p[1] == '/') {
            while (*p && *p != '\n') {
                *p++ = ' ';
            }
        } else if (p[0] == '/' && p[1] == '*') {
            while (*p && !(p[0] == '*' && p[1] == '/')) {
                if (*p != '\n') {
                    *p = ' ';
                }
                p++;
            }
            if (*p) {
                *p++ = ' ';
                *p++ = ' ';
            }
        } else {
            p++;
        }
    }
}

static bool store_item(config_t *config, const char *name, const cJSON *item, char *err)
{
    const int index = config_field_index(name);
    if (index < 0) {
        return fail(err, "unknown setting \"%.40s\"", name);
    }
    const field_t *f = &fields[index];
    switch (f->type) {
    case T_TRANSPORT:
        return store_transport(config, f, cJSON_IsString(item) ? item->valuestring : "", err);
    case T_TEXT:
        if (!cJSON_IsString(item)) {
            return fail(err, "%s must be text in quotes", f->name);
        }
        return store_text(config, f, item->valuestring, err);
    case T_INT:
        if (!cJSON_IsNumber(item)) {
            return fail(err, "%s must be a number, no quotes", f->name);
        }
        return store_int(config, f, item->valuedouble, err);
    case T_BOOL:
        if (!cJSON_IsBool(item)) {
            return fail(err, "%s must be true or false, no quotes", f->name);
        }
        *(bool *)member(config, f) = cJSON_IsTrue(item);
        return true;
    }
    return false;
}

static bool store_all(config_t *config, const cJSON *root, char *err)
{
    if (!cJSON_IsObject(root)) {
        return fail(err, "the file must be one { ... } object");
    }
    if (!cJSON_GetObjectItemCaseSensitive(root, "transport")) {
        return fail(err, "transport is missing");
    }
    const cJSON *section;
    cJSON_ArrayForEach(section, root) {
        if (strcmp(section->string, "transport") == 0) {
            if (!store_item(config, "transport", section, err)) {
                return false;
            }
            continue;
        }
        const size_t length = strlen(section->string);
        bool known = false;
        for (int i = 0; i < FIELD_COUNT && !known; i++) {
            known = strncmp(fields[i].name, section->string, length) == 0 && fields[i].name[length] == '.';
        }
        if (!known || !cJSON_IsObject(section)) {
            return fail(err, known ? "%.40s must be a { ... } section" : "unknown section \"%.40s\"", section->string);
        }
        const cJSON *item;
        cJSON_ArrayForEach(item, section) {
            char name[64];
            snprintf(name, sizeof(name), "%s.%s", section->string, item->string);
            if (!store_item(config, name, item, err)) {
                return false;
            }
        }
    }
    return true;
}

bool config_parse(char *text, config_t *config, char err[CONFIG_ERR_MAX])
{
    if (strncmp(text, "\xEF\xBB\xBF", 3) == 0) {
        text += 3;  // byte order mark from Windows editors
    }
    strip_comments(text);
    const char *end = NULL;
    cJSON *root = cJSON_ParseWithOpts(text, &end, true);
    if (!root) {
        int line = 1;
        for (const char *p = text; p < end && *p; p++) {
            line += *p == '\n';
        }
        return fail(err, "not valid JSON near line %d (check commas and quotes)", line);
    }
    config_t next;
    config_defaults(&next);
    const bool ok = store_all(&next, root, err);
    cJSON_Delete(root);
    if (ok) {
        *config = next;
    }
    return ok;
}

typedef struct {
    char  *out;
    size_t size, length;
} writer_t;

static void put(writer_t *w, const char *format, ...)
{
    va_list args;
    va_start(args, format);
    const size_t room = w->length < w->size ? w->size - w->length : 0;
    w->length += vsnprintf(room ? w->out + w->length : NULL, room, format, args);
    va_end(args);
}

static void put_text(writer_t *w, const char *text)
{
    put(w, "\"");
    for (; *text; text++) {
        put(w, *text == '"' || *text == '\\' ? "\\%c" : "%c", *text);
    }
    put(w, "\"");
}

static void put_section(writer_t *w, const config_t *config, const char *section, const char *after)
{
    const size_t length = strlen(section);
    const char *separator = " ";
    put(w, "  \"%s\": {", section);
    for (int i = 0; i < FIELD_COUNT; i++) {
        const field_t *f = &fields[i];
        if (strncmp(f->name, section, length) != 0 || f->name[length] != '.') {
            continue;
        }
        put(w, "%s\"%s\": ", separator, f->name + length + 1);
        if (f->type == T_TEXT) {
            put_text(w, member(config, f));
        } else {
            char value[16];
            config_field_text(config, i, value, sizeof(value));
            put(w, "%s", value);
        }
        separator = ", ";
    }
    put(w, " }%s\n", after);
}

size_t config_write(const config_t *config, char *out, size_t size)
{
    writer_t w = {out, size, 0};
    put(&w, "{\n"
        "  // \"wifi\" or \"ble\". Only one runs; a change takes effect after a restart.\n"
        "  \"transport\": \"%s\",\n", config->transport == TRANSPORT_BLE ? "ble" : "wifi");
    put_section(&w, config, "wifi", ",");
    put(&w, "  // The machine running adsb-shaper. poll_ms is at least 1000.\n");
    put_section(&w, config, "server", ",");
    put(&w, "  // pairing_pin is empty or six digits.\n");
    put_section(&w, config, "ble", ",");
    put(&w, "  // brightness 0-255. idle_dim_s 0 never dims. Range is one of 5, 10, 20, 40, 80, 160.\n");
    put_section(&w, config, "display", ",");
    put_section(&w, config, "alerts", "");
    put(&w, "}\n");
    return w.length < size ? w.length : 0;
}
