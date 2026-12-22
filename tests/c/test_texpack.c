/* tools/hdpack/texpack.h on its own: textures.ini lines, paths, .png and .dds headers, links. No game data. */
#define _GNU_SOURCE
#include "../../tools/hdpack/texpack.h"

static int g_fail, g_pass;
#define CHECK(what, cond) do { if (cond) g_pass++; else { g_fail++; printf("FAIL %s (line %d)\n", what, __LINE__); } } while (0)

static int line(TpIni *st, const char *text, uint32_t *name, char **file) {
    static char buf[TP_LINE];
    snprintf(buf, sizeof buf, "%s", text);
    return tp_ini_line(st, buf, name, file);
}
static void be32(uint8_t *p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void le32(uint8_t *p, uint32_t v) { p[0] = v; p[1] = v >> 8; p[2] = v >> 16; p[3] = v >> 24; }
static void png_head(uint8_t *d, uint32_t w, uint32_t h, int depth, int type) {
    memset(d, 0, 33);
    memcpy(d, "\x89PNG\r\n\x1a\n", 8); be32(d + 8, 13); memcpy(d + 12, "IHDR", 4);
    be32(d + 16, w); be32(d + 20, h); d[24] = (uint8_t)depth; d[25] = (uint8_t)type;
}
static void dds_head(uint8_t *d, uint32_t w, uint32_t h, uint32_t levels) {
    memset(d, 0, 128);
    memcpy(d, "DDS ", 4); le32(d + 4, 124); le32(d + 12, h); le32(d + 16, w); le32(d + 28, levels); memcpy(d + 84, "DXT5", 4);
}

int main(void) {
    TpIni st = { 0 };
    uint32_t name = 0;
    char *file = NULL;

    /* sections and keys */
    CHECK("a comment", !line(&st, "  # hash = quick", &name, &file) && !st.hash_seen);
    CHECK("a ; comment", !line(&st, "; 00000000000000000000aaaa = a.png", &name, &file) && !st.lines);
    CHECK("hash before any section", !line(&st, "hash = quick  # a note", &name, &file) && st.hash_seen && st.quick);
    CHECK("a texture before any section counts", line(&st, "00000000000000000000aaaa = a.png", &name, &file) && name == 0xaaaa && !strcmp(file, "a.png"));
    line(&st, "[Options]", &name, &file);
    CHECK("[Options] in any case", st.section == 1);
    CHECK("hash in [options] sets the mode", !line(&st, "hash = xxh64", &name, &file) && !st.quick && !strcmp(st.mode, "xxh64"));
    CHECK("a texture in [options] does not count", !line(&st, "00000000000000000000bbbb = b.png", &name, &file));
    line(&st, "[hashes]", &name, &file);
    CHECK("hash in [hashes] does not change the mode", !line(&st, "hash = quick", &name, &file) && !st.quick);
    CHECK("upper-case hex and a .DDS", line(&st, "0123456789ABCDEF0000CCCC = Dir\\Sub\\c.DDS", &name, &file) && name == 0xcccc && !strcmp(file, "Dir/Sub/c.DDS"));
    CHECK("the name is the last 8 digits", line(&st, "ffffffffffffffff12345678 = d.png", &name, &file) && name == 0x12345678);
    CHECK("23 digits are not a key", !line(&st, "0000000000000000000aaaa = e.png", &name, &file));
    CHECK("a non-hex key", !line(&st, "00000000000000000000aaag = e.png", &name, &file));
    CHECK("not a picture", !line(&st, "00000000000000000000aaaa = e.txt", &name, &file));
    const unsigned bad = st.bad;
    CHECK("out of the pack", !line(&st, "00000000000000000000aaaa = ../e.png", &name, &file) && st.bad == bad + 1);
    CHECK("an absolute path", !line(&st, "00000000000000000000aaaa = /e.png", &name, &file));
    CHECK("a .. inside", !line(&st, "00000000000000000000aaaa = a/../../e.png", &name, &file));
    CHECK("an empty part", !line(&st, "00000000000000000000aaaa = a//e.png", &name, &file));
    CHECK("a . part", !line(&st, "00000000000000000000aaaa = ./e.png", &name, &file));
    CHECK("a line without =", !line(&st, "nonsense", &name, &file) && st.bad == bad + 6);
    line(&st, "[hashranges]", &name, &file);
    CHECK("another section's lines are not textures", !line(&st, "00000000000000000000aaaa = a.png", &name, &file) && st.section == 3);
    CHECK("problem: only quick works", tp_ini_problem(&st, 3) && strstr(tp_ini_problem(&st, 3), "only"));
    TpIni none = { 0 };
    CHECK("problem: no hash line", tp_ini_problem(&none, 3) && strstr(tp_ini_problem(&none, 3), "no \"hash"));
    none.hash_seen = none.quick = 1;
    CHECK("problem: no textures", tp_ini_problem(&none, 0) != NULL);
    CHECK("no problem", tp_ini_problem(&none, 1) == NULL);

    /* the line limit */
    TpIni many = { 0 };
    for (unsigned i = 0; i < TP_MAX_LINES + 5; i++) line(&many, "00000000000000000000aaaa = a.png", &name, &file);
    CHECK("lines over the limit are counted, not used", many.lines == TP_MAX_LINES && many.over == 5);

    /* long lines are skipped whole */
    char path[] = "/tmp/texpack-XXXXXX";
    const int fd = mkstemp(path);
    FILE *f = fdopen(fd, "w+");
    fprintf(f, "first\r\n");
    for (int i = 0; i < TP_LINE * 2; i++) fputc('x', f);
    fprintf(f, "\nlast");
    rewind(f);
    TpIni gl = { 0 };
    char l[TP_LINE];
    CHECK("getline: CRLF taken off", tp_getline(f, l, sizeof l, &gl) && !strcmp(l, "first"));
    CHECK("getline: a long line skipped, the next one read", tp_getline(f, l, sizeof l, &gl) && !strcmp(l, "last") && gl.bad == 1);
    CHECK("getline: then the end", !tp_getline(f, l, sizeof l, &gl));
    fclose(f); unlink(path);

    /* .png headers */
    uint8_t d[128];
    uint32_t w, h, depth, ch;
    png_head(d, 64, 32, 8, 6);
    CHECK("png: RGBA 8", tp_png_header(d, 33, &w, &h, &depth, &ch) && w == 64 && h == 32 && ch == 4);
    CHECK("png: too short", !tp_png_header(d, 32, &w, &h, &depth, &ch));
    png_head(d, 64, 32, 4, 2);
    CHECK("png: colour with 4 bits is not valid", !tp_png_header(d, 33, &w, &h, &depth, &ch));
    png_head(d, 64, 32, 16, 3);
    CHECK("png: a 16-bit palette is not valid", !tp_png_header(d, 33, &w, &h, &depth, &ch));
    png_head(d, 64, 32, 8, 5);
    CHECK("png: colour type 5 does not exist", !tp_png_header(d, 33, &w, &h, &depth, &ch));
    png_head(d, TP_MAX_SIDE + 1, 32, 8, 6);
    CHECK("png: wider than any texture", !tp_png_header(d, 33, &w, &h, &depth, &ch));
    png_head(d, 0, 32, 8, 6);
    CHECK("png: zero wide", !tp_png_header(d, 33, &w, &h, &depth, &ch));
    png_head(d, 64, 32, 8, 6); d[28] = 2;
    CHECK("png: unknown interlace", !tp_png_header(d, 33, &w, &h, &depth, &ch));
    png_head(d, 64, 32, 8, 6); d[1] = 'Q';
    CHECK("png: not the signature", !tp_png_header(d, 33, &w, &h, &depth, &ch));

    /* .dds levels */
    uint64_t off, bytes;
    const uint64_t l0 = 512 / 4 * 512 / 4 * 16, l1 = 256 / 4 * 256 / 4 * 16;
    dds_head(d, 512, 512, 10);
    CHECK("dds: the 256 level for a cap of 256", tp_dds_level(d, 128 + l0 + l1, 256, &off, &bytes, &w, &h) && off == 128 + l0 && bytes == l1 && w == 256);
    CHECK("dds: the level past the end of the file", !tp_dds_level(d, 128 + l0 + l1 - 1, 256, &off, &bytes, &w, &h));
    CHECK("dds: the first level when it fits", tp_dds_level(d, 128 + l0, 512, &off, &bytes, &w, &h) && off == 128 && bytes == l0);
    dds_head(d, 512, 512, 1);
    CHECK("dds: one level larger than the cap is still its only one", tp_dds_level(d, 128 + l0, 256, &off, &bytes, &w, &h) && w == 512);
    dds_head(d, 512, 512, 33);
    CHECK("dds: 33 levels", !tp_dds_level(d, 1u << 30, 256, &off, &bytes, &w, &h));
    dds_head(d, 100000, 512, 1);
    CHECK("dds: too wide", !tp_dds_level(d, 1u << 30, 256, &off, &bytes, &w, &h));
    dds_head(d, 512, 512, 1); memcpy(d + 84, "DXT1", 4);
    CHECK("dds: not DXT5", !tp_dds_level(d, 1u << 30, 256, &off, &bytes, &w, &h));

    CHECK("levels of 512x256", tp_levels(512, 256) == 10);
    CHECK("etc bytes of 4x4 with alpha, one level", tp_etc_bytes(4, 4, 1, 1) == 16);
    CHECK("etc bytes of 8x8, all levels", tp_etc_bytes(8, 8, 4, 0) == 32 + 8 + 8 + 8);

    /* paths through links */
    char dir[] = "/tmp/texpack-d-XXXXXX";
    if (mkdtemp(dir)) {
        char p[600];
        snprintf(p, sizeof p, "%s/real", dir); mkdir(p, 0755);
        snprintf(p, sizeof p, "%s/real/a.png", dir); close(open(p, O_CREAT | O_WRONLY, 0644));
        snprintf(p, sizeof p, "%s/linked", dir); if (symlink("real", p)) perror("symlink");
        snprintf(p, sizeof p, "%s/real/b.png", dir); if (symlink("a.png", p)) perror("symlink");
        const int root = open(dir, O_RDONLY | O_DIRECTORY);
        struct stat s;
        int fd2 = tp_open(root, "real/a.png");
        CHECK("open: a plain file", fd2 >= 0);
        if (fd2 >= 0) close(fd2);
        errno = 0;
        CHECK("open: through a linked folder fails with ELOOP", tp_open(root, "linked/a.png") < 0 && errno == ELOOP);
        errno = 0;
        CHECK("open: a linked file fails with ELOOP", tp_open(root, "real/b.png") < 0 && errno == ELOOP);
        CHECK("stat: a linked file is seen as a link", !tp_stat(root, "real/b.png", &s) && S_ISLNK(s.st_mode));
        errno = 0;
        CHECK("stat: missing", tp_stat(root, "real/c.png", &s) && errno == ENOENT);
        errno = 0;
        CHECK("stat: through a linked folder fails with ELOOP", tp_stat(root, "linked/a.png", &s) && errno == ELOOP);
        close(root);
        snprintf(p, sizeof p, "rm -rf '%s'", dir);
        if (system(p)) {}
    }

    printf("texpack: %d passed, %d failed\n", g_pass, g_fail);
    return g_fail != 0;
}
