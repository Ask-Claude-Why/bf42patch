#pragma once
/*
 * bf42patch — SHARED CONFIG
 *
 * One config file (bf42patch.conf) feeds the timer, latency, net, chat, and
 * plusver sections. Override the path with the BF42_CONF env var.
 */

#include "logging.h"   // g_log_enabled, gprintf, gfprintf — re-exported for convenience

/* The resolved config path, filled by resolve_conf_path(). Every section that
 * reads the config uses this buffer. */
extern char g_conf_path_shared[4096];

/* Resolve the config path from $BF42_CONF (or the default "bf42patch.conf")
 * into g_conf_path_shared. Called once, first thing, from the constructor. */
void resolve_conf_path();

/* Re-read just the logging_enabled key and update g_log_enabled. Cheap; called
 * at startup and on every latency hot-reload so the toggle takes effect live. */
void read_logging_flag();
