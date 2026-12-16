#pragma once
/* bf42patch - CTF flag fixes (flagfix.cpp; 1+2 from uuuzbf/bf1942-patches): drop on objects,
 * respawn reset, custom return time (flag_return_time, admin.flagReturnTime). */
namespace flagfix {
void init();
void set_return_time(float secs);   /* admin.flagReturnTime; < 0 clears */
float return_time();                /* effective now, 0 = the mod value */
bool timer_active();
}
