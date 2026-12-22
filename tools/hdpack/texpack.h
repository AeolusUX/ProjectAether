/* Shared by tools/hdpack/hdpack.c and runtime/gles/rt_gpu_gles.c, so that both read a PPSSPP texture pack the same
 * way: textures.ini, the pack's paths (never out of the pack, never through a link) and the headers of its
 * .png and .dds files, checked before anything is decoded. Everything is static: include it in one file each. */
#ifndef AETHER_TEXPACK_H
#define AETHER_TEXPACK_H
#include <errno.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

#define TP_LINE 2048        /* a longer line of textures.ini is left out whole */
#define TP_MAX_LINES 100000 /* texture lines read at most; more are counted, not used */
#define TP_MAX_SIDE 8192    /* the largest picture side looked at */

typedef struct {
    int section;     /* 0 before the first [section], 1 [options], 2 [hashes], 3 any other */
    int quick;       /* hash = quick seen */
    int hash_seen;
    char mode[32];   /* the hash mode as written, for the message */
    unsigned bad;    /* lines left out: too long or malformed */
    unsigned lines;  /* texture lines used */
    unsigned over;   /* texture lines past TP_MAX_LINES */
} TpIni;

/* the next line, without its line end; a line longer than the buffer is skipped whole and counted. 0: the end */
static inline int tp_getline(FILE *f, char *l, size_t n, TpIni *st) {
    for (;;) {
        if (!fgets(l, (int)n, f)) return 0;
        size_t k = strlen(l);
        if (k && l[k - 1] == '\n') l[--k] = 0;
        else if (!feof(f)) {
            int c;
            while ((c = fgetc(f)) != EOF && c != '\n') {}
            st->bad++;
            continue;
        }
        if (k && l[k - 1] == '\r') l[--k] = 0;
        return 1;
    }
}
static inline char *tp_trim(char *s) {
    while (*s == ' ' || *s == '\t') s++;
    size_t k = strlen(s);
    while (k && (s[k - 1] == ' ' || s[k - 1] == '\t')) s[--k] = 0;
    return s;
}
/* a path inside the pack: backslashes become slashes; no leading slash, and no empty, "." or ".." part */
static inline int tp_relpath(char *v) {
    for (char *c = v; *c; c++) if (*c == '\\') *c = '/';
    if (!*v || *v == '/') return 0;
    for (const char *p = v;;) {
        const char *e = strchr(p, '/');
        const size_t k = e ? (size_t)(e - p) : strlen(p);
        if (!k || (k == 1 && p[0] == '.') || (k == 2 && p[0] == '.' && p[1] == '.')) return 0;
        if (!e) return 1;
        p = e + 1;
    }
}
/* One line of textures.ini (changed in place). 1: a texture, *name the last 8 of its 24 hex digits, *file its
 * picture inside the pack. "hash" counts in [options] (or before any section), textures in [hashes] (or before
 * any section), as PPSSPP has them; "#" starts a comment, as does ";" at the start of a line. */
static inline int tp_ini_line(TpIni *st, char *l, uint32_t *name, char **file) {
    char *s = tp_trim(l);
    if (!*s || *s == '#' || *s == ';') return 0;
    if (*s == '[') {
        char *e = strchr(s, ']');
        if (!e) { st->bad++; return 0; }
        *e = 0; s = tp_trim(s + 1);
        st->section = !strcasecmp(s, "options") ? 1 : !strcasecmp(s, "hashes") ? 2 : 3;
        return 0;
    }
    char *eq = strchr(s, '=');
    if (!eq) { st->bad++; return 0; }
    *eq = 0;
    char *key = tp_trim(s), *val = eq + 1, *c = strchr(val, '#');
    if (c) *c = 0;
    val = tp_trim(val);
    if (!strcasecmp(key, "hash")) {
        if (st->section <= 1) {
            snprintf(st->mode, sizeof st->mode, "%s", val);
            st->hash_seen = 1;
            st->quick = !strcasecmp(val, "quick");
        }
        return 0;
    }
    if (st->section != 0 && st->section != 2) return 0;
    if (strlen(key) != 24 || strspn(key, "0123456789abcdefABCDEF") != 24) return 0;
    const size_t k = strlen(val);
    if (k < 5 || (strcasecmp(val + k - 4, ".dds") && strcasecmp(val + k - 4, ".png"))) return 0;
    if (!tp_relpath(val)) { st->bad++; return 0; }
    if (st->lines >= TP_MAX_LINES) { st->over++; return 0; }
    st->lines++;
    *name = (uint32_t)strtoul(key + 16, NULL, 16);
    *file = val;
    return 1;
}
/* why the pack cannot be used, or NULL */
static inline const char *tp_ini_problem(const TpIni *st, unsigned textures) {
    if (!st->hash_seen) return "This texture pack cannot be used: its textures.ini has no \"hash = quick\".";
    if (!st->quick) return "This texture pack cannot be used: only \"hash = quick\" works.";
    if (!textures) return "This texture pack has no .png or .dds textures.";
    return NULL;
}

/* Walks REL beneath the folder ROOT (an open descriptor), each folder opened with O_NOFOLLOW: a link anywhere in
 * the path fails with ELOOP (or ENOTDIR). *base: the last part. Returns the folder's descriptor (ROOT itself when
 * REL has no folder), -1 on failure. Close it unless it is ROOT. */
static inline int tp_walk(int root, const char *rel, char *buf, size_t n, const char **base) {
    if (strlen(rel) >= n) { errno = ENAMETOOLONG; return -1; }
    strcpy(buf, rel);
    int dir = root;
    char *p = buf;
    for (;;) {
        char *slash = strchr(p, '/');
        if (!slash) { *base = p; return dir; }
        *slash = 0;
        const int d = openat(dir, p, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        int e = errno;
        struct stat ls;   /* Linux gives ENOTDIR for a linked folder here: say ELOOP, so it reads as a link */
        if (d < 0 && e == ENOTDIR && !fstatat(dir, p, &ls, AT_SYMLINK_NOFOLLOW) && S_ISLNK(ls.st_mode)) e = ELOOP;
        if (dir != root) close(dir);
        if (d < 0) { errno = e; return -1; }
        dir = d;
        p = slash + 1;
    }
}
/* the file REL of the pack, opened for reading, never through a link */
static inline int tp_open(int root, const char *rel) {
    char buf[TP_LINE];
    const char *base;
    const int dir = tp_walk(root, rel, buf, sizeof buf, &base);
    if (dir < 0) return -1;
    const int fd = openat(dir, base, O_RDONLY | O_NOFOLLOW | O_CLOEXEC | O_NOCTTY), e = errno;
    if (dir != root) close(dir);
    errno = e;
    return fd;
}
/* lstat of REL of the pack: 0 with *st filled; a link at the end is reported as a link, not followed */
static inline int tp_stat(int root, const char *rel, struct stat *st) {
    char buf[TP_LINE];
    const char *base;
    const int dir = tp_walk(root, rel, buf, sizeof buf, &base);
    if (dir < 0) return -1;
    const int r = fstatat(dir, base, st, AT_SYMLINK_NOFOLLOW), e = errno;
    if (dir != root) close(dir);
    errno = e;
    return r;
}
/* reads n bytes at off, through EINTR and short reads. 0, or -1 with errno (EIO for the end of the file) */
static inline int tp_pread_all(int fd, void *d, size_t n, uint64_t off) {
    size_t got = 0;
    while (got < n) {
        const ssize_t r = pread(fd, (char *)d + got, n - got, (off_t)(off + got));
        if (r > 0) { got += (size_t)r; continue; }
        if (r < 0 && errno == EINTR) continue;
        if (!r) errno = EIO;
        return -1;
    }
    return 0;
}

static inline uint32_t tp_be32(const uint8_t *p) { return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3]; }
static inline uint32_t tp_le32(const uint8_t *p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
/* A .png's size from its first 33 bytes: the signature and a valid IHDR. *bits: bits per pixel of its rows */
static inline int tp_png_header(const uint8_t *d, size_t n, uint32_t *w, uint32_t *h, uint32_t *depth, uint32_t *channels) {
    if (n < 33 || memcmp(d, "\x89PNG\r\n\x1a\n", 8) || tp_be32(d + 8) != 13 || memcmp(d + 12, "IHDR", 4)) return 0;
    *w = tp_be32(d + 16); *h = tp_be32(d + 20); *depth = d[24];
    const uint32_t type = d[25];
    switch (type) {
        case 0: *channels = 1; break;                     /* grey: 1, 2, 4, 8, 16 bits */
        case 2: *channels = 3; break;                     /* colour: 8, 16 */
        case 3: *channels = 1; break;                     /* palette: 1, 2, 4, 8 */
        case 4: *channels = 2; break;                     /* grey and alpha: 8, 16 */
        case 6: *channels = 4; break;                     /* colour and alpha: 8, 16 */
        default: return 0;
    }
    const uint32_t b = *depth;
    if (b != 1 && b != 2 && b != 4 && b != 8 && b != 16) return 0;
    if ((type == 2 || type == 4 || type == 6) && b < 8) return 0;
    if (type == 3 && b == 16) return 0;
    if (d[26] || d[27] || d[28] > 1) return 0;            /* deflate, filter 0, interlace 0 or 1 */
    return *w && *h && *w <= TP_MAX_SIDE && *h <= TP_MAX_SIDE;
}
/* The level of a DXT5 .dds to read: the first of at most CAP pixels, or its last level when there is no such one.
 * From its 128 byte header and the file's size; 1: *off and *bytes of that level, *w and *h its size. */
static inline int tp_dds_level(const uint8_t *d, uint64_t file_size, uint32_t cap, uint64_t *off, uint64_t *bytes, uint32_t *w, uint32_t *h) {
    if (memcmp(d, "DDS ", 4) || memcmp(d + 84, "DXT5", 4)) return 0;
    uint32_t hh = tp_le32(d + 12), ww = tp_le32(d + 16), levels = tp_le32(d + 28);
    if (!levels) levels = 1;
    if (levels > 32) return 0;
    if (!ww || !hh || ww > TP_MAX_SIDE || hh > TP_MAX_SIDE) return 0;
    uint64_t o = 128;
    while ((ww > cap || hh > cap) && levels > 1) {
        o += (uint64_t)((ww + 3) / 4) * ((hh + 3) / 4) * 16;
        ww = ww > 1 ? ww / 2 : 1; hh = hh > 1 ? hh / 2 : 1; levels--;
    }
    const uint64_t n = (uint64_t)((ww + 3) / 4) * ((hh + 3) / 4) * 16;
    if (o > file_size || n > file_size - o) return 0;
    *off = o; *bytes = n; *w = ww; *h = hh;
    return 1;
}
/* the bytes of an ETC2 texture of all its levels, as the pack stores it */
static inline uint64_t tp_etc_bytes(uint32_t w, uint32_t h, uint32_t levels, int alpha) {
    uint64_t n = 0;
    for (uint32_t l = 0; l < levels; l++) {
        const uint32_t x = w >> l ? w >> l : 1, y = h >> l ? h >> l : 1;
        n += (uint64_t)((x + 3) / 4) * ((y + 3) / 4) * (alpha ? 16 : 8);
    }
    return n;
}
/* levels from w x h down to 1 x 1 */
static inline uint32_t tp_levels(uint32_t w, uint32_t h) {
    uint32_t l = 1;
    for (uint32_t m = w > h ? w : h; m > 1; m >>= 1) l++;
    return l;
}
#endif
