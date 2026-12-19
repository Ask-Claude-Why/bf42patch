#pragma once
/*
 * bf42patch — BOT PROJECTILE CRASH FIX   (namespace aifix)
 *
 * Stock bug: the AI keeps a raw Projectile* per bot for its indirect shots
 * (AICollisionHandler::addBotProjectile). The slot is only cleared when the
 * bot is told about the shot's end — and that is skipped when the bot is dead
 * or deactivated by then. The projectile is deleted anyway, the slot keeps
 * pointing at freed memory, and AICollisionHandler::updateBotProjectiles
 * calls a virtual on it every AI frame: a random crash (EIP 0 / garbage)
 * as soon as that memory is reused.
 *
 * Fix: when a Projectile is destroyed, any bot slot still pointing at it is
 * cleared (exactly what the stock removeBotProjectile does).
 *
 * Second fix, bot shot memory: BotMain::reset frees the bot's remembered shots
 * (FireObjects) but keeps a map that still points at them; updateMemory then
 * reads freed memory (a rare crash with many bots). After reset the map is
 * emptied too.
 *
 * Config (bf42patch.conf, live reload):
 *   ai_projectile_fix_enabled  = true
 *   ai_fire_memory_fix_enabled = true
 */

namespace aifix {

void init();     /* install the destructor hooks; called once from the constructor */
void reload();   /* re-read ai_projectile_fix_enabled / ai_fire_memory_fix_enabled */

} // namespace aifix
