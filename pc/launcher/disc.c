/*
 * The launcher's disc image reader: plain ISO 9660 (both layers of the
 * dual-layer disc) plus the game's own archive directories (XENOSAGA.n0, as
 * xglCdGetFilePosSub in src/main/xgl_cd.c reads them). The same logic as
 * pc/tools/pss2mp4.py and pc/tools/appimage/extract_disc.py, in C so the
 * launcher needs no Python (Windows).
 */
#include <ctype.h>
#include <stdlib.h>
#include <string.h>

#include "launcher.h"

#define SECTOR 2048u

static uint32_t le32(const uint8_t *p) { return p[0] | p[1] << 8 | p[2] << 16 | (uint32_t)p[3] << 24; }

int disc_read(Disc *d, uint64_t offset, void *buf, size_t n)
{
    if (lp_fseek(d->f, (long long)offset, SEEK_SET) != 0)
        return -1;
    return fread(buf, 1, n, d->f) == n ? 0 : -1;
}

/* One ISO 9660 directory record. */
typedef struct Rec {
    char name[64];
    uint32_t lba, size;
    int is_dir;
} Rec;

/* Reads the directory extent at lba (layer-relative sector + base); returns the records (malloc). */
static int records(Disc *d, uint32_t base, uint32_t lba, uint32_t size, Rec **out)
{
    uint8_t *data;
    Rec *r = NULL;
    int n = 0, cap = 0;
    uint32_t pos = 0;

    *out = NULL;
    if (size > (16u << 20) || !(data = malloc(size ? size : 1)))
        return -1;
    if (disc_read(d, (uint64_t)(base + lba) * SECTOR, data, size) != 0) {
        free(data);
        return -1;
    }
    while (pos < size) {
        uint8_t len = data[pos];
        uint8_t nl;

        if (len == 0) {                 /* rest of this sector is padding */
            pos = (pos / SECTOR + 1) * SECTOR;
            continue;
        }
        if (pos + len > size || len < 34)
            break;
        nl = data[pos + 32];
        if (!(nl == 1 && (data[pos + 33] == 0 || data[pos + 33] == 1)) && 33u + nl <= len) {
            if (n == cap) {
                Rec *nr = realloc(r, (size_t)(cap = cap ? cap * 2 : 64) * sizeof(Rec));

                if (!nr)
                    break;
                r = nr;
            }
            {
                int k = 0;

                for (int i = 0; i < nl && k < 63 && data[pos + 33 + i] != ';'; i++)
                    r[n].name[k++] = (char)data[pos + 33 + i];
                r[n].name[k] = 0;
            }
            r[n].lba = le32(data + pos + 2);
            r[n].size = le32(data + pos + 10);
            r[n].is_dir = (data[pos + 25] & 2) != 0;
            n++;
        }
        pos += len;
    }
    free(data);
    *out = r;
    return n;
}

int disc_open(Disc *d, const char *path, char *err, size_t errsize)
{
    uint8_t pvd[SECTOR];
    Rec *r;
    int n, found = 0;

    memset(d, 0, sizeof(*d));
    snprintf(d->path, sizeof(d->path), "%s", path);
    if (!(d->f = fopen(path, "rb"))) {
        snprintf(err, errsize, "Cannot open this file.");
        return -1;
    }
    if (disc_read(d, 16 * SECTOR, pvd, SECTOR) != 0 || memcmp(pvd + 1, "CD001", 5) != 0) {
        snprintf(err, errsize, "This is not a disc image (.iso).");
        disc_close(d);
        return -1;
    }
    d->layers = 1;
    d->base[0] = 0;
    d->root[0] = le32(pvd + 158);
    d->root_size[0] = le32(pvd + 166);
    {   /* layer 1: its own volume descriptor at layer 0's volume size; counts from that sector - 16 */
        uint32_t vs = le32(pvd + 80);
        uint8_t p1[SECTOR];

        if (disc_read(d, (uint64_t)vs * SECTOR, p1, SECTOR) == 0 && memcmp(p1 + 1, "CD001", 5) == 0) {
            d->base[1] = vs - 16;
            d->root[1] = le32(p1 + 158);
            d->root_size[1] = le32(p1 + 166);
            d->layers = 2;
        }
    }
    n = records(d, 0, d->root[0], d->root_size[0], &r);
    for (int i = 0; i < n; i++)
        if (!r[i].is_dir && strcmp(r[i].name, "SLUS_204.69") == 0)
            found = 1;
    free(r);
    if (!found) {
        char other[64] = "";

        /* another release of the game (or another game): name its serial */
        n = records(d, 0, d->root[0], d->root_size[0], &r);
        for (int i = 0; i < n && !other[0]; i++)
            if (!r[i].is_dir && strlen(r[i].name) == 11 && r[i].name[0] == 'S' && r[i].name[4] == '_' &&
                r[i].name[8] == '.')
                snprintf(other, sizeof(other), "%s", r[i].name);
        free(r);
        if (!strcmp(other, "SLPS_250.50") || !strcmp(other, "SLPS_290.05"))
            snprintf(err, errsize, "This is the Japanese release of Xenosaga Episode I (%s%s). The port needs the "
                     "North American (USA) disc, SLUS-20469.", other,
                     !strcmp(other, "SLPS_290.05") ? ", Reloaded" : "");
        else if (other[0])
            snprintf(err, errsize, "This disc image is %s, not Xenosaga Episode I (USA, SLUS-20469).", other);
        else
            snprintf(err, errsize, "This is not Xenosaga Episode I (USA, SLUS-20469).");
        disc_close(d);
        return -1;
    }
    return 0;
}

/* ---- SHA-256 (FIPS 180-4), for the disc check ---- */

typedef struct Sha256 {
    uint32_t h[8];
    uint8_t buf[64];
    uint64_t len;
    size_t n;
} Sha256;

static uint32_t ror(uint32_t x, int k) { return x >> k | x << (32 - k); }

static void sha_block(Sha256 *s, const uint8_t *p)
{
    static const uint32_t K[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2 };
    uint32_t w[64], a, b, c, dd, e, f, g, h;

    for (int i = 0; i < 16; i++)
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    for (int i = 16; i < 64; i++)
        w[i] = w[i - 16] + (ror(w[i - 15], 7) ^ ror(w[i - 15], 18) ^ (w[i - 15] >> 3)) + w[i - 7] +
               (ror(w[i - 2], 17) ^ ror(w[i - 2], 19) ^ (w[i - 2] >> 10));
    a = s->h[0], b = s->h[1], c = s->h[2], dd = s->h[3], e = s->h[4], f = s->h[5], g = s->h[6], h = s->h[7];
    for (int i = 0; i < 64; i++) {
        uint32_t t1 = h + (ror(e, 6) ^ ror(e, 11) ^ ror(e, 25)) + ((e & f) ^ (~e & g)) + K[i] + w[i];
        uint32_t t2 = (ror(a, 2) ^ ror(a, 13) ^ ror(a, 22)) + ((a & b) ^ (a & c) ^ (b & c));

        h = g, g = f, f = e, e = dd + t1, dd = c, c = b, b = a, a = t1 + t2;
    }
    s->h[0] += a, s->h[1] += b, s->h[2] += c, s->h[3] += dd, s->h[4] += e, s->h[5] += f, s->h[6] += g, s->h[7] += h;
}

static void sha_init(Sha256 *s)
{
    static const uint32_t H0[8] = { 0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a,
                                    0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19 };

    memcpy(s->h, H0, sizeof(H0));
    s->len = 0;
    s->n = 0;
}

static void sha_update(Sha256 *s, const uint8_t *p, size_t n)
{
    s->len += n;
    while (n) {
        size_t k = 64 - s->n < n ? 64 - s->n : n;

        memcpy(s->buf + s->n, p, k);
        s->n += k, p += k, n -= k;
        if (s->n == 64) {
            sha_block(s, s->buf);
            s->n = 0;
        }
    }
}

static void sha_hex(Sha256 *s, char out[65])
{
    uint64_t bits = s->len * 8;
    uint8_t pad = 0x80, z = 0, l[8];

    sha_update(s, &pad, 1);
    while (s->n != 56)
        sha_update(s, &z, 1);
    for (int i = 0; i < 8; i++)
        l[i] = (uint8_t)(bits >> (56 - 8 * i));
    sha_update(s, l, 8);
    for (int i = 0; i < 8; i++)
        snprintf(out + 8 * i, 9, "%08x", (unsigned)s->h[i]);
}

#include "originals.h"     /* generated by build.sh from config/originals.json */

int disc_verify(Disc *d, char *err, size_t errsize)
{
    Rec *r;
    int n = records(d, 0, d->root[0], d->root_size[0], &r), bad = 0;
    static uint8_t buf[1 << 16];
    char first_bad[64] = "";

    for (size_t u = 0; u < sizeof(disc_originals) / sizeof(disc_originals[0]); u++) {
        const Rec *f = NULL;
        Sha256 s;
        char hex[65];
        uint64_t at;
        uint32_t left;

        for (int i = 0; i < n; i++)
            if (!r[i].is_dir && strcmp(r[i].name, disc_originals[u].file) == 0)
                f = &r[i];
        if (!f || f->size != disc_originals[u].size) {
            bad++;
            if (!first_bad[0])
                snprintf(first_bad, sizeof(first_bad), "%s", disc_originals[u].file);
            continue;
        }
        sha_init(&s);
        at = (uint64_t)f->lba * SECTOR;
        left = f->size;
        while (left) {
            uint32_t k = left < sizeof(buf) ? left : (uint32_t)sizeof(buf);

            if (disc_read(d, at, buf, k) != 0)
                break;
            sha_update(&s, buf, k);
            at += k;
            left -= k;
        }
        sha_hex(&s, hex);
        if (left || strcmp(hex, disc_originals[u].sha256) != 0) {
            bad++;
            if (!first_bad[0])
                snprintf(first_bad, sizeof(first_bad), "%s", disc_originals[u].file);
        }
    }
    free(r);
    if (bad) {
        snprintf(err, errsize, "This disc image is Xenosaga Episode I (USA), but %d of its %d program files %s not "
                 "match the retail disc (%s differs). The image is damaged or modified: please rip the disc "
                 "again.", bad, (int)(sizeof(disc_originals) / sizeof(disc_originals[0])), bad == 1 ? "does" : "do",
                 first_bad);
        return -1;
    }
    return 0;
}

void disc_close(Disc *d)
{
    if (d->f)
        fclose(d->f);
    d->f = NULL;
}

static int copy_out(Disc *d, uint32_t lba, uint32_t size, const char *dest)
{
    char tmp[LP_PATH + 8];
    FILE *o;
    static uint8_t buf[1 << 20];
    uint64_t at = (uint64_t)lba * SECTOR;
    uint32_t left = size;

    snprintf(tmp, sizeof(tmp), "%s.part", dest);
    if (!(o = fopen(tmp, "wb")))
        return -1;
    while (left) {
        uint32_t k = left < sizeof(buf) ? left : (uint32_t)sizeof(buf);

        if (disc_read(d, at, buf, k) != 0 || fwrite(buf, 1, k, o) != k) {
            fclose(o);
            lp_remove(tmp);
            return -1;
        }
        at += k;
        left -= k;
    }
    if (fclose(o) != 0)
        return -1;
    return lp_replace(tmp, dest);
}

static void upper(char *s)
{
    for (; *s; s++)
        *s = (char)toupper((unsigned char)*s);
}

int disc_extract_loose(Disc *d, const char *out_dir, char *err, size_t errsize)
{
    Rec *r, *s;
    int n, m, found = 0;
    char path[LP_PATH], name[64];

    if (lp_mkdirs(out_dir) != 0) {
        snprintf(err, errsize, "Cannot create %s", out_dir);
        return -1;
    }
    n = records(d, 0, d->root[0], d->root_size[0], &r);
    for (int i = 0; i < n; i++) {
        snprintf(name, sizeof(name), "%s", r[i].name);
        upper(name);
        if (r[i].is_dir && strcmp(name, "IOP") == 0) {
            snprintf(path, sizeof(path), "%s%cIOP", out_dir, LP_SEP);
            lp_mkdirs(path);
            m = records(d, 0, r[i].lba, r[i].size, &s);
            for (int j = 0; j < m; j++) {
                char sub[64];

                if (s[j].is_dir)
                    continue;
                snprintf(sub, sizeof(sub), "%s", s[j].name);
                upper(sub);
                snprintf(path, sizeof(path), "%s%cIOP%c%s", out_dir, LP_SEP, LP_SEP, sub);
                if (copy_out(d, s[j].lba, s[j].size, path) != 0)
                    goto fail;
                found++;
            }
            free(s);
        } else if (!r[i].is_dir && (strcmp(name, "SYSTEM.CNF") == 0 || strcmp(name, "SLUS_204.69") == 0 ||
                                    (strncmp(name, "OV", 2) == 0 && strlen(name) > 4 &&
                                     strcmp(name + strlen(name) - 4, ".OVL") == 0))) {
            snprintf(path, sizeof(path), "%s%c%s", out_dir, LP_SEP, name);
            if (copy_out(d, r[i].lba, r[i].size, path) != 0)
                goto fail;
            found++;
        }
    }
    free(r);
    if (found < 8) {
        snprintf(err, errsize, "Only %d game files found on the disc image.", found);
        return -1;
    }
    return 0;
fail:
    free(r);
    snprintf(err, errsize, "Could not copy the game files to %s (disk full?)", out_dir);
    return -1;
}

/* ---- the archives ---- */

typedef struct MediaList {
    DiscFile *v;
    int n, cap;
} MediaList;

static int seen(const MediaList *l, const char *name, int kind)
{
    for (int i = 0; i < l->n; i++)
        if (l->v[i].kind == kind && strcmp(l->v[i].name, name) == 0)
            return 1;
    return 0;
}

/* Adds path (archive or ISO name) when it is a movie or stream. */
static void add_media(MediaList *l, const char *path, uint64_t offset, uint32_t size)
{
    const char *base = path, *dot;
    char name[64], ext[8];
    size_t n;
    int kind;

    for (const char *p = path; *p; p++)
        if (*p == '\\' || *p == '/')
            base = p + 1;
    dot = strrchr(base, '.');
    if (!dot || strlen(dot) > 5)
        return;
    snprintf(ext, sizeof(ext), "%s", dot + 1);
    upper(ext);
    if (strcmp(ext, "PSS") == 0)
        kind = MEDIA_MOVIE;
    else if (strcmp(ext, "VDS") == 0)
        kind = MEDIA_STREAM_STEREO;
    else if (strcmp(ext, "VDM") == 0)
        kind = MEDIA_STREAM_MONO;
    else if (strcmp(ext, "IPU") == 0 && base == path)
        kind = MEDIA_MOVIE_IPU;     /* the silent logos (namco, logo_msi); movie\small\ are texture movies */
    else
        return;
    n = (size_t)(dot - base);
    if (n == 0 || n >= sizeof(name))
        return;
    memcpy(name, base, n);
    name[n] = 0;
    if (kind == MEDIA_MOVIE || kind == MEDIA_MOVIE_IPU)
        upper(name);            /* the game asks for \DATA\MOVIE\MPEG2\NAME.PSS */
    if (seen(l, name, kind) || size == 0)
        return;
    if (l->n == l->cap) {
        DiscFile *nv = realloc(l->v, (size_t)(l->cap = l->cap ? l->cap * 2 : 256) * sizeof(DiscFile));

        if (!nv)
            return;
        l->v = nv;
    }
    snprintf(l->v[l->n].name, sizeof(l->v[l->n].name), "%s", name);
    l->v[l->n].offset = offset;
    l->v[l->n].size = size;
    l->v[l->n].kind = kind;
    l->n++;
}

/* The archive directory: from byte 1, records [flags][...] until a zero
 * flags byte. flags & 0x80: a directory, [flags][levels up][name]; else a
 * file, [flags][name][lbn offset:3][stored bytes:4] (+ [size:3] when flags &
 * 0x40: packed). The record length (name included) is flags & 0x3f. */
static void walk_table(MediaList *l, const uint8_t *t, uint32_t len, uint64_t table_lba)
{
    char dirs[16][160];
    int depth = 0;
    uint32_t i = 1;

    dirs[0][0] = 0;
    while (i < len && t[i]) {
        uint8_t fl = t[i];
        uint32_t ln = fl & 0x3F;

        if (ln < 1 || i + ln > len)
            break;
        if (fl & 0x80) {
            if (i + 2 > len)
                break;
            depth -= t[i + 1];
            if (depth < 0)
                depth = 0;
            if (depth + 1 < 16) {
                int k = snprintf(dirs[depth + 1], sizeof(dirs[0]), "%s", dirs[depth]);
                for (uint32_t j = i + 2; j < i + ln && k < (int)sizeof(dirs[0]) - 2; j++)
                    dirs[depth + 1][k++] = (char)t[j];
                dirs[depth + 1][k++] = '\\';
                dirs[depth + 1][k] = 0;
                depth++;
            }
            i += ln;
        } else {
            char path[256];
            const uint8_t *r;
            int k;

            if (i + ln + 7 > len)
                break;
            k = snprintf(path, sizeof(path), "%s", dirs[depth]);
            for (uint32_t j = i + 1; j < i + ln && k < (int)sizeof(path) - 1; j++)
                path[k++] = (char)t[j];
            path[k] = 0;
            r = t + i + ln;
            if (!(fl & 0x40)) {     /* packed files are never movies or streams */
                uint32_t off = r[0] | r[1] << 8 | r[2] << 16;

                add_media(l, path, (table_lba + off) * SECTOR, le32(r + 3));
            }
            i += ln + 7 + ((fl & 0x40) ? 3 : 0);
        }
    }
}

int disc_media(Disc *d, DiscFile **out)
{
    MediaList l = { 0 };

    for (int layer = 0; layer < d->layers; layer++) {
        Rec *r;
        int n = records(d, d->base[layer], d->root[layer], d->root_size[layer], &r);

        for (int i = 0; i < n; i++) {
            char up[64];
            size_t ul;
            uint8_t *t;

            snprintf(up, sizeof(up), "%s", r[i].name);
            upper(up);
            ul = strlen(up);
            if (r[i].is_dir || strncmp(up, "XENOSAGA.", 9) != 0 || up[ul - 1] != '0' || r[i].size > (8u << 20))
                continue;
            if (!(t = malloc(r[i].size)))
                continue;
            if (disc_read(d, (uint64_t)(d->base[layer] + r[i].lba) * SECTOR, t, r[i].size) == 0)
                walk_table(&l, t, r[i].size, d->base[layer] + r[i].lba);
            free(t);
        }
        free(r);
    }
    /* loose files too (a depth-limited walk of each layer) */
    for (int layer = 0; layer < d->layers; layer++) {
        struct { uint32_t lba, size; int depth; } stack[256];
        int sp = 0;

        stack[sp].lba = d->root[layer];
        stack[sp].size = d->root_size[layer];
        stack[sp++].depth = 0;
        while (sp > 0) {
            Rec *r;
            int n;

            sp--;
            n = records(d, d->base[layer], stack[sp].lba, stack[sp].size, &r);
            {
                int depth = stack[sp].depth;

                for (int i = 0; i < n; i++) {
                    if (r[i].is_dir) {
                        if (depth < 8 && sp < 255) {
                            stack[sp].lba = r[i].lba;
                            stack[sp].size = r[i].size;
                            stack[sp++].depth = depth + 1;
                        }
                    } else {
                        add_media(&l, r[i].name, (uint64_t)(d->base[layer] + r[i].lba) * SECTOR, r[i].size);
                    }
                }
            }
            free(r);
        }
    }
    *out = l.v;
    return l.n;
}
