#pragma once
/*
 * bf42patch — BUILT-IN CONF
 *
 * Writes the built-in bf42patch.conf when the conf file does not exist yet.
 */

/* Create g_conf_path_shared from the built-in conf if it is missing. */
void ensure_default_config();
