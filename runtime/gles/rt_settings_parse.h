/* The lines of settings.txt and the values of the AETHER_ and BIFROST_ switches, read the same way everywhere
 * (rt_host.c; tests/c/test_settings.c). No SDL, no GL.
 *
 *   name = value       spaces and tabs around the name and the value do not count, nor case, nor a CR at the end
 *   # comment          a line starting with #, and a line without =, is not a setting
 *
 * A value that is not one of the setting's own is refused (-1): the setting keeps the value it had, and the
 * caller says so in the log. On/off settings also take 1/0, yes/no and true/false; a volume is a whole number
 * from 0 to 100, rounded to the menu's steps of 10. When a setting is there more than once, the last line wins.
 * Switches: AETHER_x before BIFROST_x (st_env), both before settings.txt, settings.txt before the defaults. */
#pragma once
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

enum { ST_PLAIN, ST_ONOFF, ST_GLOW, ST_VOLUME };

/* key and value of a line, lower case and trimmed; 0 when the line is no setting (or too long to be one) */
static inline int st_split(const char *line, char *key, size_t ksize, char *val, size_t vsize) {
    while (*line == ' ' || *line == '\t') line++;
    if (*line == '#' || !*line) return 0;
    const char *eq = strchr(line, '=');
    if (!eq) return 0;
    const char *ke = eq, *vb = eq + 1, *ve = eq + strlen(eq);
    while (ke > line && (ke[-1] == ' ' || ke[-1] == '\t')) ke--;
    while (*vb == ' ' || *vb == '\t') vb++;
    while (ve > vb && (ve[-1] == ' ' || ve[-1] == '\t' || ve[-1] == '\r' || ve[-1] == '\n')) ve--;
    if (ke == line || (size_t)(ke - line) >= ksize || (size_t)(ve - vb) >= vsize) return 0;
    for (size_t i = 0; i < (size_t)(ke - line); i++) key[i] = (char)tolower((unsigned char)line[i]);
    key[ke - line] = 0;
    for (size_t i = 0; i < (size_t)(ve - vb); i++) val[i] = (char)tolower((unsigned char)vb[i]);
    val[ve - vb] = 0;
    return 1;
}

/* the index of val among the setting's options, or -1 */
static inline int st_value(int kind, const char *const *opt, int nopt, const char *val) {
    for (int k = 0; k < nopt; k++) if (!strcmp(val, opt[k])) return k;
    if (kind == ST_ONOFF) {
        if (!strcmp(val, "1") || !strcmp(val, "yes") || !strcmp(val, "true")) return 1;
        if (!strcmp(val, "0") || !strcmp(val, "no") || !strcmp(val, "false")) return 0;
    }
    if (kind == ST_GLOW && (!strcmp(val, "on") || !strcmp(val, "lighter"))) return 1;  /* from before there were three */
    if (kind == ST_VOLUME) {
        if (!*val || strlen(val) > 3) return -1;
        for (const char *p = val; *p; p++) if (*p < '0' || *p > '9') return -1;
        const int n = atoi(val);
        return n <= 100 ? (n + 5) / 10 : -1;
    }
    return -1;
}

/* an on/off switch from the environment: 1, 0, or -1 when not set or not one of the on/off values */
static inline int st_env_onoff(const char *v) {
    static const char *const onoff[] = { "off", "on" };
    if (!v || !*v || strlen(v) > 15) return -1;
    char s[16];
    size_t n = 0;
    for (; v[n]; n++) s[n] = (char)tolower((unsigned char)v[n]);
    s[n] = 0;
    return st_value(ST_ONOFF, onoff, 2, s);
}
/* AETHER_<name>, else BIFROST_<name>; *which: the variable it came from */
static inline const char *st_env(const char *name, const char **which) {
    static char a[64], b[64];
    const char *v;
    snprintf(a, sizeof a, "AETHER_%s", name);
    if ((v = getenv(a)) && *v) { if (which) *which = a; return v; }
    snprintf(b, sizeof b, "BIFROST_%s", name);
    if ((v = getenv(b)) && *v) { if (which) *which = b; return v; }
    return NULL;
}
