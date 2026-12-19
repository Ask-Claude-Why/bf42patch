#pragma once
/*
 * bf42patch — FEATURES IN THIS BUILD (Linux: all of them)
 *
 * Code that calls into another feature (chat commands, the frame hook) checks
 * these, so a platform can build a feature only once it is ported. The
 * Windows list is windows/platform_features.h.
 */

#define BF_HAVE_TIMER       1   /* timer.cpp:      !timers !min !max          */
#define BF_HAVE_LATENCY     1   /* latency.cpp:    !pingcom !comsettings      */
#define BF_HAVE_SPECTATOR   1   /* spectator.cpp:  !addping !latency, player.txt */
#define BF_HAVE_NETFIX      1   /* netfix.cpp:     !hz                        */
#define BF_HAVE_MAPVOTE     1   /* mapvote.cpp:    !mapvote !showmv !botsoff !botson */
#define BF_HAVE_PLAYERINFO  1   /* playerinfo.h:   player name / keyhash by id */
#define BF_HAVE_PLUSVER     1   /* plusver.cpp:    Plus version warnings (frame hook) */
#define BF_HAVE_MAXPLAYERS  1   /* maxplayers.cpp: frame hook                 */
#define BF_HAVE_CRASHLOG    1   /* crashlog.cpp:   frame hook                 */
#define BF_HAVE_NET         1   /* net.cpp:        !info line                 */
#define BF_HAVE_ARTFIX      1   /* artfix.cpp:     !info line                 */
#define BF_HAVE_FLAGFIX     1   /* flagfix.cpp:    admin.flagReturnTime       */
#define BF_HAVE_CTFFIX      1   /* ctffix.cpp:     game.assaultTeam (Windows) */
