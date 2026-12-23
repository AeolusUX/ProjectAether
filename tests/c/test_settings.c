/* runtime/gles/rt_settings_parse.h: how settings.txt lines and the AETHER_/BIFROST_ switches are read (B13).
 * The option lists are rt_host.c's (run-settings.sh checks they are still the same lines there). */
#include <stdio.h>
#include "rt_settings_parse.h"

static const char *const o_onoff[] = { "off", "on" }, *const o_glow[] = { "off", "subtle", "full" }, *const o_picture[] = { "sharp", "smooth" }, *const o_screen[] = { "original", "full" }, *const o_smoke[] = { "full", "thin" }, *const o_res[] = { "480x272", "640x363", "720x405", "1024x580", "1280x725" },
    *const o_rate[] = { "30", "60" },
    *const o_volume[] = { "0", "10", "20", "30", "40", "50", "60", "70", "80", "90", "100" },
    *const o_btn[] = { "bottom", "right", "left", "top", "l1", "r1", "l2", "r2", "l3", "r3" };

static int g_pass, g_fail;
#define CHECK(what, cond) do { if (cond) { g_pass++; printf("ok   %s\n", what); } else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)
static char k[64], v[64];
static int split(const char *l) { return st_split(l, k, sizeof k, v, sizeof v); }

int main(void) {
    CHECK("a plain line", split("shadows=on\n") && !strcmp(k, "shadows") && !strcmp(v, "on"));
    CHECK("CRLF", split("shadows=on\r\n") && !strcmp(v, "on"));
    CHECK("spaces and tabs around name and value, any case", split("  Show_FPS \t=  On \r\n") && !strcmp(k, "show_fps") && !strcmp(v, "on"));
    CHECK("a comment is no setting", !split("# shadows=on\n") && !split("   # shadows=on\n"));
    CHECK("a line without = is no setting", !split("shadows on\n") && !split("\n") && !split(""));
    CHECK("an empty name is no setting", !split("=on\n") && !split("  =on\n"));
    CHECK("an empty value is a setting with an empty value (refused below)", split("volume=\n") && !strcmp(v, ""));
    char longv[200]; memset(longv, 'a', sizeof longv); memcpy(longv, "volume=", 7); longv[199] = 0;
    CHECK("a value too long for the buffer is no setting", !split(longv));
    CHECK("the last = splits nothing more: name=a=b keeps a=b as the value", split("x=a=b") && !strcmp(v, "a=b"));

    CHECK("on/off: on, off", st_value(ST_ONOFF, o_onoff, 2, "on") == 1 && st_value(ST_ONOFF, o_onoff, 2, "off") == 0);
    CHECK("on/off: 1/0, yes/no, true/false", st_value(ST_ONOFF, o_onoff, 2, "1") == 1 && st_value(ST_ONOFF, o_onoff, 2, "0") == 0 &&
          st_value(ST_ONOFF, o_onoff, 2, "yes") == 1 && st_value(ST_ONOFF, o_onoff, 2, "no") == 0 &&
          st_value(ST_ONOFF, o_onoff, 2, "true") == 1 && st_value(ST_ONOFF, o_onoff, 2, "false") == 0);
    CHECK("on/off: anything else is refused, not taken as off (it was)", st_value(ST_ONOFF, o_onoff, 2, "enabled") < 0 &&
          st_value(ST_ONOFF, o_onoff, 2, "") < 0 && st_value(ST_ONOFF, o_onoff, 2, "2") < 0 && st_value(ST_ONOFF, o_onoff, 2, "on#x") < 0);
    CHECK("glow: off, subtle, full; and on/lighter from before", st_value(ST_GLOW, o_glow, 3, "full") == 2 && st_value(ST_GLOW, o_glow, 3, "on") == 1 &&
          st_value(ST_GLOW, o_glow, 3, "lighter") == 1 && st_value(ST_GLOW, o_glow, 3, "bright") < 0);
    CHECK("volume: 0 to 100, to the nearest 10", st_value(ST_VOLUME, o_volume, 11, "0") == 0 && st_value(ST_VOLUME, o_volume, 11, "55") == 6 &&
          st_value(ST_VOLUME, o_volume, 11, "54") == 5 && st_value(ST_VOLUME, o_volume, 11, "100") == 10 && st_value(ST_VOLUME, o_volume, 11, "007") == 1);
    CHECK("volume: above 100, below 0, fractions, trailing text or nothing are refused (they were taken)",
          st_value(ST_VOLUME, o_volume, 11, "150") < 0 && st_value(ST_VOLUME, o_volume, 11, "-5") < 0 && st_value(ST_VOLUME, o_volume, 11, "55x") < 0 &&
          st_value(ST_VOLUME, o_volume, 11, "5.5") < 0 && st_value(ST_VOLUME, o_volume, 11, "") < 0 && st_value(ST_VOLUME, o_volume, 11, "1000") < 0);
    CHECK("plain lists: only their own values", st_value(ST_PLAIN, o_res, 5, "1024x580") == 3 && st_value(ST_PLAIN, o_res, 5, "720x405") == 2 &&
          st_value(ST_PLAIN, o_res, 5, "800x600") < 0 && st_value(ST_PLAIN, o_res, 5, "720x408") < 0 &&
          st_value(ST_PLAIN, o_rate, 2, "60") == 1 && st_value(ST_PLAIN, o_rate, 2, "30") == 0 && st_value(ST_PLAIN, o_rate, 2, "45") < 0 &&
          st_value(ST_PLAIN, o_btn, 10, "r3") == 9 && st_value(ST_PLAIN, o_btn, 10, "1") < 0);

    /* what save_settings writes (name=option) reads back as the same option, for every option of every list */
    struct { const char *const *o; int n, kind; } lists[] = { { o_onoff, 2, ST_ONOFF }, { o_glow, 3, ST_GLOW }, { o_picture, 2, ST_PLAIN }, { o_screen, 2, ST_PLAIN },
        { o_smoke, 2, ST_PLAIN }, { o_res, 5, ST_PLAIN }, { o_rate, 2, ST_PLAIN }, { o_volume, 11, ST_VOLUME }, { o_btn, 10, ST_PLAIN } };
    int same = 1;
    for (size_t l = 0; l < sizeof lists / sizeof *lists; l++)
        for (int i = 0; i < lists[l].n; i++) {
            char line[80];
            snprintf(line, sizeof line, "%s=%s\n", "name", lists[l].o[i]);
            same &= split(line) && st_value(lists[l].kind, lists[l].o, lists[l].n, v) == i;
        }
    CHECK("save and load agree: every value written reads back as itself", same);

    unsetenv("AETHER_OSD"); unsetenv("BIFROST_OSD");
    const char *from = NULL;
    CHECK("switches: neither set", !st_env("OSD", &from));
    setenv("BIFROST_OSD", "1", 1);
    CHECK("switches: BIFROST_ alone", st_env("OSD", &from) && !strcmp(from, "BIFROST_OSD") && st_env_onoff(st_env("OSD", NULL)) == 1);
    setenv("AETHER_OSD", "0", 1);
    CHECK("switches: AETHER_ before BIFROST_", !strcmp(st_env("OSD", &from), "0") && !strcmp(from, "AETHER_OSD"));
    setenv("AETHER_OSD", "", 1);
    CHECK("switches: an empty AETHER_ one counts as not set", !strcmp(st_env("OSD", &from), "1") && !strcmp(from, "BIFROST_OSD"));
    CHECK("switches: on/off values, any case; others refused", st_env_onoff("ON") == 1 && st_env_onoff("False") == 0 && st_env_onoff("2") < 0 &&
          st_env_onoff("") < 0 && st_env_onoff(NULL) < 0 && st_env_onoff("onnnnnnnnnnnnnnnnnnnn") < 0);

    printf("settings: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
