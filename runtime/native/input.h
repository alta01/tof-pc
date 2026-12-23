/* R4 contract: controller input (Track A). pad.c (libpad HLE) writes the PadInitDirect buffers
 * once per video frame from the current InputProvider. Button bits are psx-spx's halfword 1,
 * active-HIGH here (1 = pressed); pad.c inverts them for the buffer:
 *     buf[0] = 0x00 (ok)   buf[1] = 0x41 digital / 0x73 analog
 *     buf[2] = ~buttons & 0xFF   buf[3] = ~buttons >> 8   buf[4..7] = rx ry lx ly (analog only)
 * The game's reader 80042e14 then returns (~b2 << 8 | ~b3) (listing). See
 * out/ref/controllersandmemorycards.txt "Standard Controllers". */
#ifndef TOF_INPUT_H
#define TOF_INPUT_H

#include "rtx.h"

enum {
    PAD_SELECT = 1u << 0, PAD_L3 = 1u << 1, PAD_R3 = 1u << 2, PAD_START = 1u << 3,
    PAD_UP = 1u << 4, PAD_RIGHT = 1u << 5, PAD_DOWN = 1u << 6, PAD_LEFT = 1u << 7,
    PAD_L2 = 1u << 8, PAD_R2 = 1u << 9, PAD_L1 = 1u << 10, PAD_R1 = 1u << 11,
    PAD_TRIANGLE = 1u << 12, PAD_CIRCLE = 1u << 13, PAD_CROSS = 1u << 14, PAD_SQUARE = 1u << 15
};

typedef struct PadInput {
    u16 buttons;          /* active-high, bits above */
    u8 rx, ry, lx, ly;    /* 0x80 = centre */
    u8 analog;            /* 0 = report 0x41 digital, 1 = report 0x73 analog */
    u8 connected;         /* 0 = buffer says "no controller" (0xFF) */
} PadInput;

/* Fills *in for the given video frame (libetc frame counter after the increment). Called once per
 * video frame per port. NULL provider = port 0 disconnected, as in R2/R3. */
typedef void (*InputProvider)(u32 frame, int port, PadInput *in);
extern InputProvider input_provider;

/* pad.c: called by libetc.c once per advanced video frame, before the VSync callback. */
void pad_vsync(u32 frame);
/* pad.c: ask for a map load (the quick menu's "Warp to map"). The next pad_vsync writes the two request words, as
 * TOF_WARP does. 1 = queued, 0 = refused (map > 0x27F). */
int warp_request(u32 map);
/* pad.c, the quick menu's "Play as Maya" row (TOF_PLAYER's hand-over, applied by the next pad_vsync).
 * player_present: the scene has a player character (not so on the title screen and in its demo).
 * player_available: an actor with that character id is in the scene and is not the scene player.
 * player_can_return: the last hand-over is still current on the same map, so the pad can go back.
 * player_request(id): hand the pad to that character; id 0 = back to the player before the last hand-over.
 * 1 = queued, 0 = not possible now (no effect). */
int player_present(void);
int player_available(u32 id);
int player_can_return(void);
int player_request(u32 id);

/* input_script.c (runtime, no SDL). Script and record format, one line per change:
 *     <video_frame> [BUTTON ...]        e.g.  "400 START"  then  "404"  (released)
 * BUTTON names: SELECT L3 R3 START UP RIGHT DOWN LEFT L2 R2 L1 R1 TRIANGLE CIRCLE CROSS SQUARE,
 * plus optional "LX=nn LY=nn RX=nn RY=nn" (hex) and "ANALOG". A line holds until the next one.
 * 0 ok, -1 with a message on stderr (bad line refused, never skipped). */
int input_script_open(const char *path);          /* sets input_provider to the script */
int input_record_open(const char *path);          /* records whatever input_provider returns */
void input_record_close(void);
/* A save state was loaded (plan 002 S4): the video frame starts again from the loaded one. Writes the comment line
 * "#<text>" and starts a new segment: frames restart, and the previous pad state is the default again, as at the
 * start of a script. A segment from such a line on replays with r3 --load-state <that state> --input <segment>.
 * No-op when not recording. */
void input_record_segment(const char *text);

/* input_sdl.c (r3.exe only): first connected gamepad (hotplug) plus keyboard, bindings from an
 * ini file (NULL = the defaults in native/tof-input.ini, compiled in). Pump from the presenter's
 * event loop via input_sdl_event. */
int input_sdl_open(const char *bindings_path);    /* sets input_provider; 0 ok */
void input_sdl_event(const void *sdl_event);      /* SDL_Event* */
void input_sdl_print_bindings(void);
void input_sdl_close(void);

#endif
