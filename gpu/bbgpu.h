/* C interface of the GPU library (gpu/): shadPS4's Liverpool/Vulkan video core,
 * GnmDriver, VideoOut and kernel event queues, adapted to the native loader. */
#ifndef BBGPU_H
#define BBGPU_H
#include <stddef.h>
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
typedef struct {
    const char *title;          /* window title */
    const char *serial;         /* CUSA id, names the pipeline cache */
    const char *user_dir;       /* pipeline cache/logs directory */
    uint32_t sdk_version;       /* from the eboot's procparam */
    uint32_t psf_attributes;    /* param.sfo ATTRIBUTE */
    int32_t width, height;      /* initial window size */
} BbGpuConfig;
/* Registers kernel event queues (needed with or without graphics). */
void bbgpu_register_kernel(void);
/* Co-op: the game folder and param.sfo identity for the network and PSN libraries. */
void bbnet_configure(const char *app0, const char *serial, const char *title, const char *app_ver);
/* Creates window, Vulkan device, presenter and GPU command processor. */
int bbgpu_init(const BbGpuConfig *config);
/* Function for an imported NID ("NID#lib#mod"), or 0 when the GPU library does not provide it. */
uintptr_t bbgpu_resolve(const char *scoped_nid);
/* Called first by the loader's SIGSEGV handler: 1 when a GPU page-tracking fault was handled. */
int bbgpu_handle_fault(void *ucontext, void *address);
/* BB_WRITE_LOG=1: prints the logged GPU-side writes to guest memory near the fault. */
void bbgpu_dump_guest_writes(void *ucontext);
/* U3's heap frees the block whose data this is (header at address-0x10): noted for the GPU's
 * read-backs, which leave the heap's own bytes in free blocks alone. Lock-free, any thread. */
void bbgpu_note_guest_free(uintptr_t address, uint64_t size);
/* Keyboard text entry through the game window (IME dialog). begin returns 0 when
 * no window exists; poll returns 0 typing, 1 confirmed, 2 cancelled (UTF-8 text). */
int bbgpu_text_input_begin(const char *initial_utf8, const char *prompt_utf8);
int bbgpu_text_input_poll(char *out_utf8, uint64_t size);
/* 1 while the in-game settings menu is open: the game's pad input is held neutral. */
int bbgpu_overlay_captures_input(void);
/* The game's save list (sceSaveDataDialog list mode), shown by the overlay (ported from BilalReloaded's port, PR #349
 * by the-best-is-best). begin: `count` UTF-8 labels (a line break between lines), pictures (PNG paths, NULL = none), the
 * focused entry, and the first entry that can be deleted (-1 none); 0 when no window can show it. sections (NULL =
 * none): a heading drawn above an entry (NULL or "" = none), starting a group. An entry's first line is its name
 * (drawn brighter), the lines after it its details. poll: -1 still open, -2 cancelled, <= -3 delete entry -3 - n
 * (the list is closed: begin again), else the chosen entry. cancel: the game closed the dialog. */
int bbgpu_choice_begin(const char *title, const char *const *labels, const char *const *pictures,
                       const char *const *sections, int count, int focus, int deletable_from);
int bbgpu_choice_poll(void);
void bbgpu_choice_cancel(void);
/* Save pictures (bbport_thumbnail.cpp): writes the last picture of the game in play to `path` as PNG; 1 written,
 * 2 waits for play to go on (written later), 0 none. pause: Options was pressed (a save made from that menu gets
 * the picture from before it). */
int bbgpu_thumbnail_save(const char *path);
void bbgpu_thumbnail_pause(void);
/* runtime_checkpoint.c: a jump to a checkpoint, like a load for the save pictures. */
void bbgpu_thumbnail_jump(void);
/* runtime_services.c: a save picked in the pause menu's Save game list (a save by hand: it gets a picture). */
void bbgpu_thumbnail_by_hand(void);
/* 1 while the full-screen shader preparation page shows (the game runs behind it). */
int bbgpu_preparation_screen(void);
/* 1 once after the game's window came back from the background while it was in gameplay (BB_PAUSE_ON_FOCUS_LOST=1;
 * the game stood still meanwhile): runtime_pad.c opens the game's pause menu then. */
int bbgpu_take_back_request(void);
/* The game reads the controller (counted for the low latency log, BB_REFLEX_LOG=1). */
void bbgpu_input_sample(void);
/* probe.c, low latency mode (NVIDIA Reflex / AMD Anti-Lag 2, BB_LOW_LATENCY): whether the game's frame start was
 * found and hooked (once, after the code patches, before the game runs), and each frame start: the game's own frame
 * number (g_frameState.m_frameCount) and KickJob's lastFrameNumber then (UINT64_MAX: not known). May sleep there
 * until the GPU is ready for the next frame. */
void bbgpu_game_frame_source(int found);
void bbgpu_game_frame_start(uint64_t frame, uint64_t kicked);
/* Right after bbgpu_game_frame_start: ns from now to that frame's present target (0: none; even presents), for the
 * paced frame clock. */
int64_t bbgpu_present_lead_ns(void);
/* The game frame for a report line (core/libraries/videoout/game_frame.h): "game frame N" or, full, "game frame N
 * started, S submitted, P presented" ("game frame unknown" without the number). Writes into out, returns it. Only
 * loads; safe in the fault handler. */
const char *bbgpu_game_frame_text(char *out, size_t size, int full);
/* The shader cache's last writes, before the process ends without destructors (runtime_quit). */
void bbgpu_prepare_exit(void);
/* Right before the process ends itself (TerminateProcess: runtime_quit, a fault, a restart, the window's close):
 * every present hold a host thread must release (even presents, BB_EVEN_RELEASE=3) is released, else the process
 * could stay as an unkillable zombie behind a GPU wait no one signals. Any thread, the fault handler too; ~100 ms
 * at most. */
void bbgpu_release_presents(void);
/* Button prompts (button_prompts.cpp), the device used last: 0 keyboard or mouse (pictures of the
 * bound keys), 1 a PlayStation controller (the game's own buttons), 2 an Xbox or other controller
 * (Xbox buttons). */
void bbgpu_prompts_controller(int device);
/* 1 while a "stick left and right" prompt (U1's statue puzzle) was drawn in the last ms milliseconds. */
int bbgpu_stick_side_recent(int ms);
/* Mouse controls: look=1 captures the cursor while the game window has the focus (relative
 * mode). sample returns the motion (pixels) and wheel steps since the last call and the held
 * buttons (1 left, 2 right, 4 middle, 8 X1, 16 X2); 1 while the cursor is captured. */
void bbgpu_mouse_configure(int look);
/* Heading (degrees, about the vertical axis) of the camera the game last rendered with and how old
 * it is; 0 before the first frame with a known camera. */
int bbgpu_camera_yaw(float *yaw_degrees, double *age_seconds);
int bbgpu_mouse_sample(float *dx, float *dy, uint32_t *buttons, int *wheel);
/* Mouse look (src/runtime_mouselook.c): the motion (pixels) since the last take, for a camera hook taking it
 * when the game updates its camera; motion older than 250 ms is dropped. 1 while the cursor is captured. */
int bbgpu_mouse_take_look(float *dx, float *dy);
/* The game window is in front (Windows; 1 without a window): the controller is read only then. */
int bbgpu_window_foreground(void);
/* The controller is also read while another window is in front (the launcher's and the in-game menu's "Keep the
 * controller working in the background", BB_PAD_BACKGROUND=1 at start; bbport_live.h). */
int bbgpu_pad_background(void);
/* The game gets a local player name instead of 'signed out' (the launcher's and the in-game menu's "Skip the friends'
 * stats notice", BB_OFFLINE_NPID=1 at start; bbport_live.h). */
int bbgpu_offline_npid(void);
/* The mouse in the game menus (src/runtime_menumouse.c, by antikmewzik): open=1 while a menu is on screen (the cursor is
 * given back and shown, mouse look's capture waits); the cursor's look: 0 the arrow, 1 over something that answers a
 * click (the hand), 2 the left button held. */
void bbgpu_menu_cursor(int open);
void bbgpu_set_cursor(int state);
/* How the frame last presented sits in the picture: 0 shown at 16:9 in the middle; 1 filling it (a widened gameplay
 * frame, its UI squeezed back to 16:9 by runtime_ultrawide_scale); 2 filling it with its 16:9 layout stretched (Always
 * fill's menus). For 1 and 2 the position (x, y) and size (w, h) in the picture (after bbgpu_window_to_picture) become
 * those in the filling frame, which is letterboxed in a picture of another shape than the start's. */
int bbgpu_frame_fills_window(float *x, float *y, int *w, int *h);
/* The menu mouse: a cursor position (x, y) in the window's coordinates and the window's size (w, h) become the position
 * in the game's picture and the picture's size. Unchanged when the picture is the whole window; a fullscreen picture
 * below the screen's size (BB_FULLSCREEN_RES) is shown scaled with bars where its shape differs. */
void bbgpu_window_to_picture(float *x, float *y, int *w, int *h);
/* 1 while the Enter of an Alt+Enter (window <-> fullscreen) is still held: the game must not see it. */
int bbgpu_window_enter_swallowed(void);
/* In-game trophy notice (the overlay draws it for a few seconds, one at a time): grade 1 platinum,
 * 2 gold, 3 silver, 4 bronze; png is the trophy's icon (a PNG file) or empty. */
void bbgpu_trophy_notify(int grade, const char *game, const char *name, const void *png, uint64_t png_size);
/* A save the game wrote did not reach the disk (runtime_file.c, once a session): a notice like the trophy's, with the
 * file (a guest path) and the reason. */
void bbgpu_save_failed_notice(const char *file, const char *why);
/* The player is aiming (called while the aiming camera runs): BB_DOF=aim leaves out the game's
 * depth of field until shortly after the last call. */
void bbgpu_note_aiming(void);
/* Number of symbols registered by the vendored libraries (diagnostics). */
unsigned bbgpu_symbol_count(void);
/* Set by the host before bbgpu_init: prints every thread's stack (the GPU stall report calls it
 * once, so a deadlock between the port's threads shows where each one waits). */
extern void (*bbgpu_thread_stack_dump)(const char *reason);
#ifdef __cplusplus
}
#endif
#endif
