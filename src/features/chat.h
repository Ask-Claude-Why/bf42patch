#pragma once
#include <string>
#include <vector>
/*
 * bf42patch — CHAT PATCH  +  GAME-START ANNOUNCE
 *
 * Hooks the game's handleChatMessage to implement in-game chat commands, and
 * provides the outbound message primitives every other section uses to talk
 * to players.
 *
 * Commands (case-insensitive):
 *   Private (sender only):   !info  !com  !rules  !pingcom  !addping  !latency  !hz
 *   Broadcast (everyone):    !timers  !min <val>  !max <val>
 *
 * Additional private-command prefixes can be listed in the private_commands
 * key of bf42patch.conf; their input text is suppressed and not EventLogged.
 *
 * IMPLEMENTATION NOTE: the captured engine function pointer (g_orig), the live
 * game-server pointer (g_server) stay internal to chat.cpp (except the
 * extern g_server declaration below).
 */

namespace chat {

/* Install the handleChatMessage trampoline. Called once from the constructor,
 * before gamestart::init(). */
void init();

/* Read the chat keys of bf42patch.conf (rules_line, private_commands,
 * debug_commands_enabled). Called at start and on every conf reload. */
void reload();

/* Set the private_commands list (comma separated prefixes). */
void load_private_commands(const char *csv);

/* The !rules reply: the rules_line values in conf order (max 16). Called by the
 * shared config reader on every (re)load; thread-safe. */
void set_rules(const std::vector<std::string> &lines);

/* Send a private (sender-only) grey chat line to one player.
 * Used by the spectator toggles and the Plus version warnings. */
void send_to_player(int playerId, const char *text);

/* The GameServer* (from updateGameLogic, main thread). */
extern volatile void *g_server;

/* Broadcast a grey server message (clientId = -1) to everyone, built from
 * scratch. No-op until the server pointer has been captured on the main game
 * thread. Currently has no callers outside chat.cpp, but it is the intended
 * path for any subsystem that needs to announce without an incoming packet. */
void broadcast_server(const char *text);

/* true once broadcast_server can send (hook installed, server pointer captured). */
bool can_broadcast();

/* Debug commands (!pingcom !addping !latency !hz !timers !min !max), off by default.
 * conf: debug_commands_enabled (from the conf parser); console: admin.debugCommands. */
void set_debug_commands_conf(bool on);
void set_debug_commands_console(bool on);
bool debug_commands();

/* Write a server broadcast line to the chat log / EventLog (as the game's own). */
void log_server_broadcast(const char *text);

} // namespace chat

namespace gamestart {

/* Install the updateGameLogic trampoline. Called
 * once from the constructor, after chat::init().
 *
 * hook_updateGameLogic runs every server frame and is where plusver::tick()
 * is driven from. */
void init();

} // namespace gamestart
