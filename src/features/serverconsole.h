#pragma once
/*
 * bf42patch — SERVER CONSOLE COMMANDS  (dice::ref2::ConsoleObject bridge)
 *
 * Registers custom "object.method arg..." commands with the dedicated server's
 * own console (the same dice::ref2::ConsoleObjects system the game uses for its
 * built-in commands). Once registered, the stock OldConsole::handleCommand
 * dispatcher routes matching lines to us — we do NOT hook the dispatcher.
 *
 * ── Adding a command later ────────────────────────────────────────────────
 * Three steps, all in serverconsole.cpp:
 *
 *   1. Subclass Command, set the name and arg range in the constructor:
 *
 *          struct Kick : Command {
 *              Kick() : Command("patch", "kick", 1, 1) {}   // object, method,
 *                                                            // minArgs, maxArgs
 *              bfs::string run(int argc) override {
 *                  int id = arg_int(0);
 *                  // ... do the thing ...
 *                  return reply("kicked %d", id);
 *              }
 *          };
 *
 *   2. Add one line to kCommands[] in serverconsole.cpp:
 *
 *          static Kick        s_kick;
 *          ... and list &s_kick in register_all().
 *
 *   3. Rebuild. The command is now "patch.kick <id>" in the server console.
 *
 * run() gets the already-parsed args:
 *   - arg_str(i)  -> const char*   (the i-th argument, 0-based)
 *   - arg_int(i)  -> int           (atoi of the i-th argument)
 * and returns a reply string via reply("printf fmt", ...), shown in the console.
 * Return reply("") (empty) for no output.
 *
 * ── Why this shape ────────────────────────────────────────────────────────
 * We inherit the game's ConsoleObjectBaseImpl::execute (via a thunk in our
 * vtable's execute slot). That means the GAME marshals the argument strings and
 * the reply for us; our code only ever READS argument strings and RETURNS a
 * value pointer — it never has to construct a bfs::string by value, which is the
 * one genuinely crash-prone part of this ABI. Concretely, the game's execute
 * calls our setArgFromString() for each arg (we stash a char* + int) and then
 * our executeObjectMethod() (which calls run()); getReturnValueAsString() hands
 * back the reply. See CONSOLE_FINDINGS.md.
 *
 * PORTING NOTE: this whole file is server-only (it depends on server addresses
 * and the server console). It has no Windows-client equivalent — the client
 * already has its own console-command mod (the console.cpp this was modelled on).
 */

namespace serverconsole {

/* Install every registered command into the server's console. Call once from
 * the constructor, after the console singleton exists (it is constructed by the
 * binary's own static initialisers, which run before our LD_PRELOAD constructor,
 * so calling this from the constructor is safe). */
void init();

} // namespace serverconsole
