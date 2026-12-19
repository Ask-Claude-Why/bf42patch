#pragma once
/*
 * bf42patch — CALLING THE GAME'S C++ CODE ON BOTH PLATFORMS
 *
 * A member function of the game takes `this` differently per compiler:
 *   Linux (GCC):   `this` is the first argument on the stack (cdecl)
 *   Windows (MSVC): `this` is in ECX, the function pops its own arguments
 *                  (thiscall)
 * Declare game functions, and hooks that replace them, with BF_THISCALL and
 * `this` as the first parameter; the compiler then does the right thing on
 * both. Example:
 *
 *   using getClient_fn = void *(BF_THISCALL *)(void *gameServer, int id);
 *   static void BF_THISCALL hook_update(void *gameServer, float dt);
 */

#ifdef _WIN32
#  define BF_THISCALL __attribute__((thiscall))
#else
#  define BF_THISCALL
#endif
