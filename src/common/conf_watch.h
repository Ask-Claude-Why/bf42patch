#pragma once
/*
 * bf42patch — CONF RELOAD
 *
 * Checks bf42patch.conf about once a second and calls the given function when
 * the file changed. (On Linux latency.cpp still has its own watcher.)
 */

namespace conf_watch {

/* Start the watcher thread. `on_change` runs on that thread. */
void start(void (*on_change)());

}
