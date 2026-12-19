#pragma once
/* bf42patch — crash report without gdb (crashlog.cpp): on a crash, bf42patch_crash.txt gets the signal,
 * registers, backtrace, raw stack with code addresses marked, the last 64 log lines and the mappings.
 * Conf: crash_report_enabled (default true). */
namespace crashlog {
void init();
/* Per frame (chat.cpp hook_updateGameLogic): re-installs the handlers now and then, in case the engine
 * set its own after start (ours then runs first and calls the engine's after writing the report). */
void ensure(void *gs);
}
