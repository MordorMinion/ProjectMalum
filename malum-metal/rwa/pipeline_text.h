/* Turns what the plug-in knows about a new pipeline into lines of the manifest, as mk_manifest.py does for many of them:
 *   S NAME BASE INDEX=HEX...                          a function, made from BASE with these function constants
 *   P LABEL VERTEX FRAGMENT FORMAT BLEND... aN:... lN:...   a render pipeline
 * The results are 0 when something is missing, unknown or too long: a shader short of a constant would draw nonsense. */
#ifndef MALUM_PIPELINE_TEXT_H
#define MALUM_PIPELINE_TEXT_H

#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct constant_name {
    const char *name;
    unsigned index;
};

static int is_token(const char *s) {
    if (!*s) return 0;
    for (; *s; s++)
        if (!isgraph((unsigned char)*s)) return 0;
    return 1;
}

static uint16_t to_half(double value) {
    const _Float16 half = (_Float16)value;
    uint16_t bits;
    memcpy(&bits, &half, sizeof bits);
    return bits;
}

/* The bytes of `values` ("1, 0, 0, 0") as a constant of MTLDataType`type` ("UChar4"), in hexadecimal */
static int constant_hex(char *out, size_t cap, const char *type, const char *values) {
    static const struct {
        const char *name;
        unsigned size;
    } types[] = {{"Bool", 1}, {"UChar", 1}, {"Char", 1},  {"UShort", 2}, {"Short", 2},
                 {"UInt", 4}, {"Int", 4},   {"Float", 4}, {"Half", 2}};
    unsigned t = 0, count = 1;
    size_t length = 0, used = 0;
    for (; t < sizeof types / sizeof *types; t++) {
        length = strlen(types[t].name);
        if (!strncmp(type, types[t].name, length) &&
            (!type[length] || (isdigit(type[length]) && !type[length + 1])))
            break;
    }
    if (t == sizeof types / sizeof *types) return 0;
    if (type[length]) count = (unsigned)(type[length] - '0');
    for (unsigned i = 0; i < count; i++) {
        char *end;
        const double number = strtod(values, &end);
        uint8_t bytes[4];
        uint32_t bits = (uint32_t)(int64_t)number;
        if (end == values) return 0;
        if (types[t].name[0] == 'F') {
            const float single = (float)number;
            memcpy(&bits, &single, sizeof bits);
        } else if (types[t].name[0] == 'H') {
            bits = to_half(number);
        }
        memcpy(bytes, &bits, sizeof bytes);
        for (unsigned k = 0; k < types[t].size; k++) {
            if (used + 3 > cap) return 0;
            used += (size_t)snprintf(out + used, cap - used, "%02x", bytes[k]);
        }
        values = end + strspn(end, ", ");
    }
    return 1;
}

/* `values` is -[MTLFunctionConstantValues description], with entries like
 *   "name: fc_tex; type: MTLDataTypeUChar4; value: (0, 0, 0, 0)"  and  "index: 3; type: ..." */
static size_t function_line(char *out, size_t cap, const char *name, const char *base, const char *values,
                            const struct constant_name *names, unsigned name_count) {
    if (!is_token(name) || !is_token(base)) return 0;
    int n = snprintf(out, cap, "S %s %s", name, base);
    size_t used = n > 0 ? (size_t)n : cap;
    for (const char *p = values; used < cap && (p = strchr(p, '"'));) {
        char kind[6], key[64], type[16], value[200], hex[80];
        unsigned index = 0;
        int known = 0;
        p++;
        if (sscanf(p, "%5[a-z]: %63[A-Za-z0-9_]; type: MTLDataType%15[A-Za-z0-9]; value: (%199[^)])", kind,
                   key, type, value) != 4)
            continue;
        if (!strcmp(kind, "index")) {
            index = (unsigned)strtoul(key, NULL, 10);
            known = 1;
        } else if (strcmp(kind, "name")) {
            continue;
        }
        for (unsigned i = 0; i < name_count && !known; i++)
            if (names[i].name && !strcmp(names[i].name, key)) {
                index = names[i].index;
                known = 1;
            }
        if (!known) continue; /* the function does not declare it: nothing reads it */
        if (!constant_hex(hex, sizeof hex, type, value)) return 0;
        n = snprintf(out + used, cap - used, " %u=%s", index, hex);
        used += n > 0 ? (size_t)n : cap;
        p = strchr(p, ')');
        if (!p) break;
    }
    if (used + 2 > cap) return 0;
    memcpy(out + used, "\n", 2);
    return used + 1;
}

/* `described` is what malum_dump_pso() in the plug-in writes. */
static size_t pipeline_line(char *out, size_t cap, const char *label, const char *vertex,
                            const char *fragment, const char *described) {
    unsigned v[9];
    const char *p = strstr(described, "color 0 ");
    if (!is_token(label) || !is_token(vertex) || !is_token(fragment) || !p ||
        sscanf(p, "color 0 fmt=%u blend=%u op=%u aop=%u srgb=%u drgb=%u salpha=%u dalpha=%u mask=%u", &v[0],
               &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7], &v[8]) != 9)
        return 0;
    int n = snprintf(out, cap, "P %s %s %s %u %u %u %u %u %u %u %u", label, vertex, fragment, v[0], v[1],
                     v[2], v[4], v[5], v[6], v[7], v[8]);
    size_t used = n > 0 ? (size_t)n : cap;
    for (int layouts = 0; layouts < 2; layouts++)
        for (p = described; p && used < cap; p = strchr(p, '\n')) {
            while (*p == '\n')
                p++;
            if (sscanf(p, layouts ? "layout %u stride=%u step=%u rate=%u" : "attr %u fmt=%u off=%u buf=%u",
                       &v[0], &v[1], &v[2], &v[3]) != 4)
                continue;
            n = snprintf(out + used, cap - used, " %c%u:%u:%u:%u", layouts ? 'l' : 'a', v[0], v[1], v[2],
                         v[3]);
            used += n > 0 ? (size_t)n : cap;
        }
    if (used + 2 > cap) return 0;
    memcpy(out + used, "\n", 2);
    return used + 1;
}

#endif
