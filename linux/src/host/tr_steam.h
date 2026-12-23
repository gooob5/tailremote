#pragma once
/*
 * Steam Big Picture launcher for game streaming.
 *
 * When a viewer asks for it (launch URL parameter steam=1) or the host owner
 * turned on "steam-on-connect", the first viewer to connect makes the host
 * open Steam's Big Picture mode, so the stream shows a console-style
 * interface the Steam Deck's controller can drive. Runs as the user; nothing
 * here needs root.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    TR_STEAM_NONE = 0,
    TR_STEAM_NATIVE,   /* steam executable (deb, apt, snap) */
    TR_STEAM_FLATPAK,  /* com.valvesoftware.Steam, started with flatpak run */
} tr_steam_kind_t;

/* Look for Steam in path_env (a PATH string; the usual distro locations are
 * tried too). For a Flatpak install exe_out is the flatpak executable. The
 * Flatpak app is looked for under home and system_flatpak_dir (NULL = the
 * default /var/lib/flatpak). */
tr_steam_kind_t tr_steam_detect_in(const char *path_env, const char *home, const char *system_flatpak_dir,
                                   char *exe_out, size_t cap);

/* Same, for this process's PATH and HOME. */
tr_steam_kind_t tr_steam_detect(char *exe_out, size_t cap);
bool tr_steam_available(void);

/* A Steam client process (comm "steam") is running, looking in proc_dir
 * (normally /proc). Steam then owns controller input on the host. */
bool tr_steam_running_in(const char *proc_dir);
bool tr_steam_running(void);

/* Build the command: argv[0] = exe. Returns the argument count, 0 if none. */
int tr_steam_command(tr_steam_kind_t kind, const char *exe, const char *argv_out[6]);

/* True when a new launch is allowed: none yet, or min_gap_ms has passed. */
bool tr_steam_gap_ok(uint64_t last_ms, uint64_t now_ms, uint64_t min_gap_ms);

/* Open Big Picture (steam steam://open/bigpicture) detached from the host.
 * Starts Steam if it is not running. Skipped, and false returned, if Steam is
 * missing or a launch happened in the last 60 s (a viewer that reloads must
 * not pull a running game back to the Big Picture menu). */
bool tr_steam_launch_bigpicture(void);

/* Close what a streaming session started, as Moonlight does when you quit:
 * ask every game process Steam started (environment SteamGameId, same user)
 * to end, then close Big Picture. Looks in proc_dir for the processes.
 * Returns how many game processes were signalled; their pids go in pids_out
 * (up to max). tr_steam_close_session() is the real one: the same, on /proc,
 * and it also sends steam://close/bigpicture. */
int tr_steam_signal_games_in(const char *proc_dir, int sig, int *pids_out, int max);

/* Notes in `path` which running game a viewer started (its processes and their start times), so that a
 * restarted host still knows it is not a game of whoever sits at this machine. */
bool tr_steam_note_game_in(const char *proc_dir, const char *path);
/* True when a game noted there still runs. */
bool tr_steam_noted_game_in(const char *proc_dir, const char *path);
int tr_steam_close_session(void);
/* Ask every game to end, and force those still there a little later. Big Picture stays. */
int tr_steam_close_games(void);
bool tr_steam_launch_app(const char *appid);

/* Start a program that outlives the host (its own systemd scope, no inherited descriptors). argv[0] is a full path. */
bool tr_steam_spawn(const char *const *argv);

/* This machine's own game settings back in place of the Deck's (trprofile.py); NULL: every game that isn't running. */
void tr_steam_profile_restore(const char *appid);

/* Frame limit for games while streaming (0 = none), through MangoHud's config
 * file, which it re-reads while a game runs. */
void tr_steam_fps_cap(int fps);

/* The process's SteamGameId (not "" or "0"). The whole environment is read:
 * Steam/Proton environments are far larger than one buffer. */
bool tr_steam_proc_gameid(const char *proc_dir, const char *pid, char *out, size_t cap);
/* A non-Steam shortcut's 64-bit game id gives the 32-bit app id that Steam's
 * client and logs use (returns true); any other id is copied unchanged. */
bool tr_steam_client_appid(const char *gameid, char *out, size_t cap);

#ifdef __cplusplus
}
#endif
