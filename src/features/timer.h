#pragma once
/*
 * bf42patch — TIMER STATE  +  TIMER PATCH
 *
 * Controls the randomized collision-update timer range applied to soldiers
 * (anti-sync). The trampoline reads g_anim_min / g_anim_max directly.
 *
 * This header is the interface: chat.cpp calls set_min / set_max without
 * knowing about the trampoline internals.
 *
 * PORTING NOTE: init() starts an inotify watcher thread (pthread) for live
 * config reload. inotify and pthread_create are the OS-specific parts of this
 * section; on Windows they become ReadDirectoryChangesW (or a poll loop) and
 * a std::thread. The trampoline itself is x86 machine code and is portable
 * between the two 32-bit x86 dedicated servers.
 */

namespace timer {

constexpr float DEFAULT_MIN = 0.5f;
constexpr float DEFAULT_MAX = 1.4667f;

/* Read by the trampoline, written atomically (x86 aligned float store).
 * The chat handler reads these for !timers and writes via set_min/set_max. */
extern volatile float g_anim_min;
extern volatile float g_anim_max;

/* Apply a new min, validating against the current max.
 * Returns an error string on failure, nullptr on success. */
const char *set_min(float v);

/* Apply a new max, validating against the current min.
 * Returns an error string on failure, nullptr on success. */
const char *set_max(float v);

/* Build the trampoline, patch the call site, read the config once, and start
 * the detached inotify watcher thread. Called once from the constructor. */
void init();

#ifdef _WIN32
/* Re-read hitbox_update_min_s / _max_s (main.cpp's conf watcher). */
void reload();
#endif

} // namespace timer
