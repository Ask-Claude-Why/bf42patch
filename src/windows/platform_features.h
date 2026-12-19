#pragma once
/*
 * bf42patch — FEATURES IN THIS BUILD (Windows: the ported ones)
 *
 * Set a feature to 1 when it is ported: its addresses are in
 * windows/addresses.h and its .cpp is in build-windows.sh. See
 * linux/platform_features.h for what each one covers.
 */

#define BF_HAVE_TIMER       1
#define BF_HAVE_LATENCY     1
#define BF_HAVE_SPECTATOR   1
#define BF_HAVE_NETFIX      1
#define BF_HAVE_MAPVOTE     1
#define BF_HAVE_PLAYERINFO  1
#define BF_HAVE_PLUSVER     1
#define BF_HAVE_MAXPLAYERS  1
#define BF_HAVE_CRASHLOG    1
#define BF_HAVE_NET         1
#define BF_HAVE_ARTFIX      1
#define BF_HAVE_FLAGFIX     1
#define BF_HAVE_CTFFIX      1
