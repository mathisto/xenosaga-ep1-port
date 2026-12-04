/*
 * PC port: the HD window link (pc_hdlink.c), shared with the HD renderer
 * (xrender, src/scene/hd_link.h there). One small shared-memory block,
 * "Local\<ring>-hd" on Windows ("/<ring>-hd" on Linux), next to the scene
 * ring: the HD window sends the keyboard and its close button to the game,
 * the game sends the picture of a playing movie (or the Event Theatre
 * screen) and its own state. The game creates it; the renderer opens it.
 *
 * A reader accepts any version >= 1 whose header_size covers the fields it
 * reads; new fields only ever go at the end of the header.
 */
#ifndef PC_HDLINK_FORMAT_H
#define PC_HDLINK_FORMAT_H

#include <stdint.h>

#define HDL_MAGIC 0x4C444858u           /* "XHDL" */
#define HDL_VERSION 1u
#define HDL_PIC_OFFSET 4096u
#define HDL_PIC_MAX_W 2560u
#define HDL_PIC_MAX_H 1440u
#define HDL_SIZE (HDL_PIC_OFFSET + HDL_PIC_MAX_W * HDL_PIC_MAX_H * 4u)

enum { HDL_GAME_STARTING = 0, HDL_GAME_RUNNING = 1, HDL_GAME_QUITTING = 2, HDL_GAME_EXITED = 3 };

typedef struct HdLink {
    uint32_t magic, version, header_size, total_size;
    /* the renderer writes these */
    volatile uint32_t renderer_pid;
    volatile uint32_t key_seq;          /* bumped after every change of keys[] */
    volatile uint32_t quit_request;     /* 1: the HD window was closed */
    volatile uint32_t focus;            /* 1: the HD window has the keyboard */
    uint8_t keys[512];                  /* SDL scancodes (USB HID usage ids), 1 = held */
    /* the game writes these */
    volatile uint32_t game_pid;
    volatile uint32_t game_state;       /* HDL_GAME_* */
    volatile uint32_t pic_seq;          /* odd while the picture is being written */
    volatile uint32_t pic_active;       /* 1: show the picture instead of the scene */
    volatile uint32_t pic_w, pic_h;     /* the picture, RGBA8, at HDL_PIC_OFFSET */
    volatile float pic_aspect;          /* its display aspect (width / height) */
    volatile uint32_t pic_frames;       /* pictures written so far */
    uint32_t reserved[24];
} HdLink;

#endif
