#pragma once
/*
 * bf42patch — ARTILLERY GHOST FIX / VEHICLE LOGGING
 *
 * Merged from vehicle_logger.cpp. Hooks enterVehicle, exitVehicle and
 * getRelevantObjects to:
 *   - log every vehicle enter/exit with root pointers
 *   - refcount artillery-capable vehicles (PCOs with getArtPos)
 *   - force-ghost art vehicles that are OUTSIDE view distance, so every client
 *     always knows where the artillery is, even if the vehicle is out of their
 *     normal ghost range
 *
 * Toggle: art_fix_enabled = true|false in bf42patch.conf
 *         Re-read every 5 seconds (from the getRelevantObjects hook), no
 *         restart needed.
 *
 * NOTE: the old forward-declaration block also exposed load_config(). It was
 * never called from outside this section — check_config() and init() are the
 * only callers — so it stays internal.
 */

namespace artfix {

/* Install the enterVehicle / exitVehicle / getRelevantObjects hooks and do the
 * first config read. Called once from the constructor. */
void init();

} // namespace artfix
