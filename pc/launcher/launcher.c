/*
 * Xenosaga Episode I PC port: the settings launcher.
 *
 * Opens before the game every time: finds the disc image (remembered),
 * copies the few loose files the game opens by name, converts the disc's
 * movies and streams into mods/Original once (convert.c), and shows the
 * options (renderer, fullscreen, widescreen, internal resolution). Launch
 * starts the game with them as environment variables. Gamepad (SDL game
 * controller), keyboard and mouse all work everywhere.
 *
 *   xenosaga-launcher [--auto] [disc.iso] [-- game command...]
 *
 * --auto starts the game at once with the saved settings when nothing needs
 * doing (no disc to choose, nothing to convert). Without "--" the game is
 * "xenosaga" (Windows: xenosaga-game.exe) next to the launcher.
 *
 * HD window (Windows, only when xrender.exe sits next to the launcher): the
 * "HD window" option (--hd / --no-hd set it from the command line, and it is
 * remembered) starts the HD renderer
 * (xrender live --window) beside the game and points the game's scene link
 * (XENO_PC_SCENE_CAPTURE) at it. Its window is then the one window: the
 * game's own stays hidden (XENO_PC_HD_WINDOW, pc/src/pc_hdlink.c).
 * launcher.ini's hd_text= (a, b, c1, c2 or c3; default c1) is the text style
 * it starts with; F4 in the HD window cycles them. hd_shadow= (0 to 2, default
 * 1) scales the HD text's drop shadow offset: 1 is the game's +2,+3 pixels,
 * which shows more shadow beside the thinner HD letters. hd_tex= (1, the
 * default, or 0) passes the HD texture pack, the hd-tex folder next to
 * xrender.exe, as --hd-tex when that folder exists (the renderer's
 * tools/phase5/build_pack.py builds it from the player's own disc).
 * upscaler= (off, the default; fsr; dlss or dlaa on NVIDIA RTX) and
 * upscale_quality= (quality, the default; balanced, performance or ultra)
 * pass the HD renderer's temporal upscaler (--upscaler, --upscale-quality;
 * its research/60-upscalers.md). There is no menu row for them yet.
 * msaa= (4, the default; 1, 2 or 8) is the HD window's multisampling when
 * upscaler=off (--msaa); an upscaler smooths edges itself.
 *
 * First run of the HD package (hdprep.c): after the conversion, xrender
 * builds the HD text styles (hd-text) and the HD texture pack (hd-tex, when
 * hd_tex=1) from the disc into the launcher's folder (or the data folder when
 * that is not writable); "xrender gpu-check" decides first whether this PC can
 * run the HD renderer at all, and when it cannot the HD window stays off and
 * says why. The disc image is checked against config/originals.json (the
 * six EE files' SHA-256) before anything is copied or converted.
 *
 * --prepare runs the first-run steps without a window and exits: the disc
 * check, the loose files, the conversion and the HD steps, with progress on
 * stdout ("convert ...", "hd ...", then "done" or "error ..."); exit 0 when
 * all of it is in place, 1 for the disc, 2 when an HD step failed, 3 when
 * the conversion could not start. With --hd it includes the HD steps.
 *
 * Before each heavy step (the conversion, the HD text, the HD texture pack)
 * the launcher checks that its folder can be written and that the drive has
 * the measured size of what the step writes plus a margin (space_check,
 * launcher.h's NEED_*). When it does not, the step does not start and the
 * setup panel (or --prepare's "error" line) says how much is needed and how
 * much is free. XENO_LAUNCHER_FREE_MB=<n> pretends n MiB are free, to show
 * that path without filling a disk.
 *
 * Shared conversions: launcher.ini's shared_mods=<another install's mods
 * folder> (relative to the launcher's folder, or absolute) is used read-only
 * when its Original folder already holds every converted movie and track:
 * the game then gets XENO_PC_ORIGINAL_DIR and nothing is converted here. When
 * any file is missing there, this install converts its own as usual.
 *
 * Environment (all optional): XENO_PC_MODS_DIR (mods folder), XENO_PC_DATA_DIR
 * (saves, extracted files, logs), XENO_LAUNCHER_CONFIG_DIR (settings),
 * XENO_FFMPEG (the ffmpeg command), XENO_LAUNCHER_NOTE (a line shown under the
 * renderer choice, e.g. the AppImage's missing-32-bit-GL-driver hint).
 */
#include <SDL.h>
#include <ctype.h>
#ifdef _WIN32
#include <process.h>
#endif
#include <math.h>
#include <stdlib.h>
#include <string.h>

#include "launcher.h"
#include "font_atlas.h"

#define VW 1280
#define VH 720

/* ---- settings ---- */

typedef struct Settings {
    int gl, fullscreen, widescreen, scale, hd;
    int aspect;                 /* index into ws_ids: 4:3, 16:9, 21:9, 32:9 or the screen's own */
    int hud_edges;              /* past 16:9, the HUD at the screen's edges (else within the middle 16:9) */
    char disc[LP_PATH], shared_mods[LP_PATH];
    char hd_text[8];            /* the HD window's starting text style: a, b, c1, c2 or c3 */
    double hd_shadow;           /* the HD text's drop shadow offset, times the game's (0 to 2) */
    int hd_tex;                 /* use the HD texture pack (hd-tex next to xrender.exe) when it exists */
    char upscaler[8];           /* the HD window's temporal upscaler: off, fsr, dlss or dlaa */
    char upscale_quality[16];   /* its preset: quality, balanced, performance or ultra */
    int msaa;                   /* the HD window's multisampling with upscaler=off: 1, 2, 4 or 8 */
} Settings;

static Settings set;

/* The aspect the game draws for (XENO_PC_WIDESCREEN, research 35): 4:3, a fixed
 * width, or the screen's own ("screen": its size, so any aspect up to 32:9). */
enum { WS_43, WS_169, WS_219, WS_329, WS_SCREEN, WS_COUNT };
static const char *const ws_ids[WS_COUNT] = { "4:3", "16:9", "21:9", "32:9", "screen" };

/* The aspect string passed on ("16:9", "3440x1440"); "4:3" when not wider. */
static const char *ws_value(char *out, size_t n)
{
    SDL_Rect b;

    if (set.aspect != WS_SCREEN) {
        snprintf(out, n, "%s", ws_ids[set.aspect]);
        return out;
    }
    if (SDL_GetDisplayBounds(0, &b) == 0 && b.h > 0 && b.w * 3 > b.h * 4 + b.h / 50)
        snprintf(out, n, "%dx%d", b.w, b.h);
    else
        snprintf(out, n, "4:3");
    return out;
}

/* How wide that is, for the settings page */
static double ws_ratio(void)
{
    char v[32];
    int a = 0, b = 0;

    ws_value(v, sizeof(v));
    if (sscanf(v, "%d:%d", &a, &b) == 2 || sscanf(v, "%dx%d", &a, &b) == 2)
        return b ? (double)a / b : 4.0 / 3.0;
    return 4.0 / 3.0;
}
static char conf_dir[LP_PATH], conf_file[LP_PATH], data_dir[LP_PATH], mods_dir[LP_PATH];
static char extract_dir[LP_PATH], ffmpeg_cmd[LP_PATH], log_path[LP_PATH], exe_dir[LP_PATH];

static void load_settings(void)
{
    FILE *f = fopen(conf_file, "r");
    char line[LP_PATH + 32];

    set.gl = 1;
    set.fullscreen = 1;
    set.widescreen = 1;
    set.aspect = -1;            /* none in the file: the screen's own, or widescreen= below */
    set.hud_edges = 0;
    set.scale = 0;              /* chosen from the display below */
    set.hd = -1;                /* none in the file: on when the HD renderer is there */
    set.disc[0] = 0;
    set.shared_mods[0] = 0;
    snprintf(set.hd_text, sizeof(set.hd_text), "c1");
    set.hd_shadow = 1.0;
    set.hd_tex = 1;
    snprintf(set.upscaler, sizeof(set.upscaler), "off");
    snprintf(set.upscale_quality, sizeof(set.upscale_quality), "quality");
    set.msaa = 4;
    if (!f) {
        set.aspect = WS_SCREEN;
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *eq = strchr(line, '='), *v;
        size_t n;

        if (!eq)
            continue;
        *eq = 0;
        v = eq + 1;
        n = strlen(v);
        while (n && (v[n - 1] == '\n' || v[n - 1] == '\r'))
            v[--n] = 0;
        if (!strcmp(line, "renderer"))
            set.gl = strcmp(v, "software") != 0;
        else if (!strcmp(line, "fullscreen"))
            set.fullscreen = atoi(v) != 0;
        else if (!strcmp(line, "widescreen"))
            set.widescreen = atoi(v) != 0;
        else if (!strcmp(line, "aspect")) {
            int i;

            for (i = 0; i < WS_COUNT; i++)
                if (!strcmp(v, ws_ids[i]))
                    set.aspect = i;
        } else if (!strcmp(line, "hud_anchor"))
            set.hud_edges = !strcmp(v, "edges");
        else if (!strcmp(line, "scale"))
            set.scale = atoi(v);
        else if (!strcmp(line, "disc"))
            snprintf(set.disc, sizeof(set.disc), "%s", v);
        else if (!strcmp(line, "hd"))
            set.hd = atoi(v) != 0;
        else if (!strcmp(line, "shared_mods"))
            snprintf(set.shared_mods, sizeof(set.shared_mods), "%s", v);
        else if (!strcmp(line, "hd_text") && (!strcmp(v, "a") || !strcmp(v, "b") || !strcmp(v, "c1") ||
                                              !strcmp(v, "c2") || !strcmp(v, "c3")))
            snprintf(set.hd_text, sizeof(set.hd_text), "%s", v);
        else if (!strcmp(line, "hd_tex"))
            set.hd_tex = atoi(v) != 0;
        else if (!strcmp(line, "upscaler") && (!strcmp(v, "off") || !strcmp(v, "fsr") || !strcmp(v, "dlss") ||
                                               !strcmp(v, "dlaa")))
            snprintf(set.upscaler, sizeof(set.upscaler), "%s", v);
        else if (!strcmp(line, "upscale_quality") && (!strcmp(v, "quality") || !strcmp(v, "balanced") ||
                                                      !strcmp(v, "performance") || !strcmp(v, "ultra")))
            snprintf(set.upscale_quality, sizeof(set.upscale_quality), "%s", v);
        else if (!strcmp(line, "msaa") && (!strcmp(v, "1") || !strcmp(v, "2") || !strcmp(v, "4") || !strcmp(v, "8")))
            set.msaa = atoi(v);
        else if (!strcmp(line, "hd_shadow")) {
            char *end;
            double d = strtod(v, &end);

            if (end != v && d >= 0.0 && d <= 2.0)
                set.hd_shadow = d;
        }
    }
    fclose(f);
    /* a launcher.ini from before aspect=: widescreen=1 was 16:9 */
    if (set.aspect < 0)
        set.aspect = set.widescreen ? WS_169 : WS_43;
}

/* Controller layout: the game's own setting (pc/src/pc_buttons.c), kept in
 * controller.txt in the data folder, which the Mod Options page also writes. */
static int pad_layout = -1;
static const char *const pad_ids[3] = { "ps", "xbox", "switch" };
static const char *const pad_names[3] = { "PlayStation", "Xbox", "Nintendo Switch" };

static void pad_path(char *out, size_t n)
{
    snprintf(out, n, "%s%ccontroller.txt", data_dir, LP_SEP);
}

static int pad_get(void)
{
    if (pad_layout < 0) {
        char path[LP_PATH + 32], line[32] = "";
        FILE *f;
        int i;

        pad_layout = 0;
        pad_path(path, sizeof(path));
        if ((f = fopen(path, "r")) != NULL) {
            if (fgets(line, sizeof(line), f))
                for (i = 0; i < 3; i++)
                    if (!strncmp(line, pad_ids[i], strlen(pad_ids[i])))
                        pad_layout = i;
            fclose(f);
        }
    }
    return pad_layout;
}

static void pad_save(void)
{
    char path[LP_PATH + 32];
    FILE *f;

    lp_mkdirs(data_dir);
    pad_path(path, sizeof(path));
    if ((f = fopen(path, "w")) != NULL) {
        fprintf(f, "%s\n", pad_ids[pad_get()]);
        fclose(f);
    }
}

static void save_settings(void)
{
    char tmp[LP_PATH + 8];
    FILE *f;

    lp_mkdirs(conf_dir);
    snprintf(tmp, sizeof(tmp), "%s.new", conf_file);
    if (!(f = fopen(tmp, "w")))
        return;
    fprintf(f, "renderer=%s\nfullscreen=%d\nwidescreen=%d\nscale=%d\ndisc=%s\n", set.gl ? "gl" : "software",
            set.fullscreen, set.aspect != WS_43, set.scale, set.disc);
    fprintf(f, "aspect=%s\nhud_anchor=%s\n", ws_ids[set.aspect], set.hud_edges ? "edges" : "safe");
    fprintf(f, "hd=%d\nhd_text=%s\nhd_shadow=%.2f\nhd_tex=%d\n", set.hd, set.hd_text, set.hd_shadow,
            set.hd_tex);
    fprintf(f, "upscaler=%s\nupscale_quality=%s\nmsaa=%d\n", set.upscaler, set.upscale_quality, set.msaa);
    if (set.shared_mods[0])
        fprintf(f, "shared_mods=%s\n", set.shared_mods);
    fclose(f);
    lp_replace(tmp, conf_file);
}

/* ---- drawing ---- */

static SDL_Window *win;
static SDL_Renderer *ren;
static SDL_Texture *atlas[2];   /* full size, half size */
static float ui, ox, oy;        /* virtual 1280x720 -> window pixels */

typedef struct Col { Uint8 r, g, b, a; } Col;
static const Col C_TEXT = { 232, 236, 245, 255 }, C_DIM = { 150, 160, 185, 255 }, C_FAINT = { 95, 105, 130, 255 };
static const Col C_ACCENT = { 92, 178, 255, 255 }, C_WARN = { 255, 190, 90, 255 }, C_BAD = { 255, 110, 110, 255 };
static const Col C_GOOD = { 120, 220, 150, 255 };

static void make_atlas(void)
{
    static Uint8 px[FONT_ATLAS_W * FONT_ATLAS_H * 4];
    static Uint8 half[(FONT_ATLAS_W / 2) * (FONT_ATLAS_H / 2) * 4];

    for (int i = 0; i < FONT_ATLAS_W * FONT_ATLAS_H; i++) {
        px[4 * i] = px[4 * i + 1] = px[4 * i + 2] = 255;
        px[4 * i + 3] = font_atlas[i];
    }
    for (int y = 0; y < FONT_ATLAS_H / 2; y++)
        for (int x = 0; x < FONT_ATLAS_W / 2; x++) {
            int s = font_atlas[(2 * y) * FONT_ATLAS_W + 2 * x] + font_atlas[(2 * y) * FONT_ATLAS_W + 2 * x + 1] +
                    font_atlas[(2 * y + 1) * FONT_ATLAS_W + 2 * x] + font_atlas[(2 * y + 1) * FONT_ATLAS_W + 2 * x + 1];
            Uint8 *o = half + 4 * (y * (FONT_ATLAS_W / 2) + x);

            o[0] = o[1] = o[2] = 255;
            o[3] = (Uint8)(s / 4);
        }
    atlas[0] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, FONT_ATLAS_W, FONT_ATLAS_H);
    atlas[1] = SDL_CreateTexture(ren, SDL_PIXELFORMAT_ABGR8888, SDL_TEXTUREACCESS_STATIC, FONT_ATLAS_W / 2,
                                 FONT_ATLAS_H / 2);
    for (int i = 0; i < 2; i++) {
        SDL_UpdateTexture(atlas[i], NULL, i ? half : px, (i ? FONT_ATLAS_W / 2 : FONT_ATLAS_W) * 4);
        SDL_SetTextureBlendMode(atlas[i], SDL_BLENDMODE_BLEND);
        SDL_SetTextureScaleMode(atlas[i], SDL_ScaleModeLinear);
    }
}

static int glyph_index(unsigned int cp)
{
    for (int i = 0; i < FONT_GLYPHS; i++)
        if (font_codepoints[i] == cp)
            return i;
    return '?' - 32;
}

static unsigned int next_cp(const char **s)
{
    const unsigned char *p = (const unsigned char *)*s;
    unsigned int c = *p++;

    if (c >= 0xC0 && c < 0xE0 && *p) {
        c = (c & 0x1F) << 6 | (*p++ & 0x3F);
    } else if (c >= 0xE0 && c < 0xF0 && p[0] && p[1]) {
        c = (c & 0x0F) << 12 | (p[0] & 0x3F) << 6 | (p[1] & 0x3F);
        p += 2;
    }
    *s = (const char *)p;
    return c;
}

/* Width of s at size (virtual pixels). */
static float text_w(const char *s, float size, int bold)
{
    float w = 0;

    while (*s)
        w += font_glyphs[bold][glyph_index(next_cp(&s))][5] / 64.0f;
    return w * size / FONT_SIZE;
}

enum { LEFT, CENTER, RIGHT };

/* Draws s with its top at y (virtual); returns the width. */
static float text(float x, float y, float size, int bold, Col c, int align, const char *s)
{
    float k = size / FONT_SIZE, w = text_w(s, size, bold);
    int lvl = size * ui < FONT_SIZE * 0.55f;
    SDL_Texture *t = atlas[lvl];
    float ls = lvl ? 0.5f : 1.0f;

    if (align == CENTER)
        x -= w / 2;
    else if (align == RIGHT)
        x -= w;
    SDL_SetTextureColorMod(t, c.r, c.g, c.b);
    SDL_SetTextureAlphaMod(t, c.a);
    while (*s) {
        const short *g = font_glyphs[bold][glyph_index(next_cp(&s))];
        SDL_Rect src = { (int)(g[0] * ls), (int)(g[1] * ls), (int)(g[2] * ls), (int)(g[3] * ls) };
        SDL_FRect dst = { ox + (x + g[4] * k) * ui, oy + (y - 2 * k) * ui, g[2] * k * ui, g[3] * k * ui };

        if (g[2] > 4)
            SDL_RenderCopyF(ren, t, &src, &dst);
        x += g[5] / 64.0f * k;
    }
    return w;
}

/* Word-wrapped text in a column of width w; returns the height used. */
static float text_wrap(float x, float y, float w, float size, Col c, const char *s)
{
    char line[512];
    float y0 = y, lh = size * 1.35f;

    while (*s) {
        int n = 0, last_space = -1;

        while (s[n] && s[n] != '\n' && n < (int)sizeof(line) - 1) {
            line[n] = s[n];
            line[n + 1] = 0;
            if (s[n] == ' ')
                last_space = n;
            if (text_w(line, size, 0) > w && last_space > 0) {
                n = last_space;
                break;
            }
            n++;
        }
        line[n] = 0;
        text(x, y, size, 0, c, LEFT, line);
        y += lh;
        s += n;
        if (*s == ' ' || *s == '\n')
            s++;
    }
    return y - y0;
}

static void fill(float x, float y, float w, float h, Col c)
{
    SDL_FRect r = { ox + x * ui, oy + y * ui, w * ui, h * ui };

    SDL_SetRenderDrawColor(ren, c.r, c.g, c.b, c.a);
    SDL_RenderFillRectF(ren, &r);
}

static void tri(float x, float y, float s, int right, Col c)
{
    SDL_Vertex v[3];
    SDL_Color col = { c.r, c.g, c.b, c.a };
    float d = right ? 1 : -1;

    v[0].position.x = ox + (x - d * s * 0.5f) * ui;
    v[0].position.y = oy + (y - s * 0.6f) * ui;
    v[1].position.x = ox + (x - d * s * 0.5f) * ui;
    v[1].position.y = oy + (y + s * 0.6f) * ui;
    v[2].position.x = ox + (x + d * s * 0.5f) * ui;
    v[2].position.y = oy + y * ui;
    for (int i = 0; i < 3; i++) {
        v[i].color = col;
        v[i].tex_coord.x = v[i].tex_coord.y = 0;
    }
    SDL_RenderGeometry(ren, NULL, v, 3, NULL, 0);
}

static void disc_shape(float cx, float cy, float r, Col c)
{
    /* a filled circle (button glyphs) */
    SDL_Vertex v[3 * 24];
    SDL_Color col = { c.r, c.g, c.b, c.a };

    for (int i = 0; i < 24; i++) {
        float a0 = (float)i / 24 * 6.2831853f, a1 = (float)(i + 1) / 24 * 6.2831853f;

        v[3 * i].position.x = ox + cx * ui;
        v[3 * i].position.y = oy + cy * ui;
        v[3 * i + 1].position.x = ox + (cx + cosf(a0) * r) * ui;
        v[3 * i + 1].position.y = oy + (cy + sinf(a0) * r) * ui;
        v[3 * i + 2].position.x = ox + (cx + cosf(a1) * r) * ui;
        v[3 * i + 2].position.y = oy + (cy + sinf(a1) * r) * ui;
        for (int k = 0; k < 3; k++) {
            v[3 * i + k].color = col;
            v[3 * i + k].tex_coord.x = v[3 * i + k].tex_coord.y = 0;
        }
    }
    SDL_RenderGeometry(ren, NULL, v, 72, NULL, 0);
}

static void background(void)
{
    int w, h;

    SDL_GetRendererOutputSize(ren, &w, &h);
    for (int i = 0; i < 32; i++) {
        float t = i / 31.0f;
        SDL_Rect r = { 0, h * i / 32, w, h / 32 + 2 };

        SDL_SetRenderDrawColor(ren, (Uint8)(10 + 10 * t), (Uint8)(14 + 14 * t), (Uint8)(28 + 30 * t), 255);
        SDL_RenderFillRect(ren, &r);
    }
    ui = (float)w / VW < (float)h / VH ? (float)w / VW : (float)h / VH;
    ox = (w - VW * ui) / 2;
    oy = (h - VH * ui) / 2;
}

/* ---- input ---- */

enum { A_NONE, A_UP, A_DOWN, A_LEFT, A_RIGHT, A_OK, A_BACK, A_START, A_QUIT };
static int using_pad;           /* last input came from a gamepad: show its buttons */

typedef struct Hit { SDL_FRect r; int row; } Hit;
static Hit hits[64];
static int nhits;
static int mouse_row = -1, mouse_side;  /* side: -1 left part of a value row, +1 right */

static void hit(float x, float y, float w, float h, int row)
{
    if (nhits < 64) {
        hits[nhits].r.x = ox + x * ui;
        hits[nhits].r.y = oy + y * ui;
        hits[nhits].r.w = w * ui;
        hits[nhits].r.h = h * ui;
        hits[nhits++].row = row;
    }
}

static int hit_at(int mx, int my, int *side)
{
    for (int i = 0; i < nhits; i++) {
        SDL_FRect *r = &hits[i].r;

        if (mx >= r->x && mx < r->x + r->w && my >= r->y && my < r->y + r->h) {
            *side = mx < r->x + r->w * 0.62f ? 0 : (mx < r->x + r->w * 0.81f ? -1 : 1);
            return hits[i].row;
        }
    }
    return -1;
}

static SDL_GameController *pads[8];
static int held_dir;            /* A_UP.. held on a pad (d-pad or stick) */
static Uint32 held_next;

static void open_pad(int index)
{
    for (int i = 0; i < 8; i++)
        if (!pads[i]) {
            pads[i] = SDL_GameControllerOpen(index);
            return;
        }
}

static int stick_dir(void)
{
    for (int i = 0; i < 8; i++) {
        int x, y;

        if (!pads[i])
            continue;
        x = SDL_GameControllerGetAxis(pads[i], SDL_CONTROLLER_AXIS_LEFTX);
        y = SDL_GameControllerGetAxis(pads[i], SDL_CONTROLLER_AXIS_LEFTY);
        if (abs(y) > 20000 && abs(y) > abs(x))
            return y < 0 ? A_UP : A_DOWN;
        if (abs(x) > 20000)
            return x < 0 ? A_LEFT : A_RIGHT;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_UP))
            return A_UP;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_DOWN))
            return A_DOWN;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_LEFT))
            return A_LEFT;
        if (SDL_GameControllerGetButton(pads[i], SDL_CONTROLLER_BUTTON_DPAD_RIGHT))
            return A_RIGHT;
    }
    return A_NONE;
}

static void toggle_fullscreen(void);

/* Next action, or A_NONE after waiting up to timeout ms. Mouse clicks come
 * back as A_OK / A_LEFT / A_RIGHT with mouse_row set. */
static int script_action(void);

static int poll_action(int timeout)
{
    SDL_Event e;
    Uint32 now;
    int d = script_action();

    if (d >= 0) {
        SDL_Delay(d == A_NONE ? 300 : 30);
        while (SDL_PollEvent(&e))
            ;
        return d;
    }

    if (held_dir != A_NONE && timeout > 30)
        timeout = 30;           /* a held direction repeats without new events */
    if (SDL_WaitEventTimeout(&e, timeout)) {
        do {
            switch (e.type) {
            case SDL_QUIT:
                return A_QUIT;
            case SDL_CONTROLLERDEVICEADDED:
                open_pad(e.cdevice.which);
                break;
            case SDL_CONTROLLERDEVICEREMOVED:
                for (int i = 0; i < 8; i++)
                    if (pads[i] && SDL_JoystickInstanceID(SDL_GameControllerGetJoystick(pads[i])) == e.cdevice.which) {
                        SDL_GameControllerClose(pads[i]);
                        pads[i] = NULL;
                    }
                break;
            case SDL_CONTROLLERBUTTONDOWN:
                using_pad = 1;
                switch (e.cbutton.button) {
                case SDL_CONTROLLER_BUTTON_A: return A_OK;
                case SDL_CONTROLLER_BUTTON_B: return A_BACK;
                case SDL_CONTROLLER_BUTTON_START: return A_START;
                case SDL_CONTROLLER_BUTTON_DPAD_UP: held_dir = A_UP; held_next = SDL_GetTicks() + 400; return A_UP;
                case SDL_CONTROLLER_BUTTON_DPAD_DOWN: held_dir = A_DOWN; held_next = SDL_GetTicks() + 400; return A_DOWN;
                case SDL_CONTROLLER_BUTTON_DPAD_LEFT: held_dir = A_LEFT; held_next = SDL_GetTicks() + 400; return A_LEFT;
                case SDL_CONTROLLER_BUTTON_DPAD_RIGHT: held_dir = A_RIGHT; held_next = SDL_GetTicks() + 400; return A_RIGHT;
                case SDL_CONTROLLER_BUTTON_LEFTSHOULDER: return A_LEFT;
                case SDL_CONTROLLER_BUTTON_RIGHTSHOULDER: return A_RIGHT;
                }
                break;
            case SDL_CONTROLLERAXISMOTION:
                if (e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTX || e.caxis.axis == SDL_CONTROLLER_AXIS_LEFTY) {
                    d = stick_dir();
                    if (d != held_dir) {
                        held_dir = d;
                        held_next = SDL_GetTicks() + 400;
                        if (d != A_NONE) {
                            using_pad = 1;
                            return d;
                        }
                    }
                }
                break;
            case SDL_KEYDOWN:
                using_pad = 0;
                switch (e.key.keysym.sym) {
                case SDLK_UP: case SDLK_w: return A_UP;
                case SDLK_DOWN: case SDLK_s: return A_DOWN;
                case SDLK_LEFT: case SDLK_a: return A_LEFT;
                case SDLK_RIGHT: case SDLK_d: return A_RIGHT;
                case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_SPACE:
                    if (e.key.keysym.sym == SDLK_RETURN && (e.key.keysym.mod & KMOD_ALT)) {
                        toggle_fullscreen();
                        return A_NONE;
                    }
                    return A_OK;
                case SDLK_ESCAPE: case SDLK_BACKSPACE: return A_BACK;
                case SDLK_F11: toggle_fullscreen(); return A_NONE;
                }
                break;
            case SDL_MOUSEMOTION: {
                int side, r = hit_at(e.motion.x, e.motion.y, &side);

                using_pad = 0;
                if (r >= 0) {
                    mouse_row = r;
                    return A_NONE;
                }
                break;
            }
            case SDL_MOUSEBUTTONDOWN:
                if (e.button.button == SDL_BUTTON_LEFT) {
                    int r = hit_at(e.button.x, e.button.y, &mouse_side);

                    using_pad = 0;
                    if (r >= 0) {
                        mouse_row = r;
                        return mouse_side < 0 ? A_LEFT : mouse_side > 0 ? A_RIGHT : A_OK;
                    }
                } else if (e.button.button == SDL_BUTTON_RIGHT) {
                    return A_BACK;
                }
                break;
            case SDL_MOUSEWHEEL:
                using_pad = 0;
                return e.wheel.y > 0 ? A_UP : A_DOWN;
            case SDL_WINDOWEVENT:
                return A_NONE;          /* redraw */
            }
        } while (SDL_PollEvent(&e));
    }
    now = SDL_GetTicks();
    if (held_dir != A_NONE) {
        if (stick_dir() != held_dir) {
            held_dir = A_NONE;
        } else if ((Sint32)(now - held_next) >= 0) {
            held_next = now + 110;
            return held_dir;
        }
    }
    return A_NONE;
}

static void toggle_fullscreen(void)
{
    set.fullscreen = !set.fullscreen;
    SDL_SetWindowFullscreen(win, set.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0);
}

/* Footer with the buttons that do something here. */
static void footer(const char *ok, const char *back, const char *start)
{
    float x = VW - 60;
    struct { const char *pad, *key, *label; Col c; } b[3] = {
        { "A", "Enter", ok, C_GOOD }, { "B", "Esc", back, C_BAD }, { "\xe2\x89\xa1", "", start, C_ACCENT } };

    fill(0, VH - 64, VW, 1, (Col){ 60, 70, 100, 255 });
    for (int i = 2; i >= 0; i--) {
        const char *k;
        float w;

        if (!b[i].label)
            continue;
        if (i == 2 && !using_pad)
            continue;           /* Start has no key of its own */
        x -= text_w(b[i].label, 22, 0);
        text(x, VH - 46, 22, 0, C_DIM, LEFT, b[i].label);
        x -= 12;
        k = using_pad ? (i == 2 ? "Start" : b[i].pad) : b[i].key;
        if (using_pad && i < 2) {
            disc_shape(x - 15, VH - 32, 15, b[i].c);
            text(x - 15, VH - 46, 21, 1, (Col){ 15, 20, 35, 255 }, CENTER, k);
            x -= 30;
        } else {
            w = text_w(k, 19, 1) + 18;
            fill(x - w, VH - 47, w, 30, (Col){ 60, 70, 100, 255 });
            text(x - w / 2, VH - 44, 19, 1, C_TEXT, CENTER, k);
            x -= w;
        }
        x -= 34;
    }
}

static void header(const char *sub)
{
    text(72, 44, 54, 1, C_TEXT, LEFT, "XENOSAGA");
    text(72 + text_w("XENOSAGA", 54, 1) + 18, 64, 28, 0, C_ACCENT, LEFT, "EPISODE I");
    text(74, 108, 21, 0, C_DIM, LEFT, sub);
}

/* Testing: XENO_LAUNCHER_SHOT_DIR=<dir> saves every shown frame as
 * <dir>/launcher-NNNN.bmp; XENO_LAUNCHER_SCRIPT="down,down,ok,..." feeds
 * actions (up down left right ok back start wait) one per frame. */
static int shot_n;

static void present(void)
{
    const char *dir = getenv("XENO_LAUNCHER_SHOT_DIR");

    if (dir && *dir) {
        int w, h;
        SDL_Surface *s;

        SDL_GetRendererOutputSize(ren, &w, &h);
        s = SDL_CreateRGBSurfaceWithFormat(0, w, h, 32, SDL_PIXELFORMAT_ARGB8888);
        if (s && SDL_RenderReadPixels(ren, NULL, SDL_PIXELFORMAT_ARGB8888, s->pixels, s->pitch) == 0) {
            char p[LP_PATH];

            snprintf(p, sizeof(p), "%s/launcher-%04d.bmp", dir, shot_n++);
            SDL_SaveBMP(s, p);
        }
        SDL_FreeSurface(s);
    }
    SDL_RenderPresent(ren);
}

static int script_action(void)
{
    static const char *pos;
    static const struct { const char *name; int act; } names[] = {
        { "up", A_UP }, { "down", A_DOWN }, { "left", A_LEFT }, { "right", A_RIGHT }, { "ok", A_OK },
        { "back", A_BACK }, { "start", A_START }, { "wait", A_NONE }, { "quit", A_QUIT } };
    char word[16];
    int n = 0;

    if (!pos)
        pos = getenv("XENO_LAUNCHER_SCRIPT");
    if (!pos || !*pos)
        return -1;
    while (*pos && *pos != ',' && n < 15)
        word[n++] = *pos++;
    word[n] = 0;
    if (*pos == ',')
        pos++;
    for (size_t i = 0; i < sizeof(names) / sizeof(names[0]); i++)
        if (!strcmp(word, names[i].name))
            return names[i].act;
    return A_NONE;
}

/* ---- the disc ---- */

static int disc_ok(const char *path, char *err, size_t errsize)
{
    Disc d;

    if (!path[0]) {
        snprintf(err, errsize, "No disc image chosen yet.");
        return 0;
    }
    if (disc_open(&d, path, err, errsize) != 0)
        return 0;
    disc_close(&d);
    return 1;
}

static const char *base_name(const char *p)
{
    const char *b = p;

    for (; *p; p++)
        if (*p == '/' || *p == '\\')
            b = p + 1;
    return b;
}

static int has_iso_ext(const char *name)
{
    size_t n = strlen(name);

    return n > 4 && (name[n - 4] == '.') && tolower((unsigned char)name[n - 3]) == 'i' &&
           tolower((unsigned char)name[n - 2]) == 's' && tolower((unsigned char)name[n - 1]) == 'o';
}

static char cands[8][LP_PATH];
static int ncands;

static void scan_dir(const char *dir, int depth)
{
    LpDirEnt *e;
    int n = lp_list_dir(dir, &e);
    char path[LP_PATH], err[128];

    for (int i = 0; i < n && ncands < 8; i++) {
        snprintf(path, sizeof(path), "%s%c%s", dir, LP_SEP, e[i].name);
        if (e[i].is_dir && depth > 0)
            scan_dir(path, depth - 1);
        else if (!e[i].is_dir && has_iso_ext(e[i].name) && lp_filesize(path) > (1LL << 30)) {
            int dup = 0;

            for (int k = 0; k < ncands; k++)
                dup |= strcmp(cands[k], path) == 0;
            if (!dup && disc_ok(path, err, sizeof(err)))
                snprintf(cands[ncands++], LP_PATH, "%s", path);
        }
    }
    free(e);
}

static void scan_discs(void)
{
    char d[LP_PATH];
    const char *app = getenv("APPIMAGE");
    static const char *const sub[] = { "Games", "Downloads", "Desktop", "Documents", "ROMs", "roms", "Emulation" };

    ncands = 0;
    if (app && *app) {
        snprintf(d, sizeof(d), "%s", app);
        if (strrchr(d, '/'))
            *strrchr(d, '/') = 0;
        scan_dir(d, 1);
    }
    scan_dir(exe_dir, 1);
    scan_dir(lp_home(), 0);
    for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        snprintf(d, sizeof(d), "%s%c%s", lp_home(), LP_SEP, sub[i]);
        scan_dir(d, 2);
    }
}

/* The file browser; returns 1 with path set when an .iso was picked. */
static int browse(char *path, size_t size)
{
    char dir[LP_PATH], err[160] = "";
    LpDirEnt *ents = NULL;
    int n = 0, sel = 0, top = 0, places = 0;

    if (set.disc[0]) {
        snprintf(dir, sizeof(dir), "%s", set.disc);
        if (strrchr(dir, LP_SEP))
            *strrchr(dir, LP_SEP) = 0;
    } else {
        snprintf(dir, sizeof(dir), "%s", lp_home());
    }
reload:
    free(ents);
    ents = NULL;
    if (places) {
        n = lp_roots(&ents);
    } else {
        LpDirEnt *all;
        int m = lp_list_dir(dir, &all), k = 0;

        if (m < 0) {
            places = 1;
            goto reload;
        }
        ents = calloc((size_t)m + 2, sizeof(LpDirEnt));
        snprintf(ents[k].name, sizeof(ents[k].name), "..");
        ents[k++].is_dir = 2;
        for (int i = 0; i < m; i++)
            if (all[i].is_dir || has_iso_ext(all[i].name))
                ents[k++] = all[i];
        free(all);
        n = k;
    }
    sel = top = 0;
    mouse_row = -1;
    for (;;) {
        const int rows = 9;
        int act;

        background();
        nhits = 0;
        header("Choose your disc image");
        text(72, 160, 22, 0, C_DIM, LEFT, places ? "Places" : dir);
        if (sel < top)
            top = sel;
        if (sel >= top + rows)
            top = sel - rows + 1;
        for (int i = top; i < n && i < top + rows; i++) {
            float y = 200 + (i - top) * 48;
            char label[300];

            if (i == sel)
                fill(64, y - 4, 820, 46, (Col){ 40, 70, 120, 200 });
            if (ents[i].is_dir == 2)
                snprintf(label, sizeof(label), "\xe2\x86\x90 Up one folder");
            else
                snprintf(label, sizeof(label), "%s%s", ents[i].name, ents[i].is_dir ? "/" : "");
            text(84, y + 4, 25, i == sel, ents[i].is_dir ? C_TEXT : C_ACCENT, LEFT, label);
            hit(64, y - 4, 820, 46, i);
        }
        if (n == 0)
            text(84, 204, 24, 0, C_FAINT, LEFT, "(nothing here)");
        text_wrap(920, 200, 300, 20, C_DIM,
                  "Pick the .iso of your own Xenosaga Episode I (USA) disc. Folders and .iso files are shown.");
        if (!places) {
            fill(920, 330, 300, 46, sel == n ? (Col){ 40, 70, 120, 200 } : (Col){ 30, 38, 60, 255 });
            text(1070, 340, 22, 0, C_TEXT, CENTER, "Places\xe2\x80\xa6");
            hit(920, 330, 300, 46, n);
        }
        if (err[0])
            text_wrap(920, 400, 300, 20, C_BAD, err);
        footer("Open", "Back", NULL);
        present();
        act = poll_action(500);
        if (mouse_row >= 0 && mouse_row <= n)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel > 0 ? sel - 1 : sel; break;
        case A_DOWN: sel = sel < n - 1 + !places ? sel + 1 : sel; break;
        case A_LEFT: sel = sel - rows > 0 ? sel - rows : 0; break;
        case A_RIGHT: sel = sel + rows < n ? sel + rows : (n ? n - 1 : 0); break;
        case A_QUIT: free(ents); return -1;
        case A_BACK:
            if (places) {
                free(ents);
                return 0;
            }
            if (strlen(dir) > 1 && strrchr(dir, LP_SEP)) {
                char *s = strrchr(dir, LP_SEP);

                if (s == dir)
                    s[1] = 0;
                else
                    *s = 0;
#ifdef _WIN32
                if (strlen(dir) == 2 && dir[1] == ':')
                    strcat(dir, "\\");
#endif
            } else {
                places = 1;
            }
            goto reload;
        case A_OK:
            if (!places && sel == n) {
                places = 1;
                goto reload;
            }
            if (sel >= n)
                break;
            if (places) {
                snprintf(dir, sizeof(dir), "%s", ents[sel].name);
                places = 0;
                goto reload;
            }
            if (ents[sel].is_dir == 2) {
                act = A_BACK;
                if (strrchr(dir, LP_SEP) && strlen(dir) > 1) {
                    char *s = strrchr(dir, LP_SEP);

                    if (s == dir)
                        s[1] = 0;
                    else
                        *s = 0;
#ifdef _WIN32
                    if (strlen(dir) == 2 && dir[1] == ':')
                        strcat(dir, "\\");
#endif
                } else {
                    places = 1;
                }
                goto reload;
            }
            {
                char p[LP_PATH];
                size_t dl = strlen(dir);

                snprintf(p, sizeof(p), "%s%s%s", dir, (dl && dir[dl - 1] == LP_SEP) ? "" : (char[]){ LP_SEP, 0 },
                         ents[sel].name);
                if (ents[sel].is_dir) {
                    snprintf(dir, sizeof(dir), "%s", p);
                    goto reload;
                }
                if (disc_ok(p, err, sizeof(err))) {
                    snprintf(path, size, "%s", p);
                    free(ents);
                    return 1;
                }
            }
            break;
        }
    }
}

/* The disc screen: found images, Browse, Quit. Returns 1 when set.disc is good. */
static int choose_disc(const char *why)
{
    int sel = 0;
    char err[800];

    snprintf(err, sizeof(err), "%s", why ? why : "");
    background();
    header("Looking for your disc image\xe2\x80\xa6");
    present();
    scan_discs();
    for (;;) {
        int n = ncands + 2, act;

        background();
        nhits = 0;
        header("Choose your disc image");
        text_wrap(72, 160, 780, 22, C_DIM,
                  "The game runs from an image (.iso) of your own Xenosaga Episode I disc (USA). "
                  "It is remembered for next time.");
        for (int i = 0; i < n; i++) {
            float y = 240 + i * 56;
            const char *label = i < ncands ? base_name(cands[i]) : i == ncands ? "Browse for the .iso\xe2\x80\xa6" : "Quit";

            if (i == sel)
                fill(64, y - 6, 820, 52, (Col){ 40, 70, 120, 200 });
            text(84, y + 2, 26, i == sel, i < ncands ? C_ACCENT : C_TEXT, LEFT, label);
            hit(64, y - 6, 820, 52, i);
        }
        if (sel < ncands)
            text_wrap(920, 240, 300, 19, C_DIM, cands[sel]);
        if (!ncands)
            text_wrap(920, 240, 300, 20, C_DIM, "No disc image found in your home, Games, Downloads or Desktop folders.");
        if (err[0])
            text_wrap(72, 600, 1100, 21, C_BAD, err);
        footer("Select", "Quit", NULL);
        present();
        act = poll_action(1000);
        if (mouse_row >= 0 && mouse_row < n)
            sel = mouse_row;
        mouse_row = -1;
        switch (act) {
        case A_UP: sel = sel ? sel - 1 : n - 1; break;
        case A_DOWN: sel = (sel + 1) % n; break;
        case A_QUIT: case A_BACK: return 0;
        case A_OK:
            if (sel < ncands) {
                snprintf(set.disc, sizeof(set.disc), "%s", cands[sel]);
                return 1;
            }
            if (sel == ncands) {
                char p[LP_PATH];
                int r = browse(p, sizeof(p));

                if (r < 0)
                    return 0;
                if (r == 1) {
                    snprintf(set.disc, sizeof(set.disc), "%s", p);
                    return 1;
                }
                break;
            }
            return 0;
        }
    }
}

/* ---- setup ---- */

static Conv *conv;
static int setup_state;         /* 0 nothing to do, 1 converting, 2 done this run, 3 failed */
static char setup_msg[800];
static int setup_blocked;       /* a step did not start: no room, or a folder that cannot be written */
static HdPrep *hdprep;          /* the HD text and texture steps (after the conversion) */
static int hd_gpu = -1;         /* xrender gpu-check: -1 not run, 0 failed, 1 fine */
static char hd_gpu_msg[300];
static char hd_root[LP_PATH], hd_log[LP_PATH];
static int headless;            /* --prepare: no window */
static int hd_available(void);
static Uint32 setup_start;

static int read_source(const char *dir, char *out, size_t size)
{
    char p[LP_PATH];
    FILE *f;
    size_t n;

    snprintf(p, sizeof(p), "%s%c.source", dir, LP_SEP);
    if (!(f = fopen(p, "r")))
        return 0;
    n = fread(out, 1, size - 1, f);
    fclose(f);
    out[n] = 0;
    while (n && (out[n - 1] == '\n' || out[n - 1] == '\r'))
        out[--n] = 0;
    return 1;
}

/* ---- shared conversions (shared_mods=) ---- */

static char shared_orig[LP_PATH];   /* <shared_mods>/Original when complete, else empty */

/* Resolves shared_mods against the launcher's folder and checks, without
 * writing anything there, that <it>/Original has every file the conversion
 * would make. Sets shared_orig; returns 1 when it can be used. */
static int shared_check(const DiscFile *files, int n)
{
    char root[LP_PATH], p[LP_PATH + 128];
    const char *s = set.shared_mods;

    shared_orig[0] = 0;
    if (!s[0] || n <= 0)
        return 0;
#ifdef _WIN32
    if (!(s[0] && s[1] == ':') && s[0] != '\\' && s[0] != '/')
#else
    if (s[0] != '/')
#endif
        snprintf(root, sizeof(root), "%s%c%s", exe_dir, LP_SEP, s);
    else
        snprintf(root, sizeof(root), "%s", s);
    for (int i = 0; i < n; i++) {
        int movie = files[i].kind == MEDIA_MOVIE || files[i].kind == MEDIA_MOVIE_IPU;

        snprintf(p, sizeof(p), "%s%cOriginal%c%s%c%s.%s", root, LP_SEP, LP_SEP, movie ? "movies" : "music", LP_SEP,
                 files[i].name, movie ? "mp4" : "ogg");
        if (!lp_isfile(p))
            return 0;
    }
    snprintf(shared_orig, sizeof(shared_orig), "%s%cOriginal", root, LP_SEP);
    return 1;
}

/* The HD package's checks and steps: whether this PC can run the HD renderer, then the HD
 * text and texture builds still missing (hdprep.c). Only with the HD window on. */
static void plan_hd(void)
{
    char xr[LP_PATH + 16];

    hdprep_free(hdprep);
    hdprep = NULL;
    if (!hd_available() || set.hd != 1)
        return;
    snprintf(xr, sizeof(xr), "%s\\xrender.exe", exe_dir);
    if (hd_gpu < 0)
        hd_gpu = hd_gpu_check(xr, hd_gpu_msg, sizeof(hd_gpu_msg));
    if (!hd_gpu)
        return;
    hdprep = hdprep_plan(xr, set.disc, hd_root, set.hd_tex, hd_log);
    if (hdprep_missing(hdprep) && setup_state != 1) {
        setup_state = 1;
        setup_start = SDL_GetTicks();
    }
}

/* Copies the loose files when needed and plans the conversion. Returns 0 on success. */
static int prepare(char *err, size_t errsize)
{
    Disc d;
    char src[LP_PATH] = "";
    DiscFile *files;
    int n;

    conv_free(conv);
    conv = NULL;
    hdprep_free(hdprep);
    hdprep = NULL;
    setup_state = 0;
    setup_msg[0] = 0;
    setup_blocked = 0;
    if (disc_open(&d, set.disc, err, errsize) != 0)
        return -1;
    if (disc_verify(&d, err, errsize) != 0) {     /* a bad rip or a modified image: say so before any work */
        disc_close(&d);
        return -1;
    }
    if (!read_source(extract_dir, src, sizeof(src)) || strcmp(src, set.disc) != 0) {
        char p[LP_PATH];
        FILE *f;

        if (!space_check(data_dir, 0, "copy the game files from the disc", err, errsize)) {
            disc_close(&d);
            return -1;
        }
        if (headless) {
            printf("extract Reading the game files from the disc\n");
            fflush(stdout);
        } else {
            background();
            header("Reading the game files from the disc\xe2\x80\xa6");
            present();
        }
        if (disc_extract_loose(&d, extract_dir, err, errsize) != 0) {
            disc_close(&d);
            return -1;
        }
        snprintf(p, sizeof(p), "%s%c.source", extract_dir, LP_SEP);
        if ((f = fopen(p, "w"))) {
            fprintf(f, "%s\n", set.disc);
            fclose(f);
        }
    }
    n = disc_media(&d, &files);
    disc_close(&d);
    if (n <= 0) {
        snprintf(err, errsize, "No movies or music found on the disc image.");
        return -1;
    }
    if (shared_check(files, n)) {      /* another install's conversions, read-only */
        free(files);
        plan_hd();
        return 0;
    }
    conv = conv_plan(set.disc, files, n, mods_dir, ffmpeg_cmd, log_path);
    free(files);
    if (!conv) {
        snprintf(err, errsize, "Out of memory.");
        return -1;
    }
    if (conv_missing(conv) > 0) {
        if (!conv_ffmpeg_works(ffmpeg_cmd)) {
            setup_state = 3;
            snprintf(setup_msg, sizeof(setup_msg),
                     "ffmpeg was not found, so the movies and music could not be converted. "
                     "The game still plays them from the disc.");
            return 0;
        }
        {   /* the conversion's folder can be written and its drive has room */
            char dir[LP_PATH + 16];
            size_t k;

            snprintf(dir, sizeof(dir), "%s%cOriginal", mods_dir, LP_SEP);
            if (!space_check(dir, conv_need(conv), "convert the movies and music", setup_msg, sizeof(setup_msg))) {
                k = strlen(setup_msg);
                snprintf(setup_msg + k, sizeof(setup_msg) - k, " Until then the game plays them from the disc.");
                setup_state = 3;
                setup_blocked = 1;
                return 0;
            }
        }
        setup_state = 1;
        setup_start = SDL_GetTicks();
        conv_start(conv, lp_cpus() >= 8 ? 4 : lp_cpus() >= 4 ? 3 : 2);
    }
    plan_hd();
    return 0;
}

/* Moves the first-run steps along: the HD steps start when the conversion is done; setup
 * ends when both are. Called from the options loop and from --prepare. */
static void setup_poll(void)
{
    if (setup_state != 1)
        return;
    if (conv) {
        ConvStatus s;

        conv_status(conv, &s);
        if (!s.finished && conv_missing(conv) > 0)
            return;
        if (s.failed)
            snprintf(setup_msg, sizeof(setup_msg), "%d failed", s.failed);
    }
    if (hdprep_missing(hdprep)) {
        HdPrepStatus h;

        hdprep_status(hdprep, &h);
        if (!h.started) {
            hdprep_start(hdprep);
            return;
        }
        if (!h.finished)
            return;
    }
    setup_state = 2;
}

static void mods_readme(void)
{
    char p[LP_PATH];
    FILE *f;
    static const char *const sub[] = { "Original", "Replacements", "Replacements/movies", "Replacements/music",
                                       "Replacements/textures" };

    for (size_t i = 0; i < sizeof(sub) / sizeof(sub[0]); i++) {
        char s[64];

        snprintf(s, sizeof(s), "%s", sub[i]);
        for (char *c = s; *c; c++)
            if (*c == '/')
                *c = LP_SEP;
        snprintf(p, sizeof(p), "%s%c%s", mods_dir, LP_SEP, s);
        lp_mkdirs(p);
    }
    snprintf(p, sizeof(p), "%s%cREADME.txt", mods_dir, LP_SEP);
    if (lp_isfile(p) || !(f = fopen(p, "w")))
        return;
    fputs("Xenosaga Episode I (PC port): mods folder\n"
          "\n"
          "Original/      Made by the launcher the first time it runs: the disc's movies\n"
          "               (movies/<NAME>.mp4) and streamed music and voices\n"
          "               (music/<name>.ogg). The game plays these. Edit or upscale\n"
          "               copies, but put your versions in Replacements/.\n"
          "Replacements/  Your files. The game looks here first, then in Original/,\n"
          "               then on the disc.\n"
          "  movies/      <NAME>.mp4 (or .mkv .webm .mov .m4v .avi), named like the\n"
          "               file in Original/movies (e.g. 10OP.mp4).\n"
          "  music/       <name>.flac (or .ogg .wav .opus .mp3 .m4a): streams named like\n"
          "               Original/music (e.g. s191000.flac), sequenced music by its\n"
          "               SMD name (BATTLE1.flac; the game's log names each one).\n"
          "               <name>.loop next to it may hold loop points in seconds.\n"
          "  textures/    An HD texture pack for SLUS-20469 (PCSX2 format: the pack's\n"
          "               \"replacements\" folder contents; subfolders are fine).\n"
          "\n"
          "Delete a file in Original/ and the launcher converts it again next time.\n", f);
    fclose(f);
}

/* ---- options ---- */

enum { R_RENDERER, R_DISPLAY, R_WIDE, R_HUD, R_SCALE, R_PAD, R_HD, R_DISC, R_LAUNCH, R_QUIT, R_COUNT };

/* The HD renderer ships next to the launcher in the HD package only. */
static int hd_available(void)
{
#ifdef _WIN32
    char p[LP_PATH + 16];

    snprintf(p, sizeof(p), "%s\\xrender.exe", exe_dir);
    return lp_isfile(p);
#else
    return 0;
#endif
}

static const char *scale_tag(int k)
{
    static const char *const t[] = { "", "native", "720p", "1080p", "1440p", "3K", "4K" };

    return k >= 1 && k <= 6 ? t[k] : "";
}

static int launch_ready(void) { return setup_state != 1; }

static void draw_setup_panel(float x, float y, float w)
{
    ConvStatus s;
    char line[200];
    float bar;

    HdPrepStatus h;

    hdprep_status(hdprep, &h);
    if ((!conv && !hdprep) || setup_state == 0)
        return;
    if (setup_state == 3) {
        text(x, y, 24, 1, C_WARN, LEFT, "Setup incomplete");
        text_wrap(x, y + 36, w, 19, C_DIM, setup_msg);
        return;
    }
    if (setup_state == 1 && (h.started || !conv)) {
        /* the HD steps: text styles, then the texture pack */
        text(x, y, 24, 1, C_TEXT, LEFT, "Building HD text and textures");
        fill(x, y + 40, w, 14, (Col){ 30, 38, 60, 255 });
        fill(x, y + 40, w * (float)h.fraction, 14, C_ACCENT);
        text_wrap(x, y + 66, w, 19, C_DIM, h.what[0] ? h.what : "Starting\xe2\x80\xa6");
        if (h.fraction > 0.03 && h.seconds > 5) {
            int left = (int)(h.seconds / h.fraction - h.seconds);

            snprintf(line, sizeof(line), "%d%%  \xc2\xb7  about %d:%02d left", (int)(h.fraction * 100), left / 60,
                     left % 60);
        } else {
            snprintf(line, sizeof(line), "%d%%", (int)(h.fraction * 100));
        }
        text(x, y + 120, 19, 0, C_DIM, LEFT, line);
        text_wrap(x, y + 152, w, 18, C_FAINT,
                  "Made once, from your disc, on this PC: the HD text styles and the HD texture pack. "
                  "Launch unlocks when it is done.");
        return;
    }
    if (!conv) {
        if (h.failed) {
            text(x, y, 24, 1, C_WARN, LEFT, "HD setup incomplete");
            text_wrap(x, y + 36, w, 18, C_DIM, h.error[0] ? h.error : "The HD steps did not finish.");
        }
        return;
    }
    conv_status(conv, &s);
    text(x, y, 24, 1, setup_state == 1 ? C_TEXT : C_GOOD, LEFT,
         setup_state == 1 ? "First-time setup" : "Setup complete \xe2\x9c\x93");
    bar = (float)s.fraction;
    fill(x, y + 40, w, 14, (Col){ 30, 38, 60, 255 });
    fill(x, y + 40, w * bar, 14, setup_state == 1 ? C_ACCENT : C_GOOD);
    snprintf(line, sizeof(line), "Movies %d / %d", s.movies_done, s.movies_total);
    text(x, y + 66, 19, 0, C_DIM, LEFT, line);
    snprintf(line, sizeof(line), "Music %d / %d", s.music_done, s.music_total);
    text(x + w, y + 66, 19, 0, C_DIM, RIGHT, line);
    if (setup_state == 1) {
        Uint32 el = (SDL_GetTicks() - setup_start) / 1000;

        if (s.fraction > 0.03 && el > 3) {
            int left = (int)(el / s.fraction - el);

            snprintf(line, sizeof(line), "%d%%  \xc2\xb7  about %d:%02d left", (int)(s.fraction * 100), left / 60,
                     left % 60);
        } else {
            snprintf(line, sizeof(line), "%d%%", (int)(s.fraction * 100));
        }
        text(x, y + 94, 19, 0, C_DIM, LEFT, line);
        text_wrap(x, y + 126, w, 18, C_FAINT,
                  "Converting the disc's movies (MP4) and streamed music and voices (Ogg) into the mods "
                  "folder. This happens once; Launch unlocks when it is done.");
    } else if (s.failed) {
        snprintf(line, sizeof(line), "%d file(s) could not be converted; the game plays those from the disc. "
                 "Details: %s", s.failed, log_path);
        text_wrap(x, y + 94, w, 18, C_WARN, line);
    } else if (h.failed) {
        snprintf(line, sizeof(line), "The HD text or textures could not be built: %s Details: %s",
                 h.error[0] ? h.error : "(no message)", hd_log);
        text_wrap(x, y + 94, w, 18, C_WARN, line);
    } else {
        text_wrap(x, y + 94, w, 18, C_FAINT, mods_dir);
    }
}

static const char *row_help(int r)
{
    switch (r) {
    case R_RENDERER:
        return set.gl ? "OpenGL draws on the graphics card: sharp at high resolutions and fast. Recommended."
                      : "Software draws on the processor, exactly like the PS2 at its own resolution. "
                        "Use it if OpenGL does not start.";
    case R_DISPLAY:
        return "Fullscreen fills the screen. In the game, F11 or Alt+Enter switches between the two.";
    case R_WIDE:
        return set.aspect == WS_43 ? "4:3: the original picture, with bars at the sides."
               : set.aspect == WS_SCREEN ? "Your screen's own shape: the game shows more to the sides "
                                           "instead of stretching, up to 32:9."
                                         : "The game shows more to the sides instead of stretching.";
    case R_HUD:
        return set.hud_edges ? "On a screen wider than 16:9, the battle HUD and the radar sit at the "
                               "screen's edges."
                             : "On a screen wider than 16:9, the battle HUD and the radar stay within the "
                               "middle 16:9, where the eye is.";
    case R_SCALE:
        return set.gl ? "How many times the PS2's 512x448 picture is drawn. Pick the one matching your screen; "
                        "higher is sharper but needs a faster graphics card."
                      : "Only for the OpenGL renderer.";
    case R_PAD:
        return "The button icons shown in the game, and A to confirm / B to cancel on Xbox and Switch "
               "controllers. Also in the game's Mod Options.";
    case R_HD:
        if (hd_gpu == 0)
            return hd_gpu_msg;
        return set.hd ? "Experimental. A second window draws the game's 3D scenes in HD at your display's "
                        "refresh rate. Menus, text and effects stay in the game window, which keeps the "
                        "controls. See HD-MODE.txt."
                      : "Experimental: a second window that draws the game's 3D scenes in HD. See HD-MODE.txt.";
    case R_DISC:
        return set.disc;
    case R_LAUNCH:
        return launch_ready() ? "Start the game with these settings. They are remembered."
                              : "Waiting for the first-time setup to finish.";
    case R_QUIT:
        return "Close the launcher.";
    }
    return "";
}

static void value_row(int r, int sel, float y, const char *label, const char *value, int enabled)
{
    Col lc = enabled ? (r == sel ? C_TEXT : C_DIM) : C_FAINT, vc = enabled ? C_TEXT : C_FAINT;
    float vx = 820;

    if (r == sel) {
        fill(64, y - 8, 800, 54, (Col){ 40, 70, 120, 200 });
        fill(64, y - 8, 5, 54, C_ACCENT);
    }
    text(90, y, 26, r == sel, lc, LEFT, label);
    if (value) {
        char fit[256];
        float w, room = vx - 28 - 110 - text_w(label, 26, 1);
        int arrows = enabled && r != R_DISC;

        snprintf(fit, sizeof(fit), "%s", value);
        while (strlen(fit) > 4 && text_w(fit, 25, 0) > room)        /* too long: cut, end with ... */
            memcpy(fit + strlen(fit) - 4, "...", 4);
        w = text_w(fit, 25, 0);
        text(arrows ? vx - 28 : vx, y + 1, 25, 0, vc, RIGHT, fit);
        if (arrows) {
            tri(vx - 28 - w - 22, y + 19, 14, 0, r == sel ? C_ACCENT : C_FAINT);
            tri(vx - 4, y + 19, 14, 1, r == sel ? C_ACCENT : C_FAINT);
        }
    }
    hit(64, y - 8, 800, 54, r);
}

static int clamp_scale(int s) { return s < 1 ? 1 : s > 6 ? 6 : s; }

/* Returns 1 to launch, 0 to quit. */
static int options(void)
{
    int sel = R_LAUNCH, act;
    const char *note = getenv("XENO_LAUNCHER_NOTE");
    int hd_row = hd_available();

    for (;;) {
        char v[160], err[800];
        float y = 176;
        /* the HUD row only matters past 16:9 */
        int hud_row = ws_ratio() > 16.0 / 9.0 + 0.01;
        /* more rows: keep Launch clear of the footer */
        float step = hd_row && hud_row ? 50 : hd_row || hud_row ? 56 : 62;

        if (sel == R_HUD && !hud_row)
            sel = R_WIDE;

        setup_poll();
        background();
        nhits = 0;
        header("PC port  \xc2\xb7  settings");
        value_row(R_RENDERER, sel, y, "Renderer", set.gl ? "OpenGL (graphics card)" : "Software (processor)", 1);
        y += step;
        value_row(R_DISPLAY, sel, y, "Display", set.fullscreen ? "Fullscreen" : "Window", 1);
        y += step;
        if (set.aspect == WS_SCREEN) {
            char a[32];

            snprintf(v, sizeof(v), "Screen  (%s)", ws_value(a, sizeof(a)));
        } else {
            snprintf(v, sizeof(v), "%s", set.aspect == WS_43 ? "Off  (4:3)" : ws_ids[set.aspect]);
        }
        value_row(R_WIDE, sel, y, "Widescreen", v, 1);
        y += step;
        if (hud_row) {
            value_row(R_HUD, sel, y, "HUD", set.hud_edges ? "Screen edges" : "Middle 16:9", 1);
            y += step;
        }
        snprintf(v, sizeof(v), "%dx  \xc2\xb7  %d\xc3\x97%d  \xc2\xb7  %s", set.scale, 512 * set.scale,
                 448 * set.scale, scale_tag(set.scale));
        value_row(R_SCALE, sel, y, "Internal resolution", v, set.gl);
        y += step;
        value_row(R_PAD, sel, y, "Controller", pad_names[pad_get()], 1);
        y += step;
        if (hd_row) {
            value_row(R_HD, sel, y, "HD window", hd_gpu == 0 ? "Not available" : set.hd ? "On  (experimental)" : "Off",
                      hd_gpu != 0);
            y += step;
        }
        value_row(R_DISC, sel, y, "Disc image", base_name(set.disc), 1);
        y += 80;
        {
            int ready = launch_ready();
            float bx = 64, bw = 390;

            fill(bx, y - 8, bw, 60, sel == R_LAUNCH ? (ready ? C_ACCENT : (Col){ 70, 80, 105, 255 })
                                                    : (Col){ 30, 38, 60, 255 });
            if (ready) {
                text(bx + bw / 2, y + 2, 30, 1, sel == R_LAUNCH ? (Col){ 10, 20, 40, 255 } : C_TEXT, CENTER, "Launch");
            } else {
                ConvStatus s;
                HdPrepStatus h;

                hdprep_status(hdprep, &h);
                if (h.started || !conv)
                    s.fraction = h.fraction;
                else
                    conv_status(conv, &s);
                snprintf(v, sizeof(v), "Preparing\xe2\x80\xa6 %d%%", (int)(s.fraction * 100));
                text(bx + bw / 2, y + 4, 27, 1, C_FAINT, CENTER, v);
            }
            hit(bx, y - 8, bw, 60, R_LAUNCH);
            fill(474, y - 8, 390, 60, sel == R_QUIT ? (Col){ 120, 60, 70, 255 } : (Col){ 30, 38, 60, 255 });
            text(474 + 195, y + 2, 30, sel == R_QUIT, C_TEXT, CENTER, "Quit");
            hit(474, y - 8, 390, 60, R_QUIT);
        }
        /* right column: help for the focused row, then the setup panel */
        {
            float hy = 176;

            hy += text_wrap(920, hy, 300, 20, sel == R_DISC ? C_DIM : C_TEXT, row_help(sel));
            if (sel == R_RENDERER && note && *note)
                hy += 10 + text_wrap(920, hy + 10, 300, 18, C_WARN, note);
            if (sel == R_DISC)
                hy += 10 + text_wrap(920, hy + 10, 300, 18, C_FAINT, "Press to choose another disc image.");
            draw_setup_panel(920, hy > 400 ? hy + 24 : 400, 300);
        }
        footer(sel == R_LAUNCH ? (launch_ready() ? "Launch" : NULL) : sel == R_QUIT ? "Quit" : "Change",
               "Quit", launch_ready() ? "Launch" : NULL);
        present();

        act = poll_action(setup_state == 1 ? 250 : 1000);
        if (mouse_row >= 0 && act == A_NONE)
            sel = mouse_row;
        if (mouse_row >= 0 && act != A_NONE)
            sel = mouse_row;
        mouse_row = -1;
        if (sel == R_LAUNCH || sel == R_QUIT) {     /* the two buttons sit side by side */
            if (act == A_LEFT && sel == R_QUIT && !mouse_side) {
                sel = R_LAUNCH;
                continue;
            }
            if (act == A_RIGHT && sel == R_LAUNCH && !mouse_side) {
                sel = R_QUIT;
                continue;
            }
        }
        mouse_side = 0;
        switch (act) {
        case A_QUIT:
            return 0;
        case A_UP:
            sel = sel == R_QUIT ? R_DISC : sel > 0 ? sel - 1 : R_LAUNCH;
            if (sel == R_HD && !hd_row)
                sel--;
            if (sel == R_SCALE && !set.gl)
                sel--;
            if (sel == R_HUD && !hud_row)
                sel--;
            break;
        case A_DOWN:
            sel = sel >= R_LAUNCH ? R_RENDERER : sel + 1;
            if (sel == R_HUD && !hud_row)
                sel++;
            if (sel == R_SCALE && !set.gl)
                sel++;
            if (sel == R_HD && !hd_row)
                sel++;
            break;
        case A_BACK:
            if (sel == R_QUIT)
                return 0;
            sel = R_QUIT;
            break;
        case A_START:
            if (launch_ready())
                return 1;
            break;
        case A_LEFT:
        case A_RIGHT:
        case A_OK: {
            int d = act == A_LEFT ? -1 : 1;

            switch (sel) {
            case R_RENDERER: set.gl = !set.gl; break;
            case R_DISPLAY: toggle_fullscreen(); break;
            case R_WIDE: set.aspect = (set.aspect + d + WS_COUNT) % WS_COUNT; break;
            case R_HUD: set.hud_edges = !set.hud_edges; break;
            case R_PAD: pad_layout = (pad_get() + d + 3) % 3; pad_save(); break;
            case R_HD:
                if (hd_gpu == 0)
                    break;              /* this PC cannot run it: the help line says why */
                set.hd = !set.hd;
                if (set.hd && setup_state != 1) {
                    plan_hd();          /* HD text and textures still to build: Launch waits for them */
                    save_settings();
                }
                break;
            case R_SCALE:
                if (act == A_OK)
                    set.scale = set.scale % 6 + 1;
                else
                    set.scale = clamp_scale(set.scale + d);
                break;
            case R_DISC:
                if (act != A_OK)
                    break;
                {
                    char old[LP_PATH];

                    snprintf(old, sizeof(old), "%s", set.disc);
                    if (!choose_disc(NULL)) {
                        snprintf(set.disc, sizeof(set.disc), "%s", old);
                        break;
                    }
                    if (prepare(err, sizeof(err)) != 0) {
                        snprintf(set.disc, sizeof(set.disc), "%s", old);
                        prepare(err, sizeof(err));
                    }
                    save_settings();
                }
                break;
            case R_LAUNCH:
                if (act == A_OK && launch_ready())
                    return 1;
                break;
            case R_QUIT:
                if (act == A_OK)
                    return 0;
                break;
            }
            break;
        }
        }
    }
}

/* ---- starting the game ---- */

static int dir_has_files(const char *dir)
{
    LpDirEnt *e;
    int n = lp_list_dir(dir, &e);

    free(e);
    return n > 0;
}

static void game_env(void)
{
    char v[LP_PATH + 32];

    lp_setenv("XENO_ISO", set.disc);
    lp_setenv("XENO_GAME_DIR", extract_dir);
    lp_setenv("XENO_PC_MODS_DIR", mods_dir);
    if (shared_orig[0])
        lp_setenv("XENO_PC_ORIGINAL_DIR", shared_orig);
#ifdef _WIN32
    /* Saves go in the launcher's data folder (user\ next to the exe when that
     * folder is writable, else %LOCALAPPDATA%\xenosaga-pc), as memcard0. The
     * game reads controller.txt from the parent of XENO_SAVE_DIR, which is
     * then the same folder pad_path() writes. A value the user set is kept.
     * On Linux the game's own default is already <data folder>/memcard0. */
    if (!getenv("XENO_SAVE_DIR") || !*getenv("XENO_SAVE_DIR")) {
        snprintf(v, sizeof(v), "%s%cmemcard0", data_dir, LP_SEP);
        lp_setenv("XENO_SAVE_DIR", v);
    }
#endif
    lp_setenv("XENO_PC_RENDERER", set.gl ? "gl" : NULL);
    lp_setenv("XENO_PC_FULLSCREEN", set.fullscreen ? "1" : NULL);
    {
        char a[32];

        ws_value(a, sizeof(a));
        lp_setenv("XENO_PC_WIDESCREEN", strcmp(a, "4:3") ? a : NULL);
        lp_setenv("XENO_PC_HUD", set.hud_edges ? "edges" : NULL);
    }
    pad_layout = -1;                      /* re-read: the game's Mod Options may have changed it */
    lp_setenv("XENO_PC_BUTTONS", pad_ids[pad_get()]);
    snprintf(v, sizeof(v), "%d", set.scale);
    lp_setenv("XENO_PC_GL_SCALE", v);
    if (!getenv("XENO_PC_TEXTURE_DIR")) {
        char t[LP_PATH], old[LP_PATH];

        snprintf(t, sizeof(t), "%s%cReplacements%ctextures", mods_dir, LP_SEP, LP_SEP);
        snprintf(old, sizeof(old), "%s%ctextures", mods_dir, LP_SEP);
        lp_setenv("XENO_PC_TEXTURE_DIR", !dir_has_files(t) && dir_has_files(old) ? old : t);
    }
}

/*
 * HD mode: starts the HD renderer before the game, on a scene-link ring named
 * after this launcher's process, and tells the game to publish to it. The
 * renderer waits for the game's ring, follows it without ever slowing the
 * game (no lockstep), and closes when the game exits. Its window is the
 * game's one window: the game's own stays hidden, and closing the HD window
 * quits the game (after any save being written). Its log goes to
 * hd-renderer.log in the data folder. Nothing happens unless HD mode is on
 * and xrender.exe is next to the launcher; if it cannot start, the game
 * starts as usual.
 */
static void start_hd(int hd)
{
#ifdef _WIN32
    char exe[LP_PATH + 16], ring[64], log[LP_PATH + 32], aspect[32], shadow[16], tex[LP_PATH + 16];
    char text_dir[LP_PATH + 16], msaa[8];
    const char *argv[28];
    int n = 0;
    LpProc *p;

    lp_setenv("XENO_PC_HD_WINDOW", NULL);     /* a launch before may have set them */
    lp_setenv("XENO_PC_SCENE_CAPTURE", NULL);
    if (!hd || !hd_available())
        return;
    snprintf(exe, sizeof(exe), "%s\\xrender.exe", exe_dir);
    if (hd_gpu < 0)
        hd_gpu = hd_gpu_check(exe, hd_gpu_msg, sizeof(hd_gpu_msg));
    if (!hd_gpu) {                    /* the game's own window and renderer instead */
        fprintf(stderr, "xenosaga-launcher: HD window off: %s\n", hd_gpu_msg);
        return;
    }
    snprintf(ring, sizeof(ring), "xeno-hd-%d", (int)_getpid());
    snprintf(log, sizeof(log), "%s%chd-renderer.log", data_dir, LP_SEP);
    ws_value(aspect, sizeof(aspect));
    lp_remove(log);
    argv[n++] = exe;
    argv[n++] = "live";
    argv[n++] = "--window";
    argv[n++] = "--ring";
    argv[n++] = ring;
    argv[n++] = "--wait";
    argv[n++] = "120";
    argv[n++] = "--aspect";
    argv[n++] = aspect;
    argv[n++] = "--primary";    /* the one window: it takes the focus and the keyboard */
    argv[n++] = "--hd-style";   /* the text style it starts with (F4 cycles them) */
    argv[n++] = set.hd_text;
    if (set.hud_edges) {
        argv[n++] = "--hud";
        argv[n++] = "edges";
    }
    snprintf(shadow, sizeof(shadow), "%.2f", set.hd_shadow);
    argv[n++] = "--hd-shadow-offset";   /* the HD text's drop shadow offset, times the game's */
    argv[n++] = shadow;
    snprintf(text_dir, sizeof(text_dir), "%s\\hd-text", hd_root);
    if (lp_isdir(text_dir)) {
        argv[n++] = "--hd-text";    /* the HD text styles built on the first run */
        argv[n++] = text_dir;
    }
    snprintf(tex, sizeof(tex), "%s\\hd-tex", hd_root);
    if (set.hd_tex && hdprep_tex_ready(hd_root)) {
        argv[n++] = "--hd-tex";     /* the HD texture pack, by pixel hash (the renderer's README) */
        argv[n++] = tex;
    }
    if (strcmp(set.upscaler, "off")) {
        argv[n++] = "--upscaler";   /* the 3D's temporal upscaler (the renderer's research 60) */
        argv[n++] = set.upscaler;
        argv[n++] = "--upscale-quality";
        argv[n++] = set.upscale_quality;
    } else if (set.msaa > 1) {
        snprintf(msaa, sizeof(msaa), "%d", set.msaa);
        argv[n++] = "--msaa";       /* edges smoothed by multisampling (an upscaler does its own) */
        argv[n++] = msaa;
    }
    argv[n] = NULL;
    if (!(p = lp_spawn(argv, 0, 0, log)))
        return;
    /* not waited on: it ends with the game; the handle closes when we exit */
    (void)p;
    lp_setenv("XENO_PC_SCENE_CAPTURE", ring);
    /* the game's own window stays hidden; keys, its close button and movies
     * go through the HD window link (pc/src/pc_hdlink.c) */
    lp_setenv("XENO_PC_HD_WINDOW", "1");
#else
    (void)hd;
#endif
}

static void default_scale(void)
{
    SDL_Rect b;
    int h = 1080;

    if (set.scale >= 1 && set.scale <= 6)
        return;
    if (SDL_GetDisplayBounds(0, &b) == 0)
        h = b.h;
    set.scale = h <= 800 ? 2 : h <= 1200 ? 3 : h <= 1600 ? 4 : h <= 2000 ? 5 : 6;
}

static void paths(void)
{
    const char *e;

    lp_exe_dir(exe_dir, sizeof(exe_dir));
    if ((e = getenv("XENO_LAUNCHER_CONFIG_DIR")) && *e)
        snprintf(conf_dir, sizeof(conf_dir), "%s", e);
    else
        lp_config_dir(conf_dir, sizeof(conf_dir));
    snprintf(conf_file, sizeof(conf_file), "%s%clauncher.ini", conf_dir, LP_SEP);
    if ((e = getenv("XENO_PC_DATA_DIR")) && *e)
        snprintf(data_dir, sizeof(data_dir), "%s", e);
    else
        lp_data_dir(data_dir, sizeof(data_dir));
    if ((e = getenv("XENO_PC_MODS_DIR")) && *e)
        snprintf(mods_dir, sizeof(mods_dir), "%s", e);
    else
#ifdef _WIN32
        snprintf(mods_dir, sizeof(mods_dir), "%s\\mods", lp_writable_dir(exe_dir) ? exe_dir : data_dir);
#else
        snprintf(mods_dir, sizeof(mods_dir), "%s%cmods", data_dir, LP_SEP);
#endif
    snprintf(extract_dir, sizeof(extract_dir), "%s%cgame%cextracted-iso", data_dir, LP_SEP, LP_SEP);
    snprintf(log_path, sizeof(log_path), "%s%cconvert.log", data_dir, LP_SEP);
    if ((e = getenv("XENO_FFMPEG")) && *e)
        snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "%s", e);
    else {
#ifdef _WIN32
        snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "%s\\ffmpeg.exe", exe_dir);
        if (!lp_isfile(ffmpeg_cmd))
            snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "ffmpeg.exe");
#else
        snprintf(ffmpeg_cmd, sizeof(ffmpeg_cmd), "ffmpeg");
#endif
    }
    lp_mkdirs(data_dir);
    lp_mkdirs(mods_dir);
    /* the HD text and texture pack: beside the launcher (and xrender.exe), or the data folder */
    snprintf(hd_root, sizeof(hd_root), "%s", lp_writable_dir(exe_dir) ? exe_dir : data_dir);
    snprintf(hd_log, sizeof(hd_log), "%s%chd-setup.log", data_dir, LP_SEP);
}

/* --prepare: the first-run steps without a window, progress on stdout. 0 when all is in place. */
static int prepare_headless(void)
{
    char err[800] = "";
    Uint32 last = 0;
    HdPrepStatus h;

    headless = 1;
    if (!disc_ok(set.disc, err, sizeof(err)) || prepare(err, sizeof(err)) != 0) {
        printf("error %s\n", err[0] ? err : "No disc image chosen yet.");
        return 1;
    }
    save_settings();
    printf("disc ok %s\n", set.disc);
    if (hd_available() && set.hd == 1)
        printf("gpu %s %s\n", hd_gpu ? "ok" : "fail", hd_gpu_msg);
    fflush(stdout);
    while (setup_state == 1) {
        setup_poll();
        if (SDL_GetTicks() - last >= 2000 || setup_state != 1) {
            last = SDL_GetTicks();
            hdprep_status(hdprep, &h);
            if (h.started) {
                printf("hd %.3f %s\n", h.fraction, h.what);
            } else if (conv) {
                ConvStatus s;

                conv_status(conv, &s);
                printf("convert %.3f movies %d/%d music %d/%d\n", s.fraction, s.movies_done, s.movies_total,
                       s.music_done, s.music_total);
            }
            fflush(stdout);
        }
        SDL_Delay(200);
    }
    hdprep_status(hdprep, &h);
    if (conv) {
        ConvStatus s;

        conv_status(conv, &s);
        if (s.failed)
            printf("warning %d file(s) could not be converted (%s)\n", s.failed, log_path);
    }
    if (setup_state == 3 && setup_blocked) {     /* the conversion did not start */
        printf("error %s\n", setup_msg);
        fflush(stdout);
        return 3;
    }
    if (setup_state == 3)
        printf("warning %s\n", setup_msg);
    if (h.failed) {
        printf("error HD setup: %s (%s)\n", h.error[0] ? h.error : "did not finish", hd_log);
        fflush(stdout);
        return 2;
    }
    printf("done setup complete (%u s for the HD steps)\n", h.seconds);
    fflush(stdout);
    conv_free(conv);
    conv = NULL;
    hdprep_free(hdprep);
    hdprep = NULL;
    return 0;
}

/*
 * Releases the launcher window before the game starts or the launcher quits.
 * Closing a fullscreen OpenGL window crashed the X server on the Pop!_OS
 * laptop (KDE X11, NVIDIA PRIME, driver 580): nvidia_drv.so faults in
 * FreeResource when the window is freed while still fullscreen. Leave
 * fullscreen and unmap it first, and give X a moment before it goes.
*/
static void close_window_safely(void)
{
    Uint32 t0;
    SDL_Event e;

    if (!win)
        return;
    if (SDL_GetWindowFlags(win) & SDL_WINDOW_FULLSCREEN)
        SDL_SetWindowFullscreen(win, 0);
    SDL_HideWindow(win);
    for (t0 = SDL_GetTicks(); SDL_GetTicks() - t0 < 300;) {
        while (SDL_PollEvent(&e))
            ;
        SDL_Delay(10);
    }
    if (ren)
        SDL_DestroyRenderer(ren);
    ren = NULL;
    SDL_DestroyWindow(win);
    win = NULL;
}

int main(int argc, char **argv)
{
    const char *game_argv[64];
    char game_default[LP_PATH], err[800] = "";
    int auto_start = 0, ng = 0, go, prepare_only = 0;
    char arg_err[300] = "";

    paths();
    load_settings();
    for (int i = 1; i < argc; i++) {
        if (!strcmp(argv[i], "--")) {
            for (int k = i + 1; k < argc && ng < 62; k++)
                game_argv[ng++] = argv[k];
            break;
        } else if (!strcmp(argv[i], "--auto")) {
            auto_start = 1;
        } else if (!strcmp(argv[i], "--prepare")) {
            prepare_only = 1;
        } else if (!strcmp(argv[i], "--hd")) {
            set.hd = 1;
            save_settings();
        } else if (!strcmp(argv[i], "--no-hd")) {
            set.hd = 0;
            save_settings();
        } else if (argv[i][0] != '-' && lp_isfile(argv[i])) {
            if (disc_ok(argv[i], err, sizeof(err)))
                snprintf(set.disc, sizeof(set.disc), "%s", argv[i]);
            else
                snprintf(arg_err, sizeof(arg_err), "%s", err);
        }
    }
    if (set.hd < 0)
        set.hd = hd_available();    /* the HD package starts in HD */
    if (prepare_only) {
        int rc;

        if (arg_err[0]) {           /* the image named on the command line is not one we can use */
            printf("error %s\n", arg_err);
            return 1;
        }
        if (SDL_Init(0) != 0) {
            printf("error SDL_Init: %s\n", SDL_GetError());
            return 1;
        }
        rc = prepare_headless();
        SDL_Quit();
        return rc;
    }
    if (!ng) {
#ifdef _WIN32
        snprintf(game_default, sizeof(game_default), "%s\\xenosaga-game.exe", exe_dir);
#else
        snprintf(game_default, sizeof(game_default), "%s/xenosaga", exe_dir);
#endif
        game_argv[ng++] = game_default;
    }
    game_argv[ng] = NULL;

    SDL_SetHint(SDL_HINT_JOYSTICK_ALLOW_BACKGROUND_EVENTS, "1");
    SDL_SetHint(SDL_HINT_VIDEO_MINIMIZE_ON_FOCUS_LOSS, "0");
    /* Keep the compositor running under a fullscreen window. SDL asks it to step
     * aside by default (_NET_WM_BYPASS_COMPOSITOR); on KDE X11 with NVIDIA PRIME
     * (the GTX 1050 Ti laptop) KWin's teardown then crashed nvidia_drv.so inside
     * FreeResource and took the X server down within seconds of going fullscreen. */
    SDL_SetHint(SDL_HINT_VIDEO_X11_NET_WM_BYPASS_COMPOSITOR, "0");
    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_GAMECONTROLLER) != 0) {
        fprintf(stderr, "xenosaga-launcher: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    default_scale();
    mods_readme();

    if (auto_start && disc_ok(set.disc, err, sizeof(err))) {
        char src[LP_PATH] = "";
        Disc d;
        DiscFile *files;
        int n = -1;

        if (read_source(extract_dir, src, sizeof(src)) && !strcmp(src, set.disc) &&
            disc_open(&d, set.disc, err, sizeof(err)) == 0) {
            n = disc_media(&d, &files);
            disc_close(&d);
        }
        if (n > 0) {
            int shared = shared_check(files, n);
            Conv *c = shared ? NULL : conv_plan(set.disc, files, n, mods_dir, ffmpeg_cmd, log_path);
            int missing = shared ? 0 : c ? conv_missing(c) : 1;

            /* the HD steps too, when HD is on and this PC can run it */
            if (!missing && set.hd == 1 && hd_available()) {
                char xr[LP_PATH + 16];

                snprintf(xr, sizeof(xr), "%s\\xrender.exe", exe_dir);
                hd_gpu = hd_gpu_check(xr, hd_gpu_msg, sizeof(hd_gpu_msg));
                if (hd_gpu && (!hdprep_text_ready(hd_root) || (set.hd_tex && !hdprep_tex_ready(hd_root))))
                    missing = 1;
            }

            conv_free(c);
            free(files);
            if (!missing) {
                SDL_Quit();
                game_env();
                start_hd(set.hd);
                lp_exec(game_argv);
                fprintf(stderr, "xenosaga-launcher: cannot start %s\n", game_argv[0]);
                return 1;
            }
        }
    }

    win = SDL_CreateWindow("Xenosaga Episode I", SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, 1280, 720,
                           SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI |
                               (set.fullscreen ? SDL_WINDOW_FULLSCREEN_DESKTOP : 0));
    if (!win) {
        fprintf(stderr, "xenosaga-launcher: no window: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetWindowMinimumSize(win, 640, 360);
    ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_ACCELERATED | SDL_RENDERER_PRESENTVSYNC);
    if (!ren)
        ren = SDL_CreateRenderer(win, -1, SDL_RENDERER_SOFTWARE);
    if (!ren) {
        fprintf(stderr, "xenosaga-launcher: no renderer: %s\n", SDL_GetError());
        return 1;
    }
    SDL_SetRenderDrawBlendMode(ren, SDL_BLENDMODE_BLEND);
    make_atlas();
    for (int i = 0; i < SDL_NumJoysticks(); i++)
        if (SDL_IsGameController(i))
            open_pad(i);
    if (SDL_NumJoysticks() > 0)
        using_pad = 1;

    for (int failed = 0;;) {
        if (failed || !disc_ok(set.disc, err, sizeof(err))) {
            if (!choose_disc(set.disc[0] || failed ? err : NULL)) {
                close_window_safely();
                SDL_Quit();
                return 0;
            }
        }
        failed = prepare(err, sizeof(err)) != 0;
        if (!failed)
            break;
    }
    save_settings();
    go = options();
    save_settings();
    conv_free(conv);
    conv = NULL;
    hdprep_free(hdprep);
    hdprep = NULL;
    close_window_safely();
    SDL_Quit();
    if (!go)
        return 0;
    game_env();
    start_hd(set.hd);
    lp_exec(game_argv);
    fprintf(stderr, "xenosaga-launcher: cannot start %s\n", game_argv[0]);
    return 1;
}
