/*
 * bf42patch — BUILT-IN CONF  (see default_conf.h)
 *
 * The built-in conf is bf42patch.conf from the repository root, put in by the
 * build script as default_conf.inc (a raw string). Edit bf42patch.conf, never
 * the generated file.
 */

#include "default_conf.h"
#include "config.h"      // g_conf_path_shared, gfprintf

#include <cstdio>

void ensure_default_config()
{
    if (FILE *probe = std::fopen(g_conf_path_shared, "r")) { std::fclose(probe); return; }

    FILE *f = std::fopen(g_conf_path_shared, "w");
    if (!f) {
        gfprintf(stderr, "[bf42patch] cannot create default config %s\n", g_conf_path_shared);
        return;
    }
    static const char kDefault[] =
#include "default_conf.inc"
        ;
    std::fwrite(kDefault, 1, sizeof(kDefault) - 1, f);
    std::fclose(f);
    gfprintf(stderr, "[bf42patch] created default config: %s\n", g_conf_path_shared);
}
