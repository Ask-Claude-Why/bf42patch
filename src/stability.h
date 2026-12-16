#pragma once
/*
 * bf42patch — STABILITY AND SECURITY FIXES (stability.cpp)
 *
 * Community fixes for the 1.61 server (SiMPLE, Team S.W.A.T and newer ones),
 * applied at start when the server binary still has the stock bytes.
 * Conf: stability_fixes_enabled, death_bubble_crew_damage (read at start).
 */

namespace stability {

/* Apply the fixes. Called from the constructor, before the hooks. */
void init();

}
