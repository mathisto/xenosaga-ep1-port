/*
 * PC port: test commands for the playtest harness (tools/playtest).
 *
 * The harness drives hidden runs with a control file (XENO_PC_CONTROL,
 * pc_video.c). These commands add jumps and screens the scripted pad cannot
 * reach cheaply. Each one only sets a request here; the game's own loop acts
 * on it at a safe point (src/main/game.c GameDrawSync and GameModeCfMain,
 * src/main/menu_top_command_check.c, all under XENO_PC). Without a control
 * file that names a command nothing here runs. The mini-game start, below,
 * is MainMenu's mini-game block without the menu.
 *
 *   cf N [E]        jump to field script cfNNNN at entrance E (default -1:
 *                   keep the current one), as the debug menu's "Run CF"
 *   savemenu        open the memory card save screen in the field, as a save
 *                   point does (GameStateSave, MenuFileMain(0))
 *   minigame N      start a mini-game from the field as the item menu's
 *                   passports do: 12 A.G.W.S. simulator, 13 Xeno Card,
 *                   14 casino
 *   menuunlock      every main menu row unlocked (U.M.N. in the prologue)
 *   state           log the game mode, the event and the scenario number
 *   note TEXT       copy TEXT into the log, to mark a step of a scenario
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "pc_platform.h"

volatile int pc_pt_cf = -1;            /* "cf N [E]": read by GameDrawSync */
volatile int pc_pt_cf_entrance = -1;
volatile int pc_pt_field;              /* PC_PT_FIELD_*: read by GameModeCfMain */
volatile int pc_pt_minigame;
volatile int pc_pt_menu_unlock;        /* read by the main menu's lock check */
volatile int pc_pt_state;              /* "state": read by GameDrawSync */

/* Returns 1 when the line was one of ours. */
int pc_playtest_command(const char *line)
{
    int a, b;

    if (strncmp(line, "cf ", 3) == 0) {
        b = -1;
        if (sscanf(line + 3, "%d %d", &a, &b) < 1 || a <= 0)
            return 1;
        pc_pt_cf_entrance = b;
        pc_pt_cf = a;
        pc_log("playtest: jump to cf%04d, entrance %d, requested", a, b);
        return 1;
    }
    if (strcmp(line, "savemenu") == 0) {
        pc_pt_field = 1;
        pc_log("playtest: save screen requested");
        return 1;
    }
    if (strncmp(line, "minigame ", 9) == 0) {
        a = atoi(line + 9);
        if (a < 12 || a > 14) {
            pc_log("playtest: minigame %d: only 12, 13 and 14 exist", a);
            return 1;
        }
        pc_pt_minigame = a;
        pc_pt_field = 2;
        pc_log("playtest: mini-game %d requested", a);
        return 1;
    }
    if (strcmp(line, "menuunlock") == 0) {
        pc_pt_menu_unlock = 1;
        pc_log("playtest: main menu rows unlocked");
        return 1;
    }
    if (strcmp(line, "state") == 0) {
        pc_pt_state = 1;
        return 1;
    }
    if (strncmp(line, "note ", 5) == 0) {
        pc_log("playtest: note %s", line + 5);
        return 1;
    }
    return 0;
}

/* "minigame N": the mini-game block of MainMenu (src/main/window_tex_load.c),
 * started from the field without the menu. GameModeCfMain calls it when the
 * player has control. */
extern void GameStateRestoreCameraLight(void);
extern void Game_Data_Push(void);
extern void Game_Data_Pop(void);
extern void ACT_init(void);
extern void MenuCfTaikiPush(void);
extern void MenuCfTaikiPop(void);
extern void xglCdLoadOverlay(int);
extern void xglRenderClearDepth(void);
extern void nmlModelInit(void);
extern void func_00A01EA8(void);    /* OV12: A.G.W.S. simulator */
extern void func_00A00338(void);    /* OV10: Xeno Card */
extern void func_00A00070(void);    /* OV11: casino */

void pc_pt_run_minigame(int n)
{
    GameStateRestoreCameraLight();
    Game_Data_Push();
    ACT_init();
    MenuCfTaikiPush();
    switch (n) {
    case 12:
        xglCdLoadOverlay(12);
        func_00A01EA8();
        break;
    case 13:
        xglCdLoadOverlay(10);
        func_00A00338();
        break;
    case 14:
        xglCdLoadOverlay(11);
        func_00A00070();
        break;
    default:
        break;
    }
    MenuCfTaikiPop();
    xglRenderClearDepth();
    nmlModelInit();
    xglCdLoadOverlay(1);
    ACT_init();
    Game_Data_Pop();
}
