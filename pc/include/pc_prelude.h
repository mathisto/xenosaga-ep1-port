/*
 * PC port: force-included (-include) into every game TU of the PC build,
 * before any game header. Keep it free of system headers (see pc_ps2.h).
 */
#ifndef PC_PRELUDE_H
#define PC_PRELUDE_H

#ifndef XENO_PC
#define XENO_PC 1
#endif

#include "pc_ps2.h"

/* An inline-asm statement pcfix.py could not translate (see its report). */
void pc_ps2_untranslated(const char *file, int line);

/* "Is this a function of ours?" -- the game tests callback pointers against the
 * PS2 code range (word-aligned, 0x1F0000..0x1FFFFFF) before calling them. On
 * the PC the code is the executable's text segment (linker symbols). */
extern char __executable_start[], etext[];
#define PC_IS_CODE_ADDRESS(address) \
    ((unsigned int)(address) >= (unsigned int)__executable_start && (unsigned int)(address) < (unsigned int)etext)

/* Scene capture (pc/src/pc_scene.c): hooks at the nml model flush. Off
 * unless XENO_PC_SCENE_CAPTURE is set; then pc_scene_on is 1. The owner is
 * the actor, map unit, map, effect item or battle map a caller is about to
 * enter, tagged with its kind (the values of SCN_OWNER_* in
 * pc_scene_format.h). pc_scene_spawn counts each time an effect pool slot is
 * handed out, so a reused slot reads as a new owner. */
extern int pc_scene_on;
extern unsigned int pc_scene_owner, pc_scene_owner_kind;
/* owner kinds: the same numbers as SCN_OWNER_* in pc/src/pc_scene_format.h */
#define PC_SCENE_OWNER_ACTOR 1
#define PC_SCENE_OWNER_MAP_UNIT 2
#define PC_SCENE_OWNER_MAP 3
#define PC_SCENE_OWNER_EFFECT 4
#define PC_SCENE_OWNER_BATTLE_MAP 5
void pc_scene_spawn(const void *item, const void *pool);
void pc_scene_reflrot(float x, float y);
void pc_scene_entry(int kind, int index, const void *layout, const void *model, const void *callsite);
void pc_scene_view(int viewport, const void *camera);
void pc_scene_draw(int pass, int viewport, const void *block, const void *layout);
void pc_scene_prog(int family, int row, unsigned int program, int added);
void pc_scene_transdata(const void *block, const void *callsite);
void pc_scene_count(int what);
void pc_scene_flush(int end, const void *packet);
void pc_scene_raw(int chokepoint, const void *callsite, int qwords);
#define PC_SCENE(call) do { if (pc_scene_on) call; } while (0)

/* Deterministic test mode (pc/src/pc_det.c, XENO_PC_DETERMINISTIC=1). A
 * graphics DMA the game starts is finished before the game goes on, so the
 * device thread sees transfers in program order, not in the order its polling
 * happens to find them. */
extern int pc_det_on;
#define PC_DET_DMA_WAIT(chcr) do { if (pc_det_on) while (*(chcr) & 0x100) ; } while (0)
#define PC_SCENE_OWNER(p) (pc_scene_owner = (unsigned int)(p), pc_scene_owner_kind = 0)
#define PC_SCENE_OWNER_AS(p, kind) (pc_scene_owner = (unsigned int)(p), pc_scene_owner_kind = (kind))

/* Widescreen (pc/src/pc_ws.c, research 35). pc_ws_k is how much wider than
 * 4:3 the screen is (1 when not widescreen; 4/3 for 16:9, 7/3 for 21:9, 8/3
 * for 32:9): the camera widens its frustum by it and the GS squeezes 2D by
 * 1/k. Anchor tags bracket 2D whose place on a wide screen the game knows:
 * GS NOP writes that pc_gs.c reads (it moves anchored 2D in the game's own
 * window) and the scene capture records for the HD renderer. They are sent
 * only while pc_ws_tags is set (widescreen or a scene capture), so a 4:3
 * game without a capture draws exactly what it did. */
extern int pc_widescreen;
extern float pc_ws_k;
extern int pc_ws_tags;
#define PC_WS_DEFAULT 0
#define PC_WS_CENTER 1
#define PC_WS_LEFT 2
#define PC_WS_RIGHT 3
#define PC_WS_STRETCH 4
#define PC_WS_FRAME 5
#define PC_WS_WORLD 6
#define PC_WS_FOLLOW 7
#define PC_WS_OP_PUSH 0
#define PC_WS_OP_POP 1
#define PC_WS_OP_FRAMEMODE 2
#define PC_WS_TAG(op, cls) (0x80000000u | ((unsigned int)(op) << 28) | ((unsigned int)(cls) << 24))
/* the marker through the nml direct list (nmlModelDirectSend: the radar, nml users) */
void pc_ws_nml(unsigned int tag);
/* the marker as a VIF1 DIRECTHL block appended to an XglPacket (fades, passes) */
void pc_ws_packet(void *packet, unsigned int tag);
/* the marker as a GIF packet inside an open DIRECT block (grPacketSend) */
void pc_ws_gif(void *packet, unsigned int tag);
/* the marker as raw packet data in a font-flush callback (sceVif1PkAddDirectDataN) */
void pc_ws_direct(void *packet, unsigned int tag);
/* a font queue entry that sends the marker when the queue is flushed (xgl_font.c) */
void pc_ws_font(int ot, unsigned int tag);
/* grPacketSend (OV01) brackets its block with this class when it is not 0 */
extern unsigned int pc_ws_gr_anchor;
#define PC_WS_GR_SEND(send, cls) (pc_ws_gr_anchor = (cls), send, pc_ws_gr_anchor = 0)
/* an event scene is playing (game.c), for the scene capture's tick flags */
extern int pc_ws_event;

#endif /* PC_PRELUDE_H */
