/* PC port: widescreen at any aspect, and the game's 2D anchor tags (research 35).
 *
 * XENO_PC_WIDESCREEN picks the aspect the game draws for: 0 (or unset) is
 * 4:3; 1 is 16:9; "W:H" (21:9, 32:9), "WxH" (a window size) or a number
 * (2.37) any aspect from 4:3 to 32:9. The game keeps its 512 x 448 frame
 * buffer: the camera's frustum is k = aspect / (4/3) times wider
 * (xgl_camera.c), so the 3D lands squeezed (anamorphic) and the display
 * stretches it back; the GS squeezes 2D by 1/k about the centre so that it
 * keeps its 4:3 shape (pc_gs.c, ws_squeeze).
 *
 * Anchor tags: some 2D belongs at the side of a wide screen (the battle HUD's
 * columns, the field radar), some must cover all of it (fades), and screen
 * copies must copy all of it. The game says which with a GS NOP write (A+D to
 * register 0x7F, which a real GS ignores) whose upper word is the port's
 * marker 0x58574D4B and whose lower word is PC_WS_TAG(op, class): a push
 * before the element's draws and a pop after them. pc_gs.c reads them: it
 * moves Left and Right 2D to the sides of its own window's HUD area, and the
 * scene capture records them (SCN_GS_ANCHOR, format 5) for the HD renderer,
 * which places tagged 2D itself (gs_anchor.cpp there).
 *
 * XENO_PC_HUD: "safe" (the default) keeps the HUD inside the middle 16:9 of a
 * wider screen; "edges" puts it at the screen's edges.
 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

#include "pc_platform.h"

extern void nmlModelDirectSend(int mode, const void *data, int count);
extern void sceVif1PkCnt(void *packet, int count);
extern void sceVif1PkOpenDirectHLCode(void *packet, int mode);
extern void sceVif1PkCloseDirectHLCode(void *packet);
extern void sceVif1PkAddDirectDataN(void *packet, const void *data, int count);

int pc_widescreen;              /* the game draws wider than 4:3 */
float pc_ws_aspect = 4.0f / 3.0f;
float pc_ws_k = 1.0f;           /* pc_ws_aspect / (4/3) */
float pc_ws_sq = 1.0f;          /* 1 / k: the GS's squeeze of 2D */
int pc_ws_k43;                  /* exactly 16:9 (k = 4/3): the integer forms the port used before */
float pc_ws_hud_aspect = 16.0f / 9.0f;  /* the HUD area's aspect (XENO_PC_HUD); 0: the screen edges */
int pc_ws_tags;
unsigned int pc_ws_gr_anchor;
int pc_ws_event;

#define WS_MARKER 0x58574D4Bu
#define PC_WS_TAG_(op, cls) (0x80000000u | ((unsigned int)(op) << 28) | ((unsigned int)(cls) << 24))
#define WS_MARKERS (3 * 8)
/* one marker each, as three quadwords: VIF NOP x3 + DIRECTHL 2 (or a DMA tag
 * the packet code fills in), a GIF tag (NLOOP 1, EOP, PACKED, A+D) and the A+D
 * write of register 0x7F. The data is static: some senders keep a reference. */
static unsigned int ws_markers[WS_MARKERS][12] __attribute__((aligned(16)));

static unsigned int *ws_marker(unsigned int tag)
{
    unsigned int op = (tag >> 28) & 3, cls = (tag >> 24) & 7;
    unsigned int *m;

    if (op > 2)
        op = 2;
    m = ws_markers[op * 8 + cls];
    if (!m[9]) {
        m[3] = 0x51000002u;
        m[4] = 0x8001u;
        m[5] = 0x10000000u;
        m[6] = 0xEu;
        m[8] = PC_WS_TAG_(op, cls);
        m[9] = WS_MARKER;
        m[10] = 0x7Fu;
    }
    return m;
}

void pc_ws_nml(unsigned int tag)
{
    if (pc_ws_tags)
        nmlModelDirectSend(5, ws_marker(tag), 3);
}

void pc_ws_packet(void *packet, unsigned int tag)
{
    if (!pc_ws_tags || !packet)
        return;
    sceVif1PkCnt(packet, 0);
    sceVif1PkOpenDirectHLCode(packet, 0);
    sceVif1PkAddDirectDataN(packet, ws_marker(tag) + 4, 2);
    sceVif1PkCloseDirectHLCode(packet);
}

void pc_ws_gif(void *packet, unsigned int tag)
{
    if (pc_ws_tags && packet)
        sceVif1PkAddDirectDataN(packet, ws_marker(tag) + 4, 2);
}

void pc_ws_direct(void *packet, unsigned int tag)
{
    if (pc_ws_tags && packet)
        sceVif1PkAddDirectDataN(packet, ws_marker(tag), 3);
}

/* "16:9", "21:9", "3840x1080", "2.37", "1" (16:9); 0 when off or unreadable */
static double ws_parse(const char *e, int *w, int *h)
{
    double a = 0;
    char *end;
    long x, y;

    *w = *h = 0;
    if (!e || !*e || !strcmp(e, "0"))
        return 0;
    if (!strcmp(e, "1")) {
        *w = 16, *h = 9;
        return 16.0 / 9.0;
    }
    x = strtol(e, &end, 10);
    if ((*end == ':' || *end == 'x' || *end == 'X') && x > 0) {
        y = strtol(end + 1, &end, 10);
        if (y > 0 && !*end) {
            *w = (int)x, *h = (int)y;
            return (double)x / (double)y;
        }
    }
    a = strtod(e, &end);
    return *end ? 0 : a;
}

void pc_ws_init(void)
{
    const char *e = getenv("XENO_PC_WIDESCREEN"), *hud = getenv("XENO_PC_HUD");
    const char *cap = getenv("XENO_PC_SCENE_CAPTURE");
    int w, h;
    double a = ws_parse(e, &w, &h);

    if (a > 0 && a < 4.0 / 3.0 + 0.01)
        a = 0;                  /* 4:3 (or narrower): not widescreen */
    if (a > 32.0 / 9.0 + 0.01)
        a = 32.0 / 9.0;         /* wider than 32:9: clamped */
    if (a > 0) {
        pc_widescreen = 1;
        pc_ws_aspect = (float)a;
        if (w && h) {           /* exact ratios: 16:9 gives exactly 0.75 */
            pc_ws_sq = (float)((4.0 * h) / (3.0 * w));
            pc_ws_k = (float)((3.0 * w) / (4.0 * h));
        } else {
            pc_ws_sq = (float)(4.0 / (3.0 * a));
            pc_ws_k = (float)(3.0 * a / 4.0);
        }
        if (pc_ws_k == 4.0f / 3.0f && pc_ws_sq == 0.75f)
            pc_ws_k43 = 1;
    }
    if (hud && !strcmp(hud, "edges"))
        pc_ws_hud_aspect = 0;
    pc_ws_tags = pc_widescreen || (cap && *cap);
    if (pc_widescreen)
        pc_log("widescreen: %.4f (k %.4f), HUD %s", pc_ws_aspect, pc_ws_k, pc_ws_hud_aspect > 0 ? "within 16:9" : "at the edges");
}

/* How far (frame-buffer pixels, after the squeeze) the game's own window moves
 * squeezed 2D of class cls: the 4:3 box is fb_w x sq wide in the middle; the
 * HUD area fb_w x min(aspect, hud) / aspect. */
float pc_ws_shift_for(int cls, float fb_w)
{
    float area, box, d;

    if (!pc_widescreen || (cls != 2 && cls != 3))
        return 0;
    area = fb_w;
    if (pc_ws_hud_aspect > 0 && pc_ws_hud_aspect < pc_ws_aspect)
        area = fb_w * pc_ws_hud_aspect / pc_ws_aspect;
    box = fb_w * pc_ws_sq;
    d = (area - box) * 0.5f;
    if (d < 0)
        d = 0;
    return cls == 2 ? -d : d;
}
