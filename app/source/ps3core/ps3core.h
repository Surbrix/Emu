#pragma once
// ps3core.dll: RPCS3's PlayStation 3 emulation (rpcs3.net, GPL-2.0) built as a library and run inside our app, the way
// GameCube runs dolphin_libretro.dll. No rpcs3.exe, no Qt: the PS3's GPU (Vulkan) draws into a child window of ours,
// sound plays through RPCS3's Cubeb/XAudio2 backend, controllers through RPCS3's pad handlers (XInput/SDL/DualShock).
// Built from D:\EmulatorBuild\rpcs3 by tools\build-ps3core.bat. Loaded with LoadLibrary by desktop/src/ps3/ps3_rpcs3.c.
// All calls from our main thread (the one that called ps3core_init), except where noted.

#ifdef __cplusplus
extern "C" {
#endif

#ifdef PS3CORE_BUILD
#define PS3CORE_API __declspec(dllexport)
#else
#define PS3CORE_API
#endif

enum { PS3CORE_API_VERSION = 4 };
enum { PS3CORE_STOPPED = 0, PS3CORE_BOOTING, PS3CORE_RUNNING, PS3CORE_PAUSED };

// config_dir = RPCS3's portable folder (firmware, dev_hdd0, config\, savestates), e.g. ...\desktop\build\ps3-core\.
// Returns PS3CORE_API_VERSION, 0 on failure.
typedef int (*ps3core_init_fn)(const char *config_dir);
// window = HWND the game is drawn into (our child window). Returns 0 or RPCS3's boot error text in error.
typedef int (*ps3core_boot_fn)(const char *path, void *window, char *error, int error_size);
typedef void (*ps3core_pump_fn)(void);           // runs RPCS3's "main thread" jobs; call every frame
typedef int (*ps3core_state_fn)(void);           // PS3CORE_*
typedef void (*ps3core_stop_fn)(void);           // graceful shutdown (saves configs, closes files)
typedef void (*ps3core_pause_fn)(int paused);
typedef int (*ps3core_savestate_fn)(int reload); // reload = continue from the state at once (re-reads the config)
typedef double (*ps3core_fps_fn)(void);
typedef const char *(*ps3core_text_fn)(void);    // title / serial of the running game ("" when none)
typedef void (*ps3core_shutdown_fn)(void);
typedef void (*ps3core_key_fn)(int vk, int down);  // Windows virtual-key code for RPCS3's keyboard pads (any thread)
typedef void (*ps3core_focus_fn)(int focused);    // our window has the focus: controllers count (any thread)
typedef void (*ps3core_volume_fn)(int percent);   // RPCS3's master volume 0..100, live (any thread)
enum { PS3CORE_FRAME_LIMIT_TOGGLE = 1, PS3CORE_HOME_MENU = 2 };   // the game window hotkeys of rpcs3.exe
typedef int (*ps3core_hotkey_fn)(int which);      // returns the new state (frame limit off = 1)
// Installs a PS3 firmware file (PS3UPDAT.PUP) or a game/update/DLC package (.pkg) into RPCS3's folder, on a worker
// thread (no game may be running). Poll ps3core_install_poll every frame: it also finishes the job on our thread.
enum { PS3CORE_INSTALL_IDLE = 0, PS3CORE_INSTALL_RUNNING, PS3CORE_INSTALL_OK, PS3CORE_INSTALL_FAILED };
typedef int (*ps3core_install_start_fn)(const char *path);   // 1 started, 0 not (busy, game running)
typedef int (*ps3core_install_poll_fn)(int *percent, char *message, int message_size);   // PS3CORE_INSTALL_*

PS3CORE_API int ps3core_init(const char *config_dir);
PS3CORE_API int ps3core_boot(const char *path, void *window, char *error, int error_size);
PS3CORE_API void ps3core_pump(void);
PS3CORE_API int ps3core_state(void);
PS3CORE_API void ps3core_stop(void);
PS3CORE_API void ps3core_pause(int paused);
PS3CORE_API int ps3core_savestate(int reload);
PS3CORE_API double ps3core_fps(void);
PS3CORE_API const char *ps3core_title(void);
PS3CORE_API const char *ps3core_serial(void);
PS3CORE_API void ps3core_shutdown(void);
PS3CORE_API void ps3core_key(int vk, int down);
PS3CORE_API void ps3core_focus(int focused);
PS3CORE_API void ps3core_volume(int percent);
PS3CORE_API int ps3core_hotkey(int which);
// Co-op stream (api 2): the renderer's finished frames, BGRA at the game's render size (any thread).
typedef void (*ps3core_capture_fn)(int on);
typedef int (*ps3core_frame_fn)(void *dst, int dst_size, int *width, int *height);   // 1 = new frame copied
PS3CORE_API void ps3core_capture(int on);
PS3CORE_API int ps3core_frame(void *dst, int dst_size, int *width, int *height);
// Real analog sticks for a player whose pad is the keyboard pad (co-op Player 2: player = 1). packed = 4 bytes
// LX, LY, RX, RY, 0..255, 128 = centre, down/right = higher; 0 = off (sticks from keys only). Any thread.
typedef void (*ps3core_sticks_fn)(int player, unsigned packed);
PS3CORE_API void ps3core_sticks(int player, unsigned packed);
PS3CORE_API int ps3core_install_start(const char *path);
PS3CORE_API int ps3core_install_poll(int *percent, char *message, int message_size);
// Compile progress (api 3): booting the firmware's dev_flash folder compiles the whole System Menu and
// stops (RPCS3's cache builder); these count its modules and their compile chunks. Any thread.
typedef void (*ps3core_progress_fn)(int *files_done, int *files_total, int *parts_done, int *parts_total);
PS3CORE_API void ps3core_progress(int *files_done, int *files_total, int *parts_done, int *parts_total);
// System Menu entries for disc games (api 4). RPCS3 has no Blu-ray drive the System Menu can see, so each disc game
// (a PS3 disc image .iso or a disc folder holding PS3_GAME, one path per line in list) gets a game entry on the PS3's
// hard drive: dev_hdd0/game/<E + title id minus its first letter>, with the disc's PARAM.SFO (CATEGORY DG), icon,
// backgrounds, sound, and EMULATOR_DISC.TXT = the disc's path. Starting it in the System Menu boots that disc (with
// the game's own config) like our library does (our change in sys_process.cpp). Entries whose disc is no longer in
// the list are removed (only folders holding EMULATOR_DISC.TXT). Returns the number of entries. Call before booting
// vsh.self. ps3core_title / ps3core_serial follow whatever runs now (a game started from the System Menu).
typedef int (*ps3core_menu_games_fn)(const char *list);
PS3CORE_API int ps3core_menu_games(const char *list);
// Tooling: decrypts a SELF/SPRX (firmware module, disc EBOOT) to a plain ELF/PRX file, like RPCS3's "Decrypt PS3
// Binaries". 1 = written.
PS3CORE_API int ps3core_decrypt(const char *in, const char *out);
// Frame generation (optional export, 2026-12-11): 1 = show a motion-interpolated picture between game frames for
// games running at 16-40 fps (30 fps -> 60 pictures/s, about half a frame more delay). Live, any thread.
// Returns the number of generated pictures so far.
typedef unsigned long long (*ps3core_framegen_fn)(int on);
PS3CORE_API unsigned long long ps3core_framegen(int on);

#ifdef __cplusplus
}
#endif
