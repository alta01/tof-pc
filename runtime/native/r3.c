/* R3 harness (Track E):
 *   r3.exe <disc.bin> <dump_dir> [--frames N] [--headless] [--no-draw] [--frame-at N]... [--rip-at N]... [--scale K]
 * Runs the game through boot_run (boot.h) and shows gpu_display in an SDL3 window (present.c).
 *   --frames N     stop after N main-loop VSyncs (0 or absent: run until the window is closed;
 *                  --headless requires N)
 *   --headless     no window and no SDL initialisation at all
 *   --no-draw      gp0_draw stays 0 (decode and census only); without it r3 sets gp0_draw = 1
 *   --frame-at N   when the main-loop VSync count reaches N, write frame_<N>.ppm (the displayed
 *                  rectangle), vram_<N>.ppm and vram_<N>.bin (raw little-endian u16, 1024x512:
 *                  keeps bit 15, which the PPM drops) into dump_dir. Repeatable.
 *   --rip-at N     opt-in model capture (rip.h): write rip_<N>.txt into dump_dir with the GTE vertex
 *                  transforms and GP0 polygons of main-loop frames N-3..N. Implies --frame-at N
 *                  (once, if both are given). Repeatable. Without it behaviour is unchanged.
 *   --scale K      window size 640K x 480K (default 2)
 *   --fullscreen   windowed: borderless fullscreen at the desktop size, cursor hidden (Steam Link play)
 *   --pad-quit     holding L1+R1+L2 on port 1 for PAD_QUIT_FRAMES video frames (~3 s) quits as Esc does
 *                  (live play on a handheld has no Esc). Also: holding L3+R3 (both stick clicks) for
 *                  QMENU_OPEN_FRAMES (~1 s) opens the quick menu (qmenu.c: pauses the game; rows Resume, Mark this
 *                  moment (a MARK as F12 does, with --live), Quit game; windowed only, a headless run ignores the
 *                  hold). Tab opens it too. Watches the pad the game is given, so a script can exercise the quit
 *                  hold headless. Without it nothing changes.
 *   --debug-tools on|off  a player's build (tof-pc). off: no trace, vsync, GPU or load dumps, and no Warp or Mark row.
 *                  on: both rows. The launcher's last row becomes Debug tools and the choice file gains debug_tools=.
 *                  Without the flag nothing changes (a development run).
 *   --no-load-dumps  LoadImage writes no load_<n>.bin into dump_dir (the trace line stays). Handheld play:
 *                  a 40-minute session wrote ~60,000 of them, and a stalled disk under that load blocked the
 *                  main thread past the HANG deadline (live sessions 2026-11-14/15). Guest state unchanged.
 *   --perf FILE    one CSV row per paced video frame (not fast-forward): wall-clock guest/present/wait/late time in us
 *                  and per-row rt_stats deltas; buffered, flushed every 60 rows and at exit. Guest state unchanged.
 *                  With --autosave-secs, each autosave also logs "r3: perf autosave ..." (stderr): its main-thread
 *                  wait/take/card time in us and the refused frames before it.
 *   --sync-io      write the per-line flushed logs (trace.txt, vsync.txt under --live, --record) on the main thread.
 *                  Without it, a windowed or --live run hands them to a writer thread (rt.c rt_io_async) so a slow
 *                  disk does not stall the game; the bytes are the same. Plain headless runs are always synchronous.
 * R4 (input.h, sound.h):
 *   --input FILE   replay an input script (headless or windowed; replaces live input)
 *   --record FILE  record the input the game was given, in the script format
 *   --bindings FILE   keyboard/gamepad bindings (default: the compiled-in tof-input.ini)
 *   --print-bindings  print the bindings in effect and exit 0
 *   --wav FILE     write the SPU output as 44100 Hz s16 stereo WAV
 *   --spu-log DIR  write the SPU register/DMA log for tests/spu_oracle.py
 *   --mute         windowed: no SDL audio
 * R-008 (card.c):
 *   --card1 PATH   attach a 128 KB raw memory card image to port 1 (--card2: port 2). A missing
 *                  file is an unformatted card created on the first write, the image is written
 *                  back after every change, a file of any other size is refused (exit 3). Without
 *                  either flag no card is present, exactly as before.
 *   --video-at N   dump frame_vN.ppm at video frame N (repeatable, at most 64): screens in menus that
 *                  run their own VSync loop, where the main-loop count (--frame-at) stands still
 *   --video-stop N finish at video frame N (the save menu never advances --frames)
 * Save states (plan 002 S3, docs/SAVESTATES.md; opt-in, without them nothing changes):
 *   --save-state-at N FILE  at the first frame-advancing VSync with video frame >= N where the guest is at a save
 *                  point, write a state file (the game goes on). Repeatable (at most 32). A refusal is printed once
 *                  ("boot: cannot save ... yet: <reason>") and the request waits for the next VSync; a save prints
 *                  "boot: state saved FILE frame=F vsync=<bytes of vsync.txt> refused=<VSyncs refused>" and adds
 *                  "savestate save FILE frame=F" to trace.txt
 *   --load-state FILE  start from a state file instead of booting: same executable and disc only (else refused,
 *                  exit 2). Adds "savestate load FILE frame=F" to trace.txt. --input scripts index by video frame,
 *                  so the same script continues where the state was saved; the card file is not part of a state.
 *                  --frames and --frame-at count main-loop VSyncs from the load (that count is not in the state)
 *   --save-state-unlist SITE  TEST ONLY: saves treat this listed resume site (hex) as unlisted, so a gate can show
 *                  the refusal ("... has no resume entry: add it to native/resume_sites.csv")
 * Windowed without --input: live SDL input; if it cannot start, the pad stays disconnected and a
 * warning is printed. Same for audio. An explicit file flag that fails is a setup error (2).
 * Live play with crash capture (live.c; Windows). All opt-in; without them nothing changes:
 *   --live DIR     run with capture: events are appended to DIR/events.txt, one line each, flushed at once
 *                    EVENT kind=<ABORT|EXCEPTION|HANG|MARK> frame=<video frame> mainloop=<n> rva=<0xhex|-> code=<0xhex|-> reason="..."
 *                  and DIR/<kind lowercase>_<frame>/ gets frame.ppm, vram.bin (raw 1024x512 u16), ram.bin (2 MB
 *                  rt_ram) and tail.txt (last 40 lines of dump_dir/trace.txt). Works windowed and headless.
 *                    ABORT      rt_abort (exit 3, same stderr text as without --live)
 *                    EXCEPTION  unhandled exception (exit 7): rva = fault address - module base, code = ExceptionCode
 *                    HANG       no VSync for --hang-secs (exit 8): rva = where the main thread was. The watchdog
 *                               thread's first deadline (before the first VSync) is max(--hang-secs, 60) s
 *                    MARK       F12 in the window, or the quick menu's "Mark this moment" (the game goes on; F12 cannot be
 *                               bound in a bindings file)
 *                  HANG and EXCEPTION write only through Win32 (no stdio/malloc), events.txt line first; a reaper thread
 *                  ends the process 10 s after such an event began even if a dump blocks (frame.ppm is skipped for a
 *                  display mode present_capture refuses). rva is relative to the module base, so it resolves in out/native/r3.map (Rva+Base minus 0x140000000).
 *                  DIR must be creatable (its parent exists). Dragging the window can stall the main thread past
 *                  --hang-secs and report a HANG.
 *   --hang-secs S  with --live: the HANG deadline in seconds (default 10)
 *   --fault-at KIND:N   TEST ONLY, needs --live: at video frame N do KIND = abort | crash (write through NULL) |
 *                  hang (spin without VSync) | hanglock (spin holding stdout's
 *                  and stderr's CRT locks: the capture must not need the CRT) | hangheap (spin holding the
 *                  process heap lock: the capture may block, the reaper still ends it) | mark (as F12) | markquit
 *                  (F12 and Esc in the same frame: the mark must still be written, then exit 0). Proves the capture
 *                  paths; never use it in play.
 *   --handoff-at N run the --input script at full speed with nothing presented (windowed: the window stays
 *                  unpresented, events are still pumped) until video frame N, then give the pad to live SDL input
 *                  and present and pace normally from there. Needs --input. --record captures the script prefix and
 *                  the live part as one continuous script. Windowed, the fast-forward shows a progress screen
 *                  (launcher.c: bar, percent, time left) instead of a black window; presenter only.
 *   --handoff-prompt  windowed --handoff-at with SDL input: at the handoff frame the game pauses on its picture with
 *                  a "press Cross or Start (or tap / click)" band, then waits for the release so the press never
 *                  reaches the game. Esc, close or L1+R1+L2 held ~3 s quits. The HANG deadline is held off while it
 *                  waits. Guest state and the recording are unchanged (no guest code runs during the wait).
 *   --handoff-input FILE   TEST ONLY: at the handoff use this second script (absolute video frame numbers)
 *                  instead of SDL. This is how a headless run exercises the switch; --handoff-at needs it when
 *                  --headless.
 * Graphics options (gfx.h; opt-in, presenter only: the emulated state, input recording and timing are untouched,
 * and without these flags r3 behaves exactly as before). Contract and shader notes: native/shaders/README.md.
 *   --gfx-preset vanilla|enhanced|custom   enhanced = --post crt-flat --renderer hardware --pgxp on; custom starts from
 *                       vanilla (default vanilla)
 *   --post none|crt|crt-flat   crt: the SDL "gpu" renderer plus a crt-lottes fragment shader on the game picture. If that
 *                       cannot be set up r3 prints "r3: warning: gfx post=crt unavailable (...); using vanilla
 *                       output" and plays on with the vanilla presenter; when it works, "r3: gfx post=crt
 *                       renderer=gpu state=ok"
 *   --renderer software|hardware   who draws the picture (default software). hardware: the display-only hardware
 *                       renderer (native/hwr.c, plan 007 E2) replays each frame's GPU command log on the graphics card;
 *                       the software GPU stays authoritative for the guest, and the recorder (gpucmd.h) runs only then.
 *                       When it cannot start, "r3: warning: gfx renderer=hardware unavailable (...); using the software
 *                       renderer"; when it works, "r3: gfx renderer=hardware state=ok". At exit a "hwr: ..." counter line.
 *   --hwr-compare F     (windowed, --renderer hardware) every K-th presented frame (--hwr-compare-every K, default 30)
 *                       compares the hardware display rect with the software picture as 15-bit words: F gets
 *                       "frame F rect WxH differ D maxdelta M" per check and the summary "hwr compare: N frames, P
 *                       pixels, D differ (x.xxx%), worst frame F" (also on stderr); the first 3 differing frames are
 *                       dumped beside F as <F minus extension>_<frame>_hw.ppm / _sw.ppm. TEST ONLY env TOF_HWR_FAULT=blend
 *                       swaps blend modes 0 and 1 in the shader; TOF_HWR_FAIL_INIT=1 makes the renderer fail to start.
 *   --hd-census F --hd-model DIR   (windowed, --renderer hardware) hit-rate census of plan 007 item 3.2: for every textured
 *                       draw of a presented frame the page (tpage, clut) is keyed (native/hdkey.c) on gpu_vram at frame end and
 *                       looked up in DIR/keys.txt (written by py -3.14 -m tools.upscale keys --model NAME beside keys.json).
 *                       F gets "frame N pages P hit H draws D drawhit DH" per frame, then the summary "hd census: N frames,
 *                       page-hit x%, draw-hit y%, distinct pages Q, distinct hit K" and the 20 most-drawn misses (also on
 *                       stderr). Frame-end keying is an approximation. Not --headless: the recorder runs only while the
 *                       hardware renderer consumes the log.
 *   --res-scale 1..9|auto   the hardware renderer's internal resolution (anything but 1 needs --renderer hardware,
 *                       refused otherwise). auto = the output height / 240 (2160p: 9), followed on window resizes. A scale
 *                       the GPU cannot create falls back to the largest it can ("hwr: internal scale ..."); the state=ok
 *                       line and gfx.json res_active say which is in use. Above 1x dithering is off.
 *   --pgxp on|off       E4: sub-pixel vertex positions from the GTE (display-only, needs --renderer hardware)
 *   --widescreen on|off   16:9: more of the scene at both sides, the interface in proportion (needs --renderer hardware; turns PGXP on). The
 *                       game sees the changed projection (rt.h rt_wide), so a replay needs the same setting as its
 *                       recording; --headless accepts it without the hardware renderer for that.
 *   --hd-textures off|MODEL   (plan 007 E5; needs --renderer hardware, refused otherwise) every textured draw whose page
 *                       (tpage, clut) has an HD replacement in MODEL samples it (native/hdtex.c, hdtex.h). MODEL is a
 *                       directory name under assets/textures/hd (looked up from the working directory, else from the
 *                       repo two levels above r3.exe) or a path; it must hold keys.txt (else refused, exit 2) and keys.json.
 *                       "r3: gfx hd_textures=MODEL state=ok" when it runs, else a warning and the original textures;
 *                       gfx.json hd_active says which. At exit an "hd: ..." counter line. TEST ONLY env TOF_HD_SYNC=1 loads
 *                       synchronously; TOF_HD_BUDGET_MB=N sets the GPU memory budget (default 1024).
 *   --hd-dump-misses DIR   (with --hd-textures MODEL) every distinct page whose key is not in MODEL is written once as
 *                       DIR/<key>.png, and DIR/misses.txt lists "key tpage clut first_frame draws" at exit; ingest them with
 *                       py -3.14 -m tools.upscale collect --misses DIR, then run and keys.
 *   --gfx-profile F     ini lines "key = value" (preset, post, renderer, res_scale, pgxp, widescreen, hd_textures), # comments; an unknown
 *                       key or bad value is refused with file:line. Order: vanilla <- preset <- profile <- CLI flags
 *   --launcher          pad/keyboard menu in the window before the game boots (not with --headless or --input);
 *                       --gfx-save F writes the chosen settings to F in the profile format when Start is pressed
 *   --launch-options F  with --launcher: the Start row offers where to start. F is UTF-8 text, one `id<TAB>label` per line
 *                       (1..8 lines; id continue|rue|mint|resume-rue|resume-mint; label 1..30 printable ASCII); Left/Right
 *                       on the Start row cycle them. A bad file is refused (exit 2) with file:line. Alone, Start boots as usual.
 *   --launch-choice F   with --launch-options: on Start, saves --gfx-save / --assist-save as usual, writes F as
 *                       "choice=<id>\ndev_mode=on|off\n" and exits 0 WITHOUT booting (a caller then starts that session).
 *                       Quit / Esc / closing the window writes nothing. TEST ONLY env: TOF_LAUNCHER_AUTOCHOICE=<id>.
 *   --mods-options F    with --launcher: Triangle opens the Mods screen (gfx.h GfxMods; plan 011 D14) listing F's scene
 *                       projects in load order; a bad file is refused (exit 2) with file:line. --mods-save F2 writes the
 *                       enabled names there on Start (tools/live composes them into --override recipes). TEST ONLY env:
 *                       TOF_LAUNCHER_AUTOMODS=a,b.
 *   --launcher-return F  enables the quick menu's "Return to launcher" row (two presses; "Are you sure? Unsaved progress will be
 *                       lost."). Choosing it writes F ("return\n") and quits as a normal exit; tools/live then reopens the launcher.
 *   --mods-id TEXT      the mods this run serves (at most 200 printable ASCII; default none): a quick-menu slot save
 *                       writes it to slotK.mods, and loading a state whose .mods names other mods warns
 *                       ("r3: warning: ... was saved with mods [A]; this run has [B]"; windowed, the quick menu says so)
 *                       and loads anyway
 *   --tracks FILE       the quick menu's Music list reads this tracks.json (docs/AUDIO.md; default
 *                       <exe dir>\..\audio\tracks.json, which tools/audio_scan.py tracks writes)
 *   --gfx-fault vram-poke   TEST ONLY (needs --post crt or crt-flat): the post stage writes gpu_vram once per presented frame,
 *                       so a gate can prove its state-equivalence check catches a write
 * GPU command recorder (gpucmd.h, plan 007 item 1.1; opt-in, allowed with --headless, needs drawing, so not --no-draw):
 *   --gpucmd-verify     record every VRAM-changing operation, and at each VSync replay the frame's log onto a shadow
 *                       copy of VRAM and compare it with the real VRAM (the log is complete when they are equal). A
 *                       difference prints "gpucmd verify: MISMATCH frame F at (x,y) got XXXX want YYYY (N pixels
 *                       differ)" and exits 4; at exit "gpucmd verify: F frames, C commands, R resyncs, O overflows,
 *                       M mismatches". The game's VRAM and gpu_state are left exactly as they were. TEST ONLY env
 *                       TOF_GPUCMD_FAULT=drop-poly (or drop-fill): the recorder skips polygons (fills), so verify must fail.
 *                       Not with --renderer hardware (both consume the log).
 *   Non-vanilla graphics options with --headless are refused (exit 2). With --live, DIR/gfx.json records what was
 *   asked and what the presenter ended up with.
 * Platforming assist (E6, assist.h; opt-in, default off; unlike the graphics options it changes guest state):
 *   --assist on|off     jump buffering and coyote time for the player (allowed with --headless)
 *   --atelier-skip on|off  serve mod M-001 (<exe dir>\mods\m001.tofovr, built by tools/playtest_build.ps1): a blue
 *                       Poppul Purrel by the Atelier door offers to skip the games (plan 010 D12). Registered after
 *                       the --override recipes; missing or refused: "r3: warning: override PATH unavailable (...)"
 *                       and the game plays vanilla
 *   --maya on|off       Maya as a third slot on the title's New Game select screen (maya.h): the title script file is
 *                       patched from the disc at startup ("r3: maya title served ..."; an unexpected disc prints
 *                       "r3: warning: maya unavailable (...)" and plays vanilla). Confirming Maya plays Mint's story
 *                       with Maya's model (models.h, assist.csv hook modelchar; "r3: maya player applied at frame N")
 *   --rue-costume a|b|ask|christmas  Rue's costume (costume.c): b dresses Rue (id 0) in the hatless Rue model the game uses in its
 *                       late scenes (id 5) with his own moves ("r3: costume rue b applied at frame N"); a is his own
 *                       model; ask asks "Costume A / Costume B" on confirming Rue on the select screen (maya.c
 *                       serves the title recipe "rue", or "maya_rue" with --maya on; costume.c takes the choice);
 *                       christmas is his own model in a Santa outfit (dress.h; "r3: costume christmas rue applied at
 *                       frame N"), baked from the disc into <exe dir>\mods by tools/model/festive.py
 *   --mint-costume a|christmas  the same for Mint
 *   --air-form on|off   Rue can open the form menu (hold Square) while he jumps or falls, and changes there; he drops
 *                       straight down meanwhile (assist.h assist_formmenu; launcher row "Mid-air transform")
 *   --override PATH     serve the archive files a `tofovr 1` recipe patches (override.h; tools/override.py writes
 *                       them; repeatable, up to 16): "r3: override layout: N file(s), +S sector(s) (...)"; a bad
 *                       recipe, another disc or a file already served prints "r3: warning: override PATH
 *                       unavailable (...)" and serves none of that recipe. Off by default; no launcher row yet.
 *   --assist-profile F  ini lines "key = value" (assist, atelier_skip, maya, rue_costume, coyote_ticks,
 *                       buffer_ticks, air_form; ticks 0..15), # comments; an unknown key, bad value or out-of-range count is refused (exit 2). Order: defaults <- profile
 *                       <- --assist.
 *   --assist-save F     with --launcher: writes the launcher's chosen assist options (rows "Platform assist" and "Skip
 *                       Atelier games"; the choice applies to this run) to F in that profile format when Start is pressed.
 *                       With --live, DIR/assist.json records the resolved settings.
 * Dialogue conveniences (F-DIALOG, dialog.h; opt-in, default off; profile keys text_speed, dialog_auto, auto_delay,
 * cutscene_skip in the --assist-profile file):
 *   --text-speed normal|fast|instant   characters per tick of messages not timed with the scene
 *   --dialog-auto off|seen|full        seen: press Cross for already-read messages; full: also unread ones after
 *                       --auto-delay N video frames (0..600, default 90). Never in a choice. Live SDL input only (and
 *                       after the --handoff-at frame): a --record file holds the presses, a replay gets none
 *   --cutscene-skip on|off   Start in a cutscene opens a skip prompt (qmenu_skip_prompt); a skip runs unpaced and
 *                       unpresented, audio paused, until control returns ("r3: cutscene skip from/ended at frame N")
 *   --seen F            the read-message history (dialog.h format); default tof-seen.bin beside --assist-profile (or
 *                       --assist-save), else memory only
 *   TOF_DIALOG_SCRIPTED=1     TEST ONLY (env): injection and the prompt also under --input
 *   TOF_DIALOG_AUTOSKIP=<frame>  TEST ONLY (env): begin a skip, without the prompt, at the first cutscene frame >= it
 * Quick menu (qmenu.h, Q0; windowed live play): L3+R3 held ~1 s (with --pad-quit) or Tab opens an in-window menu and pauses the
 * game; the HANG deadline and the audio are held off while it is open. Never recorded, never changes guest state.
 *   TOF_QMENU_AUTO=<frame>:<ms>   TEST ONLY (env): open it at guest video frame <frame>, Resume after <ms> ms;
 *   TOF_QMENU_AUTO_ACTION=mark|quit|save:K|load:K|load:auto   TEST ONLY: pick that row (slot K) instead of Resume.
 * Save states (plan 002 S4, docs/SAVESTATES.md). A state belongs to its disc; an older build's state loads (migrated,
 * plan 005), a newer version's or another disc's is refused.
 *   --state-dir DIR     the quick menu's Save/Load rows use QMENU_SLOTS slots in DIR (slot<K>.state and a thumbnail
 *                       slot<K>.ppm). A load never touches the memory card: the game goes on with the card as it is now.
 *   --autosave-secs N   with --live: every N s of play (N * 60 video frames) a state into the live dir (the newest
 *                       --autosave-keep N, default AUTOSAVE_KEEP, are kept), for repro and resume-crash. A frame where saving is refused is retried.
 *                       The state is taken in memory and written by a thread of its own (a stalled disk held the main
 *                       thread past the HANG deadline once in a gate run); while one is being written the next waits.
 *   --auto-state FILE   the player's autosave: every --auto-state-secs N (default 60) of play a state over FILE, one file
 *                       (frames without a player character, as on the title screen, do not count),
 *                       taken and written as --autosave-secs does, with its .mods beside it. Works without --live and
 *                       beside --autosave-secs. With --state-dir the quick menu's Load list has it as "Auto"; the Save
 *                       list does not.
 *   --load-state-at N F TEST ONLY: at video frame N, load F in this process (as the menu's Load does).
 *   With --live, every save and load is recorded: DIR/savestates.txt gets one line per save, autosave and load
 *   ("<kind> n=<n> frame=<f> state=<copy> card=<copy> src=<file>"; copies of the state and of card 1 at that moment
 *   are kept in DIR), and a load starts a new segment in the --record file ("#load <copy> frame=<f>", input.h).
 * Pacing: a VSync call that advanced video frames by n presents once and then waits until
 * n * CYCLES_PER_FRAME / 33868800 s (sound.h; 1/59.817 s per frame, the guest clock that the
 * audio is rendered against) of wall-clock time have passed since the previous deadline. The guest never reads the
 * clock, so two headless runs produce identical files. Exit codes: 0 ok, 2 usage/setup,
 * 3 rt_abort (also without --live), 4 boot_run: main returned, 7 unhandled exception (--live),
 * 8 hang (--live), the last two chosen not to collide with boot_run's 4 and 5,
 * 6 the window could not be created (the message is "r3: cannot open window"), 77 this PC is not the one that built
 * r3.exe (lock.h; checked before the command line is read). */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <SDL3/SDL.h>
#include <direct.h>
#include <io.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "assist.h"
#include "boot.h"
#include "dialog.h"
#include "dress.h"
#include "gameui.h"
#include "preview.h"
#include "gp0.h"
#include "gpucmd.h"
#include "pgxp.h"
#include "hdkey.h"
#include "gfx.h"
#include "hwr.h"
#include "input.h"
#include "live.h"
#include "lock.h"
#include "maya.h"
#include "override.h"
#include "present.h"
#include "qmenu.h"
#include "rip.h"
#include "savestate.h"
#include "sound.h"
#include "spu.h"

/* rt.c: hand the per-line flushed logs to a writer thread. Declared here, not in rtx.h: headers are part
 * of the decomp cache key. */
void rt_io_async(int on);
void cd_preload(int on); /* cd.c; declared where used (headers are in the decomp cache key) */
void rt_io_line(FILE *f, const char *s, size_t n);
void rt_io_drain(void);

#define MAX_AT 64
static unsigned at[MAX_AT];
static int at_done[MAX_AT];
static int n_at;
static unsigned rip_at[MAX_AT];
static int n_rip;
static unsigned vat[MAX_AT];  /* --video-at: dump by video frame (menus with their own VSync loop) */
static int vat_done[MAX_AT];
static int n_vat;
static unsigned video_stop;   /* --video-stop: finish at this video frame (0 = off) */
static int headless;
static const char *dump_dir;
static u32 prev_frame;
static Uint64 deadline;
static int live_on;                /* --live given */
static int ff;                     /* windowed fast-forward to --handoff-at: no presenting, no pacing */
static unsigned ff_n;
static unsigned handoff_at;        /* --handoff-at (0 = off) */
static const char *handoff_input;  /* --handoff-input */
static int handoff_prompt;         /* --handoff-prompt: pause at the handoff until a press (launcher.c) */
static Uint64 ff_t0, ff_drawn;     /* fast-forward start and last progress screen (SDL_GetTicks ms) */
static int handed;
static InputProvider prov_script, prov_live;

/* The pad provider while --handoff-at is set: the script before the handoff frame, the live one after.
 * The decision is made here, per frame, because pad_vsync asks for frame N before on_frame sees it. The
 * recorder (opened after this is installed) wraps this function, so it records both parts as one script. */
static void switch_provider(u32 frame, int port, PadInput *in) {
    if (!handed && frame >= handoff_at) {
        handed = 1;
        dialog_set_live(1); /* F-DIALOG: from here the pad is the player's; the replayed part already holds its presses */
        /* Script handoff: swap the steps the script provider reads (input_script_open keeps a recorder
         * wrapped around it). SDL handoff: prov_live is the SDL provider, opened at startup. */
        if (handoff_input) {
            /* input_script_open also re-points input_provider at the reader; keep the wrappers above this
             * function (--pad-quit, the recorder) in place: prov_live reads the swapped steps either way. */
            InputProvider keep = input_provider;
            if (input_script_open(handoff_input)) rt_abort("r3: cannot open the handoff input %s", handoff_input);
            input_provider = keep;
        }
    }
    (handed ? prov_live : prov_script)(frame, port, in);
}

static void dump_named(const char *tag, unsigned n);

static void dump_at(unsigned n) { dump_named("", n); }

static void dump_named(const char *tag, unsigned n) {
    char path[1024];
    FILE *f;
    if (*tag) { /* video-frame dump: the screen only */
        snprintf(path, sizeof path, "%s/frame_%s%u.ppm", dump_dir, tag, n);
        if (present_dump_ppm(path)) fprintf(stderr, "r3: no frame at %s%u (display off or %s unwritable)\n", tag, n, path);
        return;
    }
    snprintf(path, sizeof path, "%s/frame_%u.ppm", dump_dir, n);
    if (present_dump_ppm(path)) fprintf(stderr, "r3: no frame at %u (display off or %s unwritable)\n", n, path);
    snprintf(path, sizeof path, "%s/vram_%u.ppm", dump_dir, n);
    if (gpu_dump_vram_ppm(path)) fprintf(stderr, "r3: cannot write %s\n", path);
    snprintf(path, sizeof path, "%s/vram_%u.bin", dump_dir, n);
    f = fopen(path, "wb");
    if (!f || fwrite(gpu_vram, 2, GPU_VRAM_W * GPU_VRAM_H, f) != GPU_VRAM_W * GPU_VRAM_H)
        fprintf(stderr, "r3: cannot write %s\n", path);
    if (f) fclose(f);
}

static void add_at(unsigned n) {
    for (int i = 0; i < n_at; i++)
        if (at[i] == n) return;
    at[n_at++] = n;
}

/* --pad-quit: wraps the provider in effect (recorder included) and counts how long L1+R1+L2 stay held
 * (R2 may be held too). Not SELECT+START: the G Cloud takes it for a screenshot. Not all four shoulders:
 * over Steam Link R2 drops out while L1+R1+L2 are held (live session 20261114-130511, two 7-9 s holds). */
#define PAD_QUIT_FRAMES 180u
#define PAD_QUIT_MASK (PAD_L1 | PAD_R1 | PAD_L2)
#define QMENU_MASK (PAD_L3 | PAD_R3) /* held QMENU_OPEN_FRAMES (qmenu.h) opens the quick menu (the handheld has no keyboard) */
static InputProvider prov_inner;
static u32 quit_since;
static int quit_held;
static int pad_quit_now;
static u32 qmenu_since;
static int qmenu_held, qmenu_sent;
static int qmenu_want;             /* the combo completed: on_frame opens the menu at this frame boundary */

static void pad_quit_watch(u32 frame, int port, PadInput *in) {
    prov_inner(frame, port, in);
    /* Only live input counts: a resume's fast-forward replays the old session, quit and menu holds included. Gated on
     * the handoff having happened, not on the frame: a load can take a resumed session back before handoff_at. */
    if (port != 0 || (handoff_at && !handed)) return;
    if (in->connected && (in->buttons & PAD_QUIT_MASK) == PAD_QUIT_MASK) {
        if (!quit_held) {
            quit_held = 1;
            quit_since = frame;
        } else if (frame - quit_since >= PAD_QUIT_FRAMES) pad_quit_now = 1;
        present_set_quit_hold((int)(frame - quit_since), (int)PAD_QUIT_FRAMES); /* on-screen countdown; presenter-only */
    } else {
        quit_held = 0;
        present_set_quit_hold(-1, (int)PAD_QUIT_FRAMES);
    }
    if (in->connected && (in->buttons & QMENU_MASK) == QMENU_MASK) {
        if (!qmenu_held) {
            qmenu_held = 1;
            qmenu_sent = 0;
            qmenu_since = frame;
        } else if (!qmenu_sent && frame - qmenu_since >= QMENU_OPEN_FRAMES) {
            qmenu_sent = 1;
            qmenu_want = 1;
        }
    } else qmenu_held = 0;
}

/* Esc / window closed (and --fault-at markquit): a pending F12 mark is written before the exit. */
static void user_quit(void) {
    if (live_on) live_quit();
    boot_finish();
}

/* --perf FILE: one CSV row per paced video frame. Rows are built into a static buffer and written every
 * PERF_FLUSH_ROWS rows (never per row: per-line flushing on the main thread is itself a stall). */
#define PERF_FLUSH_ROWS 60
static FILE *perf_f;
static char perf_buf[16384];
static size_t perf_len;
static unsigned perf_rows;
static Uint64 perf_last;                    /* us at the end of the previous row's wait (or the handoff) */
static u32 perf_polls, perf_cmds, perf_secs; /* rt_stats at the previous row */

static Uint64 perf_us(void) {
    Uint64 c = SDL_GetPerformanceCounter(), f = SDL_GetPerformanceFrequency();
    return (c / f) * 1000000ull + (c % f) * 1000000ull / f;
}

/* Through rt_io_line: with the writer thread on (windowed / --live) a stalled disk cannot block the main thread here
 * (live HANG 2026-11-20, session 20261120-215340: main thread in NtWriteFile for 30 s on a busy F:). */
static void perf_flush(void) {
    if (perf_f && perf_len) rt_io_line(perf_f, perf_buf, perf_len);
    perf_len = 0;
}

static void perf_close(void) {
    perf_flush();
    rt_io_drain(); /* never fclose a FILE the writer thread may still be writing */
    if (perf_f) fclose(perf_f);
    perf_f = 0;
}

static void perf_put(const char *s, int n) {
    if (n <= 0) return;
    if (perf_len + (size_t)n > sizeof perf_buf) perf_flush();
    memcpy(perf_buf + perf_len, s, (size_t)n);
    perf_len += (size_t)n;
}

static void perf_row(u32 frame, unsigned mainloop, u32 adv, Uint64 guest, Uint64 present, Uint64 wait, Uint64 late) {
    char line[256];
    int n = snprintf(line, sizeof line, "%u,%u,%u,%llu,%llu,%llu,%llu,%u,%u,%u\n", (unsigned)frame, mainloop, (unsigned)adv,
                     (unsigned long long)guest, (unsigned long long)present, (unsigned long long)wait,
                     (unsigned long long)late, (unsigned)(rt_stats.polls - perf_polls), (unsigned)(rt_stats.commands - perf_cmds),
                     (unsigned)(rt_stats.sectors - perf_secs));
    perf_polls = rt_stats.polls;
    perf_cmds = rt_stats.commands;
    perf_secs = rt_stats.sectors;
    perf_put(line, n);
    if (++perf_rows % PERF_FLUSH_ROWS == 0) perf_flush();
}

/* ---- save states (plan 002 S4) ---- */
/* Autosaves kept: the newest 6, 3 minutes at 30 s (plan 006 D4; the cost is 3.76 MB each on disk). Set by
 * --autosave-keep up to AUTOSAVE_KEEP_MAX; the gates pass 3 to exercise pruning with few autosaves. */
#define AUTOSAVE_KEEP 6
#define AUTOSAVE_KEEP_MAX 32
#define THUMB_W 160
#define THUMB_H 120
static const char *state_dir;          /* --state-dir */
/* Mods (plan 011 D14, item 5.5): --mods-options F gives the launcher's Mods screen its list, --mods-save F gets the
 * enabled names after Start, --mods-id TEXT names the mods this run serves (tools/live passes it with the --override
 * recipes it composed). A slot save writes the id beside the state (slotK.mods); a load whose state has such a file
 * with another id warns (the save may not play right under other mods), and loads anyway. */
static const char *mods_options, *mods_save, *mods_id = "";
static const char *launcher_return; /* --launcher-return F (see the header) */
static GfxMods mods_list;

/* <state path> with ".state" replaced by ".mods" (or ".mods" appended). */
static void mods_sidecar(const char *state, char *out, size_t n) {
    size_t len = strlen(state);
    if (len > 6 && !strcmp(state + len - 6, ".state")) snprintf(out, n, "%.*s.mods", (int)(len - 6), state);
    else snprintf(out, n, "%s.mods", state);
}

static void mods_record(const char *state) {
    char p[1200];
    FILE *f;
    mods_sidecar(state, p, sizeof p);
    f = fopen(p, "wb");
    if (!f || fprintf(f, "%s\n", mods_id) < 0 || fclose(f)) fprintf(stderr, "r3: warning: cannot write %s\n", p);
}

/* 1 when the state at path has a mods record naming other mods than this run's (copied to saved); 0 when it matches
 * or has none (a state from before mods, or a session copy: unknown, so no warning). */
static int mods_differ(const char *state, char *saved, size_t n) {
    char p[1200];
    FILE *f;
    mods_sidecar(state, p, sizeof p);
    f = fopen(p, "rb");
    if (!f) return 0;
    if (!fgets(saved, (int)n, f)) saved[0] = 0;
    fclose(f);
    saved[strcspn(saved, "\r\n")] = 0;
    return strcmp(saved, mods_id) != 0;
}
static const char *live_path;          /* --live DIR (the session's records and copies) */
static const char *card1_path;         /* --card1: copied beside each recorded state */
static unsigned autosave_frames;       /* --autosave-secs * 60 (0 = off) */
static u32 autosave_next;              /* video frame of the next autosave */
static const char *auto_file;          /* --auto-state */
static unsigned auto_file_frames = 60u * 60u; /* --auto-state-secs * 60 */
static u32 auto_file_next;             /* video frame of the next write of auto_file */
static u32 auto_file_seen;             /* video frame up to which auto_file_next is right */
static unsigned autosave_keep = AUTOSAVE_KEEP; /* --autosave-keep */
static unsigned auto_n[AUTOSAVE_KEEP_MAX]; /* copy numbers of the kept autosaves, newest last (0 = none) */
static unsigned load_at;               /* --load-state-at (0 = off) */
static const char *load_at_path;
static unsigned copies;                /* copy numbers in the live dir */
static const char *loading;            /* the state being loaded (--load-state, load_now): on_load records it */
static int loading_in_process;         /* load_now's: replaces a running game, so on_load notes it in events.txt */
static u32 last_frame_seen;            /* for the menu's save hook */

static void slot_path(int k, const char *ext, char *out, size_t n) { snprintf(out, n, "%s/slot%d.%s", state_dir, k + 1, ext); }

static void autosave_restart(u32 frame) { /* the game (re)starts at frame: the next autosaves are a whole interval on */
    autosave_next = frame + autosave_frames;
    auto_file_next = frame + auto_file_frames;
    auto_file_seen = frame;
}

static CRITICAL_SECTION records_lock; /* savestates.txt is appended by the main thread and the autosave thread */

/* card_kept: a copy of card 1 was written as state-<n>.mcd; otherwise the line says card=- (a replay of it can only
 * start from start.mcd) */
static void record_line(const char *kind, unsigned n, u32 frame, const char *src, int card_kept) {
    char path[1100], line[1400];
    FILE *f;
    char card[32] = "-";
    if (card_kept) snprintf(card, sizeof card, "state-%u.mcd", n);
    snprintf(line, sizeof line, "%s n=%u frame=%u state=state-%u.state card=%s src=%s\n", kind, n, (unsigned)frame, n, card, src);
    snprintf(path, sizeof path, "%s/savestates.txt", live_path);
    EnterCriticalSection(&records_lock);
    if (!(f = fopen(path, "ab")) || fputs(line, f) < 0 || fclose(f)) fprintf(stderr, "r3: warning: cannot write %s\n", path);
    LeaveCriticalSection(&records_lock);
}

/* --live: copy card 1 as it is now to state-<n>.mcd. 1 if the copy was written (record_line's card_kept). */
static int keep_card(unsigned n) {
    char cd[1100];
    if (!card1_path) return 0;
    snprintf(cd, sizeof cd, "%s/state-%u.mcd", live_path, n);
    if (CopyFileA(card1_path, cd, FALSE)) return 1;
    fprintf(stderr, "r3: warning: cannot copy the card to %s\n", cd);
    return 0;
}

/* --live: keep a copy of the state file and of card 1 as it is now in the live dir, and add the savestates.txt line.
 * Returns the copy number (0 = no --live). kind: save, load. */
static unsigned record_state(const char *kind, const char *state, u32 frame) {
    char st[1100];
    unsigned n;
    if (!live_path) return 0;
    n = ++copies;
    snprintf(st, sizeof st, "%s/state-%u.state", live_path, n);
    if (!CopyFileA(state, st, FALSE)) fprintf(stderr, "r3: warning: cannot keep %s as %s\n", state, st);
    record_line(kind, n, frame, state, keep_card(n));
    return n;
}

/* The video picture as a THUMB_W x THUMB_H binary PPM (nearest pixel). */
static void write_thumb(const char *path) {
    static u8 px[1024 * 512 * 3], th[THUMB_W * THUMB_H * 3];
    s32 w, h;
    FILE *f;
    if (present_capture(px, sizeof px, &w, &h) < 0 || w <= 0 || h <= 0) {
        remove(path);
        return;
    }
    for (int y = 0; y < THUMB_H; y++)
        for (int x = 0; x < THUMB_W; x++)
            memcpy(th + (y * THUMB_W + x) * 3, px + ((y * h / THUMB_H) * w + x * w / THUMB_W) * 3, 3);
    if (!(f = fopen(path, "wb")) || fprintf(f, "P6\n%d %d\n255\n", THUMB_W, THUMB_H) < 0 ||
        fwrite(th, 1, sizeof th, f) != sizeof th || fclose(f))
        fprintf(stderr, "r3: warning: cannot write %s\n", path);
}

static int autosave_settle(void);

/* The state file behind row k of the quick menu's Load list. */
static void load_path(int k, char *out, size_t n) {
    if (k == QMENU_AUTO) snprintf(out, n, "%s", auto_file);
    else slot_path(k, "state", out, n);
}

static int slot_describe(int k, char *buf, size_t n) {
    char path[1100], why[256];
    u32 frame = 0;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    SYSTEMTIME ut, lt;
    unsigned secs;
    SsClass c;
    load_path(k, path, sizeof path);
    if (k == QMENU_AUTO && autosave_settle()) { /* reading it now would stop the writer's rename */
        snprintf(buf, n, "being written");
        return 0;
    }
    if (!GetFileAttributesExA(path, GetFileExInfoStandard, &fa)) {
        snprintf(buf, n, "empty");
        return 2;
    }
    /* The label comes from the class (plan 005 D6), never from the reason's wording. Only LOADABLE and
     * LOADABLE_MIGRATED (an older build's state, migrated on load) can be selected. */
    c = boot_state_class(path, &frame, why, sizeof why);
    if (c == SS_NEWER) { snprintf(buf, n, "newer version"); return 0; }
    if (c == SS_OTHER_DISC) { snprintf(buf, n, "other disc"); return 0; }
    if (c != SS_LOADABLE && c != SS_LOADABLE_MIGRATED) { snprintf(buf, n, "unreadable"); return 0; }
    FileTimeToSystemTime(&fa.ftLastWriteTime, &ut);
    SystemTimeToTzSpecificLocalTime(NULL, &ut, &lt);
    secs = (unsigned)((unsigned long long)frame * CYCLES_PER_FRAME / 33868800ull); /* since power-on */
    if (c == SS_LOADABLE_MIGRATED) /* the F-UI row has no room for the time since power-on as well */
        snprintf(buf, n, "%02u-%02u %02u:%02u (older)", lt.wMonth, lt.wDay, lt.wHour, lt.wMinute);
    else
        snprintf(buf, n, "%02u-%02u %02u:%02u  %u:%02u:%02u", lt.wMonth, lt.wDay, lt.wHour, lt.wMinute, secs / 3600u,
                 secs % 3600u / 60, secs % 60u);
    return 1;
}

/* The picture is how the player tells the slots apart, so it must never belong to another save. The new state and
 * picture are written beside the slot first (a refused save leaves the slot as it was); then the old picture goes, the
 * state is renamed in, and the new picture after it. A crash in between leaves a slot without a picture, never with
 * the wrong one. */
static const char *slot_save(int k) {
    char path[1100], fresh[1100], ppm[1100], ppm_new[1100], why[300];
    const char *r;
    _mkdir(state_dir);
    slot_path(k, "state", path, sizeof path);
    slot_path(k, "new.state", fresh, sizeof fresh);
    slot_path(k, "ppm", ppm, sizeof ppm);
    slot_path(k, "new.ppm", ppm_new, sizeof ppm_new);
    if ((r = boot_save_state(fresh, why, sizeof why))) {
        fprintf(stderr, "r3: cannot save slot %d at frame %u: %s\n", k + 1, (unsigned)last_frame_seen, r);
        return "Can't save at this moment.";
    }
    write_thumb(ppm_new); /* none if the display is off */
    remove(ppm);
    if (!MoveFileExA(fresh, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        fprintf(stderr, "r3: cannot save slot %d: cannot rename %s (error %lu)\n", k + 1, fresh, GetLastError());
        remove(fresh);
        remove(ppm_new);
        return "Can't save at this moment.";
    }
    if (GetFileAttributesA(ppm_new) != INVALID_FILE_ATTRIBUTES && !MoveFileExA(ppm_new, ppm, MOVEFILE_REPLACE_EXISTING))
        fprintf(stderr, "r3: warning: cannot rename %s\n", ppm_new);
    mods_record(path);
    record_state("save", path, last_frame_seen);
    return NULL;
}

static const char *slot_thumb(int k) {
    static char path[1100];
    if (k == QMENU_AUTO) return NULL;
    slot_path(k, "ppm", path, sizeof path);
    return path;
}

static QmenuSlots slot_hooks = {slot_describe, slot_save, slot_thumb, 0}; /* has_auto: set with --auto-state */

/* A load was refused (here, or rolled back after the unwind): the reason goes to the quick menu, which qmenu_poll opens
 * at the next frame-advancing VSync to show it (windowed; headless it is only in r3.log). */
static int notice_open;

static void load_notice(const char *why) {
    char msg[200];
    snprintf(msg, sizeof msg, "Can't load this save: %s", why);
    qmenu_notice(msg);
    notice_open = 1;
}

/* Replace the running game with the state at path (the menu's Load, --load-state-at). Returns only if refused. The file
 * is read and checked once (boot_load_prepare), which also takes the undo state a refused load goes back to. */
static void load_now(const char *path) {
    char err[256];
    u32 frame;
    if (rt_in_callback()) { /* the hook does not run in one; refuse rather than unwind through it */
        fprintf(stderr, "r3: cannot load %s inside a guest callback\n", path);
        load_notice("the game is busy, try again");
        return;
    }
    if (auto_file) { /* path may be auto_file: the writer must be done with it before it is read */
        int busy;
        live_pause(1);
        busy = autosave_settle();
        live_pause(0);
        if (busy) {
            fprintf(stderr, "r3: cannot load %s: an autosave is still being written\n", path);
            load_notice("an autosave is being written, try again");
            return;
        }
    }
    if (boot_load_prepare(path, &frame, err, sizeof err)) {
        fprintf(stderr, "r3: state %s refused: %s\n", path, err);
        load_notice(err);
        return;
    }
    loading = path;
    loading_in_process = 1;
    fprintf(stderr, "r3: loading %s (frame %u)\n", path, (unsigned)frame);
    live_pause(1); /* the load and on_load's copies are file work: the HANG watchdog stands down until on_load ends */
    boot_load_state();
}

/* --autosave-secs (rolling copies in the live dir) and --auto-state (one file, written over): due at a frame-advancing
 * VSync; a refused frame is retried at the next one. When both are due one state serves both. The main thread takes
 * the state and the card image in memory; autosave_thread writes them (tmp file, then rename) and, only once the state
 * is whole on disk, adds the savestates.txt line and drops the oldest kept autosave (a failed write keeps every good
 * one). One at a time: while one is written the next waits, up to AUTOSAVE_WAIT_MS, then tries again a frame later
 * (a stalled disk must not stop the game). */
#define AUTOSAVE_WAIT_MS 2000u
/* The state and card bytes live in buffers kept for the whole run (plan 006 P1: a fresh 4 MB buffer per autosave cost
 * the main thread its page faults and realloc copies). One job at a time (auto_busy), so the main thread refills them
 * only after the writer is done with them. */
static void *auto_state;
static size_t auto_state_cap;
static u8 auto_cards[2 * 131072]; /* card_images_take: slot 1's image first */
typedef struct AutoJob {
    void *state, *card; /* auto_state and auto_cards: not the thread's to free */
    size_t state_len, card_len;
    const char *file; /* --auto-state's file; NULL = not due */
    unsigned n; /* copy number of the rolling autosave; 0 = not due */
    u32 frame;
} AutoJob;
static volatile LONG auto_busy;

/* Wait up to AUTOSAVE_WAIT_MS for the autosave being written. Returns 1 if it is still being written. */
static int autosave_settle(void) {
    Uint64 t0 = SDL_GetTicks();
    while (auto_busy && SDL_GetTicks() - t0 < AUTOSAVE_WAIT_MS) Sleep(1);
    return auto_busy != 0;
}

static int write_whole(const char *path, const void *p, size_t n) {
    char tmp[1200];
    FILE *f;
    int bad;
    snprintf(tmp, sizeof tmp, "%s.tmp", path);
    bad = !(f = fopen(tmp, "wb")) || fwrite(p, 1, n, f) != n || fflush(f) || _commit(_fileno(f)); /* on disk first */
    if (f && fclose(f)) bad = 1;
    if (bad || !MoveFileExA(tmp, path, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH)) {
        remove(tmp);
        return -1;
    }
    return 0;
}

static void write_copy(const AutoJob *j) {
    char path[1100];
    int card_kept = 0;
    snprintf(path, sizeof path, "%s/state-%u.mcd", live_path, j->n);
    if (j->card && !(card_kept = !write_whole(path, j->card, j->card_len)))
        fprintf(stderr, "r3: warning: cannot write %s\n", path);
    snprintf(path, sizeof path, "%s/state-%u.state", live_path, j->n);
    if (write_whole(path, j->state, j->state_len)) {
        fprintf(stderr, "r3: warning: cannot write %s (the kept autosaves stay)\n", path);
        snprintf(path, sizeof path, "%s/state-%u.mcd", live_path, j->n);
        if (card_kept) remove(path);
    } else {
        unsigned drop = auto_n[AUTOSAVE_KEEP_MAX - autosave_keep]; /* auto_n is this thread's: the main thread starts no job while one runs */
        record_line("auto", j->n, j->frame, "-", card_kept); /* only once the file is whole */
        memmove(auto_n, auto_n + 1, sizeof auto_n - sizeof auto_n[0]);
        auto_n[AUTOSAVE_KEEP_MAX - 1] = j->n;
        if (drop) {
            snprintf(path, sizeof path, "%s/state-%u.state", live_path, drop);
            remove(path);
            snprintf(path, sizeof path, "%s/state-%u.mcd", live_path, drop);
            remove(path);
        }
    }
}

static DWORD WINAPI autosave_thread(void *arg) {
    AutoJob *j = (AutoJob *)arg;
    if (j->n) write_copy(j);
    if (j->file) {
        if (write_whole(j->file, j->state, j->state_len)) fprintf(stderr, "r3: warning: cannot write %s (the last autosave stays)\n", j->file);
        else mods_record(j->file);
    }
    free(j);
    InterlockedExchange(&auto_busy, 0);
    return 0;
}

/* With --perf, each autosave logs its main-thread cost (plan 006 P1): the wait for the previous write, the state take,
 * the card read, and how many due frames refused first (refused takes are summed into refused_us). */
static unsigned auto_refused;
static Uint64 auto_refused_us;

/* us since *t0 (0 without --perf); *t0 restarts from now. */
static Uint64 perf_lap(Uint64 *t0) {
    Uint64 now, lap;
    if (!perf_f) return 0;
    now = perf_us();
    lap = now - *t0;
    *t0 = now;
    return lap;
}

static void autosave(u32 frame) {
    char why[300];
    const char *r;
    AutoJob *j;
    HANDLE h;
    Uint64 t_wait, t_take, t_card, t0;
    int copy = autosave_frames && frame >= autosave_next, file = 0;
    if (auto_file) { /* only play counts: waiting on the title screen must not replace the last session's autosave */
        int playing = player_present();
        if (!playing) auto_file_next += frame - auto_file_seen;
        auto_file_seen = frame;
        file = playing && frame >= auto_file_next;
    }
    if (!copy && !file) return;
    if (!copy && auto_busy) return; /* only the rolling copies must keep their frame: the player's game never waits */
    t0 = perf_f ? perf_us() : 0;
    if (auto_busy) { /* the last one is still being written (flushed to disk, S5 P4): wait a little, so the autosave
                        keeps its frame (the guest runs on frames, not time; the HANG watchdog stands down meanwhile) */
        static unsigned slow_logged;
        int busy;
        live_pause(1);
        busy = autosave_settle();
        live_pause(0);
        if (busy) { /* a slow or stalled disk: play on, try again at the next frame */
            if (!slow_logged++) fprintf(stderr, "r3: autosave waits at frame %u: the last one is still being written\n",
                                        (unsigned)frame);
            return;
        }
        slow_logged = 0;
    }
    if (!(j = (AutoJob *)calloc(1, sizeof *j))) return;
    t_wait = perf_lap(&t0);
    r = boot_take_state_into(&auto_state, &auto_state_cap, &j->state_len, why, sizeof why);
    j->state = auto_state;
    t_take = perf_lap(&t0);
    if (r) {
        if (copy) {
            auto_refused++;
            auto_refused_us += t_take;
        }
        /* each new reason once: an unlisted return site here is one to add to native/resume_sites.csv */
        static char last[300];
        if (strcmp(r, last)) fprintf(stderr, "r3: autosave waits at frame %u: %s\n", (unsigned)frame, r);
        snprintf(last, sizeof last, "%s", r);
        free(j);
        return;
    }
    if (file) {
        auto_file_next = frame + auto_file_frames;
        j->file = auto_file;
        fprintf(stderr, "r3: auto state %s frame=%u\n", auto_file, (unsigned)frame);
    }
    /* The card as the game sees it now: card.c's image, which it writes through to card1_path on every write (aborting
     * if it cannot), so it equals the file without a disk read here. --card1 always attaches (r3 exits if it cannot),
     * so a path means an attached card; with no file yet that is the blank, all zero image. No --card1: no card copy. */
    if (copy && card1_path) {
        if (card_images_size() > sizeof auto_cards) rt_abort("r3: autosave card buffer is smaller than both card images");
        card_images_take(auto_cards);
        j->card = auto_cards;
        j->card_len = 131072;
    }
    t_card = perf_lap(&t0);
    if (copy) {
        autosave_next = frame + autosave_frames;
        j->n = ++copies;
        j->frame = frame;
        fprintf(stderr, "r3: autosave state-%u frame=%u\n", j->n, (unsigned)frame); /* before the thread owns j */
        if (perf_f)
            fprintf(stderr, "r3: perf autosave state-%u frame=%u wait_us=%llu take_us=%llu card_us=%llu refused=%u refused_us=%llu\n",
                    j->n, (unsigned)frame, (unsigned long long)t_wait, (unsigned long long)t_take,
                    (unsigned long long)t_card, auto_refused, (unsigned long long)auto_refused_us);
        auto_refused = 0;
        auto_refused_us = 0;
    }
    InterlockedExchange(&auto_busy, 1);
    if (!(h = CreateThread(NULL, 0, autosave_thread, j, 0, NULL))) autosave_thread(j); /* no thread: write it here */
    else CloseHandle(h);
}

/* The quick menu (qmenu.c), at a video-frame boundary: L3+R3 held (pad_quit_watch), Tab, or the TEST ONLY hook. The
 * guest does not run while it is open. Windowed only; the hold is ignored headless, and during a resume's fast-forward
 * (on_frame does not call this then; pad_quit_watch ignores that stretch too). Afterwards the pacing restarts from now
 * (the menu may have taken minutes). */
static void qmenu_poll(u32 frame) {
    int tab = present_take_tab(), automatic;
    if (headless) {
        qmenu_want = notice_open = 0;
        return;
    }
    automatic = qmenu_auto_due(frame);
    if (!qmenu_want && !tab && !automatic && !notice_open) return;
    if (qmenu_want) fprintf(stderr, "r3: L3+R3 held, quick menu\n");
    qmenu_want = 0;
    qmenu_held = 0; /* the next hold has to start afresh (qmenu_run waited for the release) */
    for (;;) { /* again after a refused load: the menu shows why (qmenu_notice), the game is where it was */
        int slot = -1, r = qmenu_run(frame, live_on, state_dir ? &slot_hooks : NULL, &slot);
        notice_open = 0;
        if (r == QMENU_QUIT) user_quit();
        if (r == QMENU_LAUNCHER) {
            FILE *rf = launcher_return ? fopen(launcher_return, "wb") : NULL;
            if (rf) {
                fputs("return\n", rf);
                fclose(rf);
                user_quit();
            }
            fprintf(stderr, "r3: cannot write %s; staying in the game\n", launcher_return ? launcher_return : "(no --launcher-return)");
            qmenu_notice("Could not return to the launcher.");
            notice_open = 1;
            continue;
        }
        if (r == QMENU_LOAD) {
            static char path[1100]; /* outlives the unwind: on_load records it */
            load_path(slot, path, sizeof path);
            load_now(path); /* returns only if refused */
        }
        if (!notice_open) break;
    }
    deadline = SDL_GetTicksNS();
    if (perf_f) perf_last = perf_us(); /* the menu is not emulation time */
}

/* F-DIALOG cutscene skip (dialog.h). While dialog_skipping(), a windowed run goes unpaced and unpresented like the
 * resume fast-forward, with the audio paused; headless runs as always (only the injection and the text speed change).
 * skip_follow notices a skip starting or ending (dialog_vsync ends it) and restores pacing and audio afterwards. */
static int skip_was;
static Uint64 skip_t0;       /* wall clock (SDL_GetTicks ms) at the skip's start, for its screen */
static int skip_hero, skip_colour; /* the loading screen's runner (gameui_hero at the start) and its colour, alternating */
static unsigned skip_tail;   /* black frames still to show after a skip: VRAM holds no finished picture yet */
static unsigned autoskip_at; /* TOF_DIALOG_AUTOSKIP (TEST ONLY): begin a skip at the first cutscene frame >= this */

static void skip_follow(void) {
    int s = dialog_skipping();
    if (s == skip_was) return;
    skip_was = s;
    if (headless) return;
    if (s) { /* the skip screen's clock starts here; draw it on the first skip frame */
        skip_t0 = SDL_GetTicks();
        ff_drawn = 0;
        skip_hero = gameui_hero();
        skip_colour ^= 1;
    }
    /* Nothing is shown during a skip, and drawing is most of a frame's cost (about 85%): skip it. Uploads still run.
     * The frames drawn last are incomplete, so the first frames after the skip are shown black (skip_tail). */
    gp0_prims_off = s;
    skip_tail = s ? 0 : 3;
    audio_sdl_pause(s); /* 0 also drops what was queued during the skip */
    if (!s) {
        fprintf(stderr, "r3: cutscene skip took %llu ms\n", (unsigned long long)(SDL_GetTicks() - skip_t0));
        deadline = SDL_GetTicksNS();
        if (perf_f) perf_last = perf_us();
    }
}

/* --gpucmd-verify (gpucmd.h): at each VSync, close the frame's log, replay it onto `shadow` (the VRAM as the log
 * says it was at the previous check) and compare with the real VRAM. on_frame is the per-VSync point: boot_core's
 * on_vsync runs it with the guest between commands, after every VRAM write so far and before the next. gpu_state is
 * saved and restored around the replay. */
static int gcv_on;
static u16 *gcv_shadow, *gcv_live;
static unsigned long long gcv_mismatch;

static void gcv_report(void) {
    GcStats st = gpucmd_stats();
    printf("gpucmd verify: %u frames, %llu commands, %llu resyncs, %u overflows, %llu mismatches\n", st.frames, st.cmds,
           st.resyncs, st.overflows, gcv_mismatch);
    printf("gpucmd verify: kinds fill=%llu poly=%llu line=%llu rect=%llu copy=%llu upload=%llu raw_fill=%llu raw_upload=%llu "
           "raw_move=%llu resync=%llu\n", st.kind[GC_FILL], st.kind[GC_POLY], st.kind[GC_LINE], st.kind[GC_RECT],
           st.kind[GC_COPY], st.kind[GC_UPLOAD], st.kind[GC_RAW_FILL], st.kind[GC_RAW_UPLOAD], st.kind[GC_RAW_MOVE],
           st.kind[GC_RESYNC]);
    fflush(stdout);
}

static void gcv_frame(u32 frame) {
    const GcFrame *f;
    GpuState saved;
    const size_t bytes = sizeof(u16) * GPU_VRAM_W * GPU_VRAM_H;
    unsigned long long ndiff = 0;
    u32 first = 0;
    gpucmd_frame_end(frame);
    if (!(f = gpucmd_last())) return;
    if (f->overflow) { /* incomplete log: nothing to check; the consumer resyncs from VRAM, as here */
        memcpy(gcv_shadow, gpu_vram, bytes);
        return;
    }
    saved = gpu_state;
    memcpy(gcv_live, gpu_vram, bytes);
    memcpy(gpu_vram, gcv_shadow, bytes);
    gpucmd_replay(f);
    memcpy(gcv_shadow, gpu_vram, bytes);
    memcpy(gpu_vram, gcv_live, bytes);
    gpu_state = saved;
    for (u32 i = 0; i < GPU_VRAM_W * GPU_VRAM_H; i++)
        if (gcv_shadow[i] != gcv_live[i] && !ndiff++) first = i;
    if (ndiff) {
        gcv_mismatch++;
        fprintf(stdout, "gpucmd verify: MISMATCH frame %u at (%u,%u) got %04X want %04X (%llu pixels differ)\n", frame,
                first % GPU_VRAM_W, first / GPU_VRAM_W, (unsigned)gcv_shadow[first], (unsigned)gcv_live[first], ndiff);
        fflush(stdout);
        exit(4); /* the atexit report prints the summary */
    }
}

static void on_frame(u32 ra, s32 mode, u32 frame, unsigned mainloop) {
    (void)ra;
    if (gcv_on) gcv_frame(frame);
    last_frame_seen = frame;
    if (live_on) {
        live_frame(frame, mainloop);
        if (live_quit_requested()) user_quit();
    }
    if (pad_quit_now) {
        fprintf(stderr, "r3: L1+R1+L2 held, quitting\n");
        user_quit();
    }
    if (n_rip) rip_frame(mainloop);
    for (int i = 0; i < n_at; i++)
        if (!at_done[i] && mainloop >= at[i]) {
            at_done[i] = 1;
            dump_at(at[i]);
        }
    for (int i = 0; i < n_vat; i++)
        if (!vat_done[i] && frame >= vat[i]) {
            vat_done[i] = 1;
            dump_named("v", vat[i]);
        }
    if (video_stop && frame >= video_stop) boot_finish();
    if (mode != 1 && frame != prev_frame) {
        u32 adv = frame - prev_frame;
        Uint64 p_enter = perf_f ? perf_us() : 0;
        prev_frame = frame;
        if (ff && frame >= handoff_at) { /* the handoff frame: from here on as if there had been no fast-forward */
            ff = 0;
            if (handoff_prompt) { /* the game is paused here: no guest code runs until the press */
                fprintf(stderr, "r3: handoff at video frame %u: waiting for a press\n", frame);
                if (launcher_handoff_wait()) user_quit();
                fprintf(stderr, "r3: resumed\n");
            }
            deadline = SDL_GetTicksNS();
            if (perf_f) {
                char hl[64];
                perf_put(hl, snprintf(hl, sizeof hl, "#handoff frame=%u\n", (unsigned)frame));
                p_enter = perf_last = perf_us(); /* the wait for a press is not emulation time */
            }
        }
        if (autoskip_at && frame >= autoskip_at && !dialog_skipping() && dialog_in_cutscene()) { /* TEST ONLY */
            autoskip_at = 0;
            dialog_skip_begin(frame);
        }
        skip_follow();
        if (ff || (skip_was && !headless)) { /* fast-forward or cutscene skip: unpaced, each draws its own screen */
            present_take_tab(); /* a Tab during the fast-forward is stale by the handoff */
            if ((++ff_n & 7u) == 0) {
                Uint64 now = SDL_GetTicks();
                if (present_pump()) user_quit(); /* Esc/close still quits; quit_cleanup (atexit) closes audio, input, window */
                /* The handheld has no Esc: L1+R1+L2 held 3 s on the live pad. pad_quit_watch ignores this stretch
                 * on purpose (it sees the replayed input), so the live pad is read here, outside input_provider. */
                if (launcher_ff_quit_held()) user_quit();
                if (ff && !ff_t0) ff_t0 = now;
                if (ff && now - ff_drawn >= 250u) { /* the progress screen, about 4 times a second */
                    ff_drawn = now;
                    launcher_ff_progress(frame, handoff_at, (unsigned long long)(now - ff_t0));
                } else if (!ff && now - ff_drawn >= 33u) { /* cutscene skip: Now Loading and the runner, ~30 fps */
                    ff_drawn = now;
                    launcher_skip_screen(skip_hero, skip_colour, (unsigned long long)(now - skip_t0) + 1u);
                }
            }
        } else {
            Uint64 p_present = 0, p_wait = 0, p_late = 0;
            if (!headless) {
                Uint64 now, t0 = perf_f ? perf_us() : 0;
                /* Esc/close: no present_close here. Its SDL_Quit freed the audio stream, then quit_cleanup's
                 * audio_sdl_close destroyed it again at exit: heap corruption (0xC0000374) or an AV. */
                if (skip_tail) { /* just after a skip: black until the game has drawn whole frames again */
                    skip_tail--;
                    launcher_skip_screen(0, 0, 0);
                    if (present_pump()) user_quit();
                } else if (present_frame()) user_quit();
                if (perf_f) p_present = perf_us() - t0;
                deadline += (Uint64)adv * CYCLES_PER_FRAME * 1000000000ull / 33868800ull;
                now = SDL_GetTicksNS();
                if (perf_f && now > deadline) p_late = (now - deadline) / 1000u;
                if (deadline > now) {
                    Uint64 w0 = perf_f ? perf_us() : 0;
                    SDL_DelayPrecise(deadline - now);
                    if (perf_f) p_wait = perf_us() - w0;
                } else if (now - deadline > 250000000ull) deadline = now; /* far behind: do not sprint to catch up */
            }
            if (perf_f) {
                perf_row(frame, mainloop, adv, p_enter - perf_last, p_present, p_wait, p_late);
                perf_last = perf_us();
            }
            autosave(frame);
            if (load_at && frame >= load_at) { /* TEST ONLY */
                load_at = 0;
                load_now(load_at_path);
            }
            if (dialog_take_prompt() && !headless) { /* Start in a cutscene (dialog_provider swallowed it) */
                int r = qmenu_skip_prompt(frame);
                if (r < 0) user_quit();
                if (r == 1) dialog_skip_begin(frame);
                skip_follow();
                deadline = SDL_GetTicksNS(); /* the prompt may have taken a while */
                if (perf_f) perf_last = perf_us();
            }
            qmenu_poll(frame);
        }
    }
}

/* After a load (--load-state, the menu's Load, --load-state-at), before the guest runs again: record it (the card
 * file and the state are as they were when the load began), start a new segment in the --record file, and pace from
 * the loaded frame as if the frames before it had been shown. */
/* --override PATH (override.h), up to 16. */
static const char *override_paths[16];
static int n_override_paths;

/* The winter forest that goes with the Christmas costumes: <mods>\winter\*.tofovr, one per room (tools/winter/bake.py,
 * run by tools/playtest_build.ps1). Without them the rooms keep their own look. */
static void winter_rooms(const char *mods) {
    char dir[1200], path[1500];
    char **names;
    int n = 0;
    snprintf(dir, sizeof dir, "%swinter", mods);
    names = SDL_GlobDirectory(dir, "*.tofovr", 0, &n);
    if (!names || !n) fprintf(stderr, "r3: winter forest: no rooms baked in %s, so they keep their own look\n", dir);
    for (int i = 0; i < n; i++) {
        snprintf(path, sizeof path, "%s\\%s", dir, names[i]);
        override_recipe(path);
    }
    SDL_free(names);
}

/* Once, right after the disc image is opened (boot.h on_disc): the served files, then their layout. */
static void on_disc(void) {
    maya_init(); /* Maya mode (maya.h): registers the patched title; off: reads nothing */
    for (int i = 0; i < n_override_paths; i++) override_recipe(override_paths[i]);
    if (g_assist.atelier_skip) { /* the row "Skip Atelier games" is mod M-001 (plan 010 D12) */
        const char *base = SDL_GetBasePath(); /* the exe's directory, with its trailing separator */
        char m001[1200];
        snprintf(m001, sizeof m001, "%smods\\m001.tofovr", base ? base : "");
        override_recipe(m001); /* missing or refused: its warning, and the game plays vanilla */
    }
    {
        const char *base = SDL_GetBasePath();
        char mods[1100];
        snprintf(mods, sizeof mods, "%smods\\", base ? base : "");
        dress_dir(mods); /* read when a costume is first worn */
        if (dress_on()) winter_rooms(mods); /* chosen before boot; a change in the quick menu shows after a restart */
    }
    override_commit(); /* nothing registered: does nothing */
    maya_after_commit();
}

static void on_load(u32 frame) {
    char seg[1200];
    override_relayout(); /* the state's RAM file table has the layout it was saved under, not the one served now */
    dress_reset();
    dialog_reset(); /* per-window keys, timers and a skip belong to the game that was replaced */
    skip_follow();
    if (loading) { /* plan 011 D14: a save made under other mods loads, with a warning */
        char saved[256];
        if (mods_differ(loading, saved, sizeof saved)) {
            fprintf(stderr, "r3: warning: %s was saved with mods [%s]; this run has [%s]\n", loading, saved, mods_id);
            if (!headless) {
                qmenu_notice("This save was made with other mods. It may not play right.");
                notice_open = 1;
            }
        }
    }
    unsigned n = loading ? record_state("load", loading, frame) : 0;
    if (n) snprintf(seg, sizeof seg, "load state-%u.state frame=%u", n, (unsigned)frame);
    else snprintf(seg, sizeof seg, "load %s frame=%u", loading ? loading : "?", (unsigned)frame);
    input_record_segment(seg);
    if (loading_in_process) live_note_load(seg); /* events after this line belong to the new segment */
    loading = NULL;
    loading_in_process = 0;
    autosave_restart(frame);
    prev_frame = frame;
    deadline = SDL_GetTicksNS();
    if (perf_f) perf_last = perf_us(); /* the menu and the load are not emulation time */
    live_pause(0); /* load_now paused it (a no-op heartbeat after --load-state) */
}

/* The load could not go on and the game is back where it was (boot.h on_rollback): show why in the menu. If on_load had
 * already recorded the failed load, the session's records and the --record file get the state the game went back to as
 * a load of its own, so repro and resume replay from it. */
static void on_rollback(u32 frame, const char *why, int announced, const void *state, size_t len) {
    fprintf(stderr, "r3: load refused, back at frame %u: %s\n", (unsigned)frame, why);
    override_relayout(); /* the undo state's file table, too, must match the layout served now */
    dialog_reset();
    skip_follow();
    if (announced) {
        char seg[1200];
        unsigned n = 0;
        if (live_path) {
            char st[1100];
            n = ++copies;
            snprintf(st, sizeof st, "%s/state-%u.state", live_path, n);
            if (write_whole(st, state, len)) fprintf(stderr, "r3: warning: cannot write %s\n", st);
            record_line("load", n, frame, "rollback", keep_card(n));
        }
        if (n) snprintf(seg, sizeof seg, "load state-%u.state frame=%u", n, (unsigned)frame);
        else snprintf(seg, sizeof seg, "load rollback frame=%u", (unsigned)frame);
        input_record_segment(seg);
        live_note_load(seg);
        autosave_restart(frame);
    }
    loading = NULL;
    loading_in_process = 0;
    load_notice(why);
    prev_frame = frame;
    deadline = SDL_GetTicksNS();
    live_pause(0); /* load_now paused it */
}

static void quit_cleanup(void) {
    audio_sdl_close();
    input_sdl_close();
    present_close();
}

/* Runs at every exit (boot_finish exits 0): headers and logs must be complete. An autosave still being written gets
 * up to AUTOSAVE_WAIT_MS to finish, or a quit right after one loses it (its tmp file, no savestates.txt line). */
static void r4_cleanup(void) {
    autosave_settle();
    input_record_close();
    sound_wav_close();
    spu_log_close();
}

int main(int argc, char **argv) {
    lock_check(); /* before anything else: another PC's copy does nothing */
    BootOpts o = {0};
    int gpucmd_verify = 0;
    const char *hwr_compare = 0; /* --hwr-compare */
    const char *hd_census = 0, *hd_model = 0; /* --hd-census FILE, --hd-model DIR */
    const char *hd_dump = 0;      /* --hd-dump-misses DIR */
    int hd_state = 0;             /* gfx.json hd_active */
    char hd_root[1100] = "assets/textures/hd";
    unsigned hwr_every = 30;
    int hwr_state = -1;           /* gfx.json hwr_ok: -1 null (software asked), 0 fell back, 1 active */
    int no_draw = 0, scale = 2, mute = 0, print_bindings = 0, fullscreen = 0, pad_quit = 0, sync_io = 0;
    const char *input_path = 0, *record_path = 0, *bindings_path = 0, *wav_path = 0, *spu_log_dir = 0;
    const char *card_path[2] = {0, 0};
    const char *live_dir = 0, *perf_path = 0, *seen_arg = 0;
    char seen_buf[1100];
    unsigned hang_secs = 10, fault_frame = 0;
    int fault_kind = LIVE_FAULT_NONE, hang_given = 0;
    GfxCli gcli;
    GfxOpts gfx;
    AssistCli acli;
    char gerr[400];
    GfxLaunch launch; /* --launch-options */
    char launch_pick[16] = "";
    int gpu_state = -1, input_ok = 0; /* gfx.json gpu_state_ok: -1 null, 0 false, 1 true */
    memset(&gcli, 0, sizeof gcli);
    memset(&acli, 0, sizeof acli);
    if (argc >= 2 && !strcmp(argv[1], "--print-bindings")) print_bindings = 1;
    else if (argc < 3) goto usage;
    for (int i = print_bindings ? 2 : 3; i < argc; i++) {
        if (!strcmp(argv[i], "--input") && i + 1 < argc) input_path = argv[++i];
        else if (!strcmp(argv[i], "--record") && i + 1 < argc) record_path = argv[++i];
        else if (!strcmp(argv[i], "--bindings") && i + 1 < argc) bindings_path = argv[++i];
        else if (!strcmp(argv[i], "--print-bindings")) print_bindings = 1;
        else if (!strcmp(argv[i], "--wav") && i + 1 < argc) wav_path = argv[++i];
        else if (!strcmp(argv[i], "--fullscreen")) fullscreen = 1;
        else if (!strcmp(argv[i], "--pad-quit")) pad_quit = 1;
        else if (!strcmp(argv[i], "--no-load-dumps")) o.no_load_dumps = 1;
        else if (!strcmp(argv[i], "--debug-tools") && i + 1 < argc && (!strcmp(argv[i + 1], "on") || !strcmp(argv[i + 1], "off")))
            qmenu_set_debug_tools(!strcmp(argv[++i], "on"));
        else if (!strcmp(argv[i], "--sync-io")) sync_io = 1;
        else if (!strcmp(argv[i], "--perf") && i + 1 < argc) perf_path = argv[++i];
        else if (!strcmp(argv[i], "--spu-log") && i + 1 < argc) spu_log_dir = argv[++i];
        else if (!strcmp(argv[i], "--mute")) mute = 1;
        else if (!strcmp(argv[i], "--live") && i + 1 < argc) live_dir = argv[++i];
        else if (!strcmp(argv[i], "--seen") && i + 1 < argc) seen_arg = argv[++i];
        else if (!strcmp(argv[i], "--hang-secs") && i + 1 < argc) {
            hang_secs = (unsigned)strtoul(argv[++i], 0, 10);
            if (!hang_secs) goto usage;
            hang_given = 1;
        } else if (!strcmp(argv[i], "--fault-at") && i + 1 < argc) {
            const char *a = argv[++i];
            char *colon = strchr(a, ':');
            size_t kl = colon ? (size_t)(colon - a) : 0;
            if (!colon || !colon[1]) goto usage;
            if (kl == 5 && !strncmp(a, "abort", 5)) fault_kind = LIVE_FAULT_ABORT;
            else if (kl == 5 && !strncmp(a, "crash", 5)) fault_kind = LIVE_FAULT_CRASH;
            else if (kl == 4 && !strncmp(a, "hang", 4)) fault_kind = LIVE_FAULT_HANG;
            else if (kl == 4 && !strncmp(a, "mark", 4)) fault_kind = LIVE_FAULT_MARK;
            else if (kl == 8 && !strncmp(a, "hanglock", 8)) fault_kind = LIVE_FAULT_HANGLOCK;
            else if (kl == 8 && !strncmp(a, "hangheap", 8)) fault_kind = LIVE_FAULT_HANGHEAP;
            else if (kl == 8 && !strncmp(a, "markquit", 8)) fault_kind = LIVE_FAULT_MARKQUIT;
            else goto usage;
            fault_frame = (unsigned)strtoul(colon + 1, 0, 10);
        } else if (!strcmp(argv[i], "--handoff-at") && i + 1 < argc) {
            handoff_at = (unsigned)strtoul(argv[++i], 0, 10);
            if (!handoff_at) goto usage;
        } else if (!strcmp(argv[i], "--handoff-input") && i + 1 < argc) handoff_input = argv[++i];
        else if (!strcmp(argv[i], "--handoff-prompt")) handoff_prompt = 1;
        else if (!strcmp(argv[i], "--video-at") && i + 1 < argc) {
            if (n_vat == MAX_AT) goto usage;
            vat[n_vat++] = (unsigned)strtoul(argv[++i], 0, 10);
        } else if (!strcmp(argv[i], "--video-stop") && i + 1 < argc) video_stop = (unsigned)strtoul(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--load-state") && i + 1 < argc) o.load_state = argv[++i];
        else if (!strcmp(argv[i], "--state-dir") && i + 1 < argc) state_dir = argv[++i];
        else if (!strcmp(argv[i], "--autosave-secs") && i + 1 < argc) {
            autosave_frames = (unsigned)strtoul(argv[++i], 0, 10) * 60u;
            if (!autosave_frames) goto usage;
        } else if (!strcmp(argv[i], "--auto-state") && i + 1 < argc) auto_file = argv[++i];
        else if (!strcmp(argv[i], "--auto-state-secs") && i + 1 < argc) {
            auto_file_frames = (unsigned)strtoul(argv[++i], 0, 10) * 60u;
            if (!auto_file_frames) goto usage;
        } else if (!strcmp(argv[i], "--autosave-keep") && i + 1 < argc) {
            autosave_keep = (unsigned)strtoul(argv[++i], 0, 10);
            if (!autosave_keep || autosave_keep > AUTOSAVE_KEEP_MAX) goto usage;
        } else if (!strcmp(argv[i], "--load-state-at") && i + 2 < argc) {
            load_at = (unsigned)strtoul(argv[++i], 0, 10);
            load_at_path = argv[++i];
            if (!load_at) goto usage;
        }
        else if (!strcmp(argv[i], "--save-state-at") && i + 2 < argc) {
            if (o.n_save == BOOT_MAX_SAVES) goto usage;
            o.save_at[o.n_save] = (u32)strtoul(argv[++i], 0, 10);
            o.save_path[o.n_save++] = argv[++i];
        } else if (!strcmp(argv[i], "--save-state-unlist") && i + 1 < argc) o.unlist_site = (u32)strtoul(argv[++i], 0, 16);
        else if (!strcmp(argv[i], "--card1") && i + 1 < argc) card_path[0] = argv[++i];
        else if (!strcmp(argv[i], "--card2") && i + 1 < argc) card_path[1] = argv[++i];
        else if (!strcmp(argv[i], "--frames") && i + 1 < argc) o.frames = (unsigned)strtoul(argv[++i], 0, 10);
        else if (!strcmp(argv[i], "--headless")) headless = 1;
        else if (!strcmp(argv[i], "--no-draw")) no_draw = 1;
        else if (!strcmp(argv[i], "--gpucmd-verify")) gpucmd_verify = 1;
        else if (!strcmp(argv[i], "--hwr-compare") && i + 1 < argc) hwr_compare = argv[++i];
        else if (!strcmp(argv[i], "--hd-census") && i + 1 < argc) hd_census = argv[++i];
        else if (!strcmp(argv[i], "--override") && i + 1 < argc) {
            if (n_override_paths == 16) {
                fprintf(stderr, "r3: --override: at most 16 recipes\n");
                return 2;
            }
            override_paths[n_override_paths++] = argv[++i];
        }
        else if (!strcmp(argv[i], "--mods-options") && i + 1 < argc) mods_options = argv[++i];
        else if (!strcmp(argv[i], "--mods-save") && i + 1 < argc) mods_save = argv[++i];
        else if (!strcmp(argv[i], "--launcher-return") && i + 1 < argc) launcher_return = argv[++i];
        else if (!strcmp(argv[i], "--tracks") && i + 1 < argc) qmenu_set_tracks(argv[++i]);
        else if (!strcmp(argv[i], "--mods-id") && i + 1 < argc) {
            mods_id = argv[++i];
            for (const char *q = mods_id; *q; q++)
                if ((unsigned char)*q < 0x20 || (unsigned char)*q > 0x7e || q - mods_id >= 200) {
                    fprintf(stderr, "r3: --mods-id: at most 200 printable ASCII characters\n");
                    return 2;
                }
        }
        else if (!strcmp(argv[i], "--hd-model") && i + 1 < argc) hd_model = argv[++i];
        else if (!strcmp(argv[i], "--hd-dump-misses") && i + 1 < argc) hd_dump = argv[++i];
        else if (!strcmp(argv[i], "--hwr-compare-every") && i + 1 < argc) {
            hwr_every = (unsigned)strtoul(argv[++i], 0, 10);
            if (!hwr_every) goto usage;
        }
        else if (!strcmp(argv[i], "--scale") && i + 1 < argc) scale = atoi(argv[++i]);
        else if (!strcmp(argv[i], "--frame-at") && i + 1 < argc) {
            unsigned n = (unsigned)strtoul(argv[++i], 0, 10);
            if (!n || n_at == MAX_AT) goto usage;
            add_at(n);
        } else if (!strcmp(argv[i], "--rip-at") && i + 1 < argc) {
            unsigned n = (unsigned)strtoul(argv[++i], 0, 10);
            if (!n || n_at == MAX_AT || n_rip == MAX_AT) goto usage;
            rip_at[n_rip++] = n;
            add_at(n);
        } else {
            int arc = assist_cli_arg(&acli, argc, argv, &i, gerr, sizeof gerr);
            int grc = arc ? arc : gfx_cli_arg(&gcli, argc, argv, &i, gerr, sizeof gerr);
            if (grc < 0) {
                fprintf(stderr, "%s\n", gerr);
                return 2;
            }
            if (!grc) goto usage;
        }
    }
    if (print_bindings) {
        if (input_sdl_open(bindings_path)) return 2;
        input_sdl_print_bindings();
        input_sdl_close();
        return 0;
    }
    if (headless && !o.frames) {
        fprintf(stderr, "r3: --headless needs --frames N (N >= 1)\n");
        return 2;
    }
    if ((fault_kind || hang_given) && !live_dir) {
        fprintf(stderr, "r3: --fault-at and --hang-secs need --live DIR\n");
        return 2;
    }
    if (handoff_at && !input_path) {
        fprintf(stderr, "r3: --handoff-at needs --input FILE (the script that plays until the handoff)\n");
        return 2;
    }
    if (handoff_input && !handoff_at) {
        fprintf(stderr, "r3: --handoff-input needs --handoff-at N\n");
        return 2;
    }
    if (handoff_prompt && (!handoff_at || headless || handoff_input)) {
        fprintf(stderr, "r3: --handoff-prompt needs --handoff-at N with live input in a window\n");
        return 2;
    }
    if (handoff_at && headless && !handoff_input) {
        fprintf(stderr, "r3: --handoff-at with --headless needs --handoff-input FILE (there is no live input)\n");
        return 2;
    }
    if (autosave_frames && !live_dir) {
        fprintf(stderr, "r3: --autosave-secs needs --live DIR\n");
        return 2;
    }
    { /* HD model names: assets/textures/hd from the working directory, else beside the repo that holds r3.exe (out/native) */
        SDL_PathInfo pi;
        const char *base = SDL_GetBasePath();
        if (!(SDL_GetPathInfo(hd_root, &pi) && pi.type == SDL_PATHTYPE_DIRECTORY) && base)
            snprintf(hd_root, sizeof hd_root, "%s../../assets/textures/hd", base);
        gcli.hd_root = hd_root;
    }
    if (gfx_resolve(&gcli, headless, input_path != NULL, &gfx, gerr, sizeof gerr) ||
        assist_resolve(&acli, &g_assist, gerr, sizeof gerr)) {
        fprintf(stderr, "%s\n", gerr);
        return 2;
    }
    if (acli.save && !gcli.launcher) {
        fprintf(stderr, "r3: --assist-save needs --launcher\n");
        return 2;
    }
    if (hwr_compare && headless) {
        fprintf(stderr, "r3: --hwr-compare needs a window (not --headless)\n");
        return 2;
    }
    if (hwr_compare && gfx.renderer != GFX_RENDERER_HARDWARE) {
        fprintf(stderr, "r3: --hwr-compare needs --renderer hardware\n");
        return 2;
    }
    if (hd_census && (!hd_model || headless || gfx.renderer != GFX_RENDERER_HARDWARE)) {
        /* headless is refused because the recorder only runs while the presenter's hardware renderer feeds on it */
        fprintf(stderr, "r3: --hd-census needs --hd-model DIR, a window (not --headless) and --renderer hardware\n");
        return 2;
    }
    if (hd_dump && !strcmp(gfx.hd, "off") && !gcli.launcher) {
        fprintf(stderr, "r3: --hd-dump-misses needs --hd-textures MODEL\n");
        return 2;
    }
    if (hd_model && !hd_census) {
        fprintf(stderr, "r3: --hd-model needs --hd-census FILE\n");
        return 2;
    }
    if (gpucmd_verify && gfx.renderer == GFX_RENDERER_HARDWARE) {
        fprintf(stderr, "r3: --gpucmd-verify cannot be combined with --renderer hardware (both consume the GPU command log)\n");
        return 2;
    }
    if (gcli.launch_options && gfx_launch_load(gcli.launch_options, &launch, gerr, sizeof gerr)) {
        fprintf(stderr, "%s\n", gerr);
        return 2;
    }
    qmenu_set_launcher_return(launcher_return != NULL && !headless);
    if (!qmenu_debug_tools() && (live_dir || record_path)) {
        fprintf(stderr, "r3: --debug-tools off cannot be combined with --live or --record\n");
        return 2;
    }
    if (!qmenu_debug_tools()) o.no_logs = o.no_load_dumps = 1;
    if ((mods_options && !gcli.launcher) || (mods_save && !mods_options)) {
        fprintf(stderr, "r3: --mods-options needs --launcher, and --mods-save needs --mods-options\n");
        return 2;
    }
    if (mods_options && gfx_mods_load(mods_options, &mods_list, gerr, sizeof gerr)) {
        fprintf(stderr, "%s\n", gerr);
        return 2;
    }
    { /* F-DIALOG seen history: --seen F, else tof-seen.bin beside the assist profile (or the launcher's --assist-save
       * file, which a first launch has before any profile exists), else memory only. Before the launcher: its row
       * shows the count. */
        const char *base = acli.profile ? acli.profile : acli.save;
        const char *path = seen_arg;
        int dlg_on = g_assist.text_speed || g_assist.dialog_auto || g_assist.cutscene_skip;
        if (!path && base) {
            const char *s1 = strrchr(base, '/'), *s2 = strrchr(base, '\\');
            const char *sep = s1 > s2 ? s1 : s2;
            if (sep) snprintf(seen_buf, sizeof seen_buf, "%.*s/tof-seen.bin", (int)(sep - base), base);
            else snprintf(seen_buf, sizeof seen_buf, "tof-seen.bin");
            path = seen_buf;
        }
        if (dialog_seen_open(path)) {
            fprintf(stderr, "r3: --seen: path too long: %s\n", path);
            return 2;
        }
        if (!path && (dlg_on || gcli.launcher))
            fprintf(stderr, "r3: dialogue seen history in memory only (no --seen or --assist-profile)\n");
        seen_arg = path;
    }
    if (getenv("TOF_DIALOG_AUTOSKIP")) autoskip_at = (unsigned)strtoul(getenv("TOF_DIALOG_AUTOSKIP"), 0, 10); /* TEST ONLY */
    gp0_draw = !no_draw;
    if (gpucmd_verify) {
        if (no_draw) {
            fprintf(stderr, "r3: --gpucmd-verify needs drawing (not --no-draw)\n");
            return 2;
        }
        gcv_shadow = (u16 *)malloc(sizeof(u16) * GPU_VRAM_W * GPU_VRAM_H);
        gcv_live = (u16 *)malloc(sizeof(u16) * GPU_VRAM_W * GPU_VRAM_H);
        if (!gcv_shadow || !gcv_live) {
            fprintf(stderr, "r3: --gpucmd-verify: out of memory\n");
            return 2;
        }
        memcpy(gcv_shadow, gpu_vram, sizeof(u16) * GPU_VRAM_W * GPU_VRAM_H); /* power-on VRAM (zero); a state load resyncs */
        gpucmd_resync_snapshots(1);
        gpucmd_enable(1);
        gcv_on = 1;
        atexit(gcv_report);
    }
    o.bin = argv[1];
    o.dump = dump_dir = argv[2];
    o.on_frame = on_frame;
    o.on_load = on_load;
    o.on_rollback = on_rollback;
    if (n_rip) rip_config(dump_dir, rip_at, n_rip);
    if (!headless) {
        if (present_open(scale, fullscreen)) {
            fprintf(stderr, "r3: cannot open window\n");
            return 6;
        }
        atexit(quit_cleanup);
        deadline = SDL_GetTicksNS();
        if (!input_path && input_sdl_open(bindings_path))
            fprintf(stderr, "r3: warning: no live input (pad stays disconnected)\n");
        else input_ok = !input_path;
        if (!mute && audio_sdl_open()) fprintf(stderr, "r3: warning: no audio output\n");
        gameui_set_mute(mute); /* the menus' own sounds (gameui.c) follow --mute too */
        preview_set_mute(mute); /* and so does the Music list's Square preview (preview.c) */
        if (gcli.launcher) {
            /* Before live_init: the HANG watchdog's first deadline counts from there (live.c). */
            int lr;
            if (!input_ok) {
                fprintf(stderr, "r3: --launcher needs live input (see the warning above)\n");
                return 2;
            }
            lr = launcher_run(&gfx, gcli.launch_options ? &launch : NULL, launch_pick, sizeof launch_pick, hd_root,
                              mods_options ? &mods_list : NULL);
            if (lr < 0) {
                fprintf(stderr, "r3: the launcher could not run\n");
                return 2;
            }
            if (lr > 0) return 0; /* Esc / close / Quit: nothing booted; atexit closes the window */
            deadline = SDL_GetTicksNS(); /* the menu may have taken minutes: pace from now */
            if (gcli.save && gfx_save(gcli.save, &gfx)) fprintf(stderr, "r3: warning: cannot write %s\n", gcli.save);
            if (acli.save && assist_save(acli.save, &g_assist)) fprintf(stderr, "r3: warning: cannot write %s\n", acli.save);
            if (mods_save && gfx_mods_write(mods_save, &mods_list)) fprintf(stderr, "r3: warning: cannot write %s\n", mods_save);
            if (gcli.launch_choice) { /* F-LAUNCH picker: report the pick and leave before anything boots */
                if (gfx_launch_write(gcli.launch_choice, launch_pick, g_assist.dev_mode)) {
                    fprintf(stderr, "r3: cannot write launch choice %s\n", gcli.launch_choice);
                    return 2;
                }
                if (qmenu_debug_tools() >= 0) { /* a player's launcher: its last row is Debug tools */
                    FILE *f = fopen(gcli.launch_choice, "ab");
                    if (!f || fprintf(f, "debug_tools=%s\n", qmenu_debug_tools() ? "on" : "off") < 0 || fclose(f)) return 2;
                }
                return 0;
            }
        }
        if (gfx.post != GFX_POST_NONE) {
            char why[320] = "";
            int pr = present_set_post(gfx.post, why, sizeof why);
            if (pr == -2) {
                fprintf(stderr, "r3: cannot open window (%s)\n", why);
                return 6;
            }
            gpu_state = pr == 0;
            if (pr == 0) fprintf(stderr, "r3: gfx post=%s renderer=%s state=ok\n", gfx_post_name(gfx.post), present_renderer_name());
            else fprintf(stderr, "r3: warning: gfx post=%s unavailable (%s); using vanilla output\n", gfx_post_name(gfx.post), why);
        }
        if (gfx.renderer == GFX_RENDERER_HARDWARE) { /* after post: hwr goes on the renderer post may have made */
            char why[400] = "";
            int pr = present_set_renderer(1, gfx.res_scale, why, sizeof why);
            if (pr == -2) {
                fprintf(stderr, "r3: cannot open window (%s)\n", why);
                return 6;
            }
            hwr_state = pr == 0;
            deadline = SDL_GetTicksNS(); /* shader and pipeline creation took a while: pace from now (as after the launcher) */
            if (pr == 0) {
                fprintf(stderr, "r3: gfx renderer=hardware state=ok scale=%d\n", present_hwr_scale());
                gpucmd_enable(1); /* only now: the recorder feeds hwr, nothing else */
                if (gfx.pgxp || gfx.wide) { /* E4: display-only sub-pixel vertices (pgxp.h); before the first frame is drawn.
                                             * Widescreen needs them to tell projected interface pieces from flat ones. */
                    pgxp_enable(1);
                    fprintf(stderr, "r3: gfx pgxp=on state=ok\n");
                }
                if (gfx.wide) {
                    present_set_wide(scale);
                    fprintf(stderr, "r3: gfx widescreen=on state=ok\n");
                }
                if (hd_census) {
                    char cerr[256];
                    if (hdkey_census_open(hd_census, hd_model, cerr, sizeof cerr)) {
                        fprintf(stderr, "r3: --hd-census: %s\n", cerr);
                        return 2;
                    }
                }
                if (hwr_compare && present_hwr_compare(hwr_compare, hwr_every)) {
                    fprintf(stderr, "r3: cannot open --hwr-compare FILE %s\n", hwr_compare);
                    return 2;
                }
                if (strcmp(gfx.hd, "off")) { /* E5: HD textures on the running hardware renderer */
                    char dir[1100], herr[400] = "";
                    if (gfx_hd_dir(hd_root, gfx.hd, dir, sizeof dir))
                        snprintf(herr, sizeof herr, "no keys.txt in %s", dir);
                    else if (hwr_hd_open(dir, hd_dump, herr, sizeof herr) == 0)
                        hd_state = 1;
                    if (hd_state) fprintf(stderr, "r3: gfx hd_textures=%s state=ok\n", gfx.hd);
                    else fprintf(stderr, "r3: warning: gfx hd_textures=%s unavailable (%s); drawing the original textures\n",
                                 gfx.hd, herr);
                }
            } else fprintf(stderr, "r3: warning: gfx renderer=hardware unavailable (%s); using the software renderer\n", why);
        }
        present_set_fault(gcli.fault);
    } else rt_wide = gfx.wide; /* no picture: the replay of a wide session (gfx.h) */
    if (g_assist.on) /* after the launcher: its choice counts */
        fprintf(stderr, "r3: assist on coyote_ticks=%d buffer_ticks=%d\n", g_assist.coyote_ticks, g_assist.buffer_ticks);
    if (g_assist.atelier_skip) fprintf(stderr, "r3: atelier skip on\n");
    if (g_assist.air_form) fprintf(stderr, "r3: air form on\n");
    if (g_assist.maya) fprintf(stderr, "r3: maya on\n");
    if (g_assist.rue_costume) fprintf(stderr, "r3: rue costume %s\n", g_assist.rue_costume == RUE_CHRISTMAS ? "christmas" : g_assist.rue_costume == RUE_ASK ? "ask" : "b");
    if (g_assist.mint_costume) fprintf(stderr, "r3: mint costume christmas\n");
    if (g_assist.text_speed || g_assist.dialog_auto || g_assist.cutscene_skip) {
        static const char *const sp[] = {"normal", "fast", "instant"}, *const au[] = {"off", "seen", "full"};
        fprintf(stderr, "r3: dialog text_speed=%s dialog_auto=%s auto_delay=%d cutscene_skip=%s seen=%s (%u)\n",
                sp[g_assist.text_speed % 3], au[g_assist.dialog_auto % 3], g_assist.auto_delay,
                g_assist.cutscene_skip ? "on" : "off", seen_arg ? seen_arg : "memory", dialog_seen_count());
    }
    /* F-DIALOG injection and the Start prompt: live SDL input only. A replay (--input) already holds every press that
     * was injected when it was recorded; a resume turns it on at the handoff (switch_provider). */
    {
        const char *scripted = getenv("TOF_DIALOG_SCRIPTED"); /* TEST ONLY: allows it under --input (the gates) */
        if ((!headless && !input_path && input_ok) || (input_path && scripted && !strcmp(scripted, "1"))) dialog_set_live(1);
    }
    if (live_dir) { /* what was asked and what the presenter ended up with; after the launcher, before live_init */
        char js[1024], jp[1100];
        FILE *jf;
        _mkdir(live_dir); /* live_init makes it too; the parent must exist */
        snprintf(jp, sizeof jp, "%s/gfx.json", live_dir);
        if (gfx_json(js, sizeof js, &gfx, headless ? "none" : present_renderer_name(), gpu_state, hwr_state,
                     headless ? 0 : present_hwr_scale(), hd_state,
                     pgxp_on, rt_wide) < 0 ||
            !(jf = fopen(jp, "wb")) || fputs(js, jf) < 0 || fclose(jf))
            fprintf(stderr, "r3: warning: cannot write %s\n", jp);
        snprintf(jp, sizeof jp, "%s/assist.json", live_dir); /* E6: the assist changes guest state, so record it */
        if (assist_json(js, sizeof js, &g_assist) < 0 || !(jf = fopen(jp, "wb")) || fputs(js, jf) < 0 || fclose(jf))
            fprintf(stderr, "r3: warning: cannot write %s\n", jp);
    }
    /* The handoff file is parsed first only to validate it; the main script is opened last so it is the one loaded. */
    if ((handoff_input && input_script_open(handoff_input)) || (input_path && input_script_open(input_path))) {
        fprintf(stderr, "r3: cannot open an R4 input/output file\n");
        return 2;
    }
    if (handoff_at) {
        prov_script = input_provider;
        if (handoff_input) {
            prov_live = prov_script; /* same reader, steps swapped at the handoff (switch_provider) */
        } else {
            if (input_sdl_open(bindings_path)) return 2; /* sets input_provider to SDL: keep it aside */
            prov_live = input_provider;
        }
        input_provider = switch_provider;
        ff = !headless;
    }
    /* F-DIALOG: below the recorder (opened next), above the script / SDL / switch_provider, so a --record file holds
     * every injected press and replays without the seen file. Passes input through unchanged unless dialog_live(). */
    dialog_input_wrap();
    if ((record_path && input_record_open(record_path)) ||
        (wav_path && sound_wav_open(wav_path)) || (spu_log_dir && spu_log_open(spu_log_dir))) {
        fprintf(stderr, "r3: cannot open an R4 input/output file\n");
        return 2;
    }
    for (int s = 0; s < 2; s++)
        if (card_path[s] && card_attach(s, card_path[s])) {
            fprintf(stderr, "r3: cannot attach the memory card image %s\n", card_path[s]);
            return 2;
        }
    if (pad_quit && input_provider) { /* NULL provider: no pad, nothing to watch */
        prov_inner = input_provider;
        input_provider = pad_quit_watch;
    }
    atexit(r4_cleanup);
    if (perf_path) {
        static const char hdr[] = "frame,mainloop,adv,guest_us,present_us,wait_us,late_us,polls,cmds,sectors\n";
        if (!(perf_f = fopen(perf_path, "wb"))) {
            fprintf(stderr, "r3: cannot open --perf FILE %s\n", perf_path);
            return 2;
        }
        perf_put(hdr, (int)sizeof hdr - 1);
        atexit(perf_close);
        perf_last = perf_us();
    }
    /* Windowed or --live: the per-line flushed logs (trace.txt, vsync.txt under --live, --record) are written by
     * rt.c's writer thread, so a slow disk cannot stall the game (measured 2026-11-16: 24 fps with a 14 s stall
     * on a busy HDD vs 60 fps on an SSD). Same bytes either way. Before boot_run opens the logs and before
     * live_init (whose atexit must run first). Plain headless runs stay synchronous, as does --sync-io. */
    if ((!headless || live_dir) && !sync_io) rt_io_async(1);
    /* Same runs: the disc image is read into memory on a thread (cd.c), so a cold HDD read cannot stall the game. */
    if ((!headless || live_dir) && !sync_io) cd_preload(1);
    if (live_dir) {
        live_on = 1;
        o.flush_vsync = 1;
        if (live_init(live_dir, dump_dir, hang_secs, fault_kind, fault_frame)) {
            fprintf(stderr, "r3: cannot start live capture in %s\n", live_dir);
            return 2;
        }
    }
    live_path = live_dir;
    card1_path = card_path[0];
    InitializeCriticalSection(&records_lock);
    autosave_restart(0);
    slot_hooks.has_auto = auto_file != NULL;
    loading = o.load_state; /* on_load records it */
    o.on_disc = on_disc;    /* Maya mode and --override recipes (override.h); off: reads nothing */
    return boot_run(&o);
usage:
    fprintf(stderr,
            "usage: %s <disc.bin> <dump_dir> [--frames N] [--headless] [--no-draw] [--frame-at N]... [--rip-at N]... [--scale K]\n"
            "       [--fullscreen] [--pad-quit] [--no-load-dumps] [--debug-tools on|off] [--perf F] [--sync-io]\n"
            "       [--gfx-preset vanilla|enhanced|custom] [--post none|crt|crt-flat] [--gfx-profile F] [--launcher [--gfx-save F] [--launch-options F [--launch-choice F]] [--mods-options F [--mods-save F]]] [--launcher-return F] [--mods-id TEXT]\n"
            "       [--renderer software|hardware] [--hwr-compare F [--hwr-compare-every K]]\n"
            "       [--hd-census F --hd-model DIR] [--hd-textures off|MODEL [--hd-dump-misses DIR]]\n"
            "       [--res-scale 1..9|auto] [--pgxp on|off] [--widescreen on|off] [--gfx-fault vram-poke] [--gpucmd-verify]\n"
            "       [--assist on|off] [--atelier-skip on|off] [--maya on|off] [--rue-costume a|b|ask|christmas] [--mint-costume a|christmas] [--air-form on|off] [--assist-profile F] [--assist-save F (with --launcher)]\n"
            "       [--text-speed normal|fast|instant] [--dialog-auto off|seen|full] [--auto-delay N] [--cutscene-skip on|off] [--seen F]\n"
            "       [--input F] [--record F] [--bindings F] [--wav F] [--spu-log DIR] [--mute]\n"
            "       [--card1 F] [--card2 F] [--video-at N]... [--video-stop N]\n"
            "       [--load-state F] [--save-state-at N F]... [--state-dir DIR] [--autosave-secs N [--autosave-keep N] (with --live)]\n"
            "       [--auto-state F [--auto-state-secs N]]\n"
            "       [--live DIR [--hang-secs S] [--fault-at abort|crash|hang|hanglock|hangheap|mark|markquit:N]] [--handoff-at N [--handoff-input F | --handoff-prompt]]\n"
            "       %s --print-bindings [--bindings F]\n",
            argv[0], argv[0]);
    return 2;
}
