/*
 * bf42patch — CONF RELOAD  (see conf_watch.h)
 */

#include "conf_watch.h"
#include "config.h"     // g_conf_path_shared

#include <chrono>
#include <ctime>
#include <thread>
#include <sys/stat.h>

namespace conf_watch {

void start(void (*on_change)())
{
    std::thread([on_change] {
        struct stat st;
        std::time_t last = (stat(g_conf_path_shared, &st) == 0) ? st.st_mtime : 0;
        for (;;) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            if (stat(g_conf_path_shared, &st) != 0 || st.st_mtime == last) continue;
            last = st.st_mtime;
            on_change();
        }
    }).detach();
}

} // namespace conf_watch
