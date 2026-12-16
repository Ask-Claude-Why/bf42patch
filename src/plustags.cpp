/*
 * bf42patch — BF42PLUS SERVER SETTINGS  (plustags.cpp)
 *
 * The BF42Plus client mod turns some features on when it finds tags in the server's welcome message
 * (bf42plusplus src/settings.cpp ServerSettings::parseFromText): "%NAME&key=value&flag~", NAME is
 * 3DM (mine markers), 3DS (supply depot markers), 3DCP (control point markers), 3DO (markers on one
 * object template) or UI (spawn screen / briefing / restart / enemy name tags).
 * Without this module an admin has to type those tags into game.setServerWelcomeMessage by hand.
 *
 * Here they come from bf42patch.conf (plus_* keys, read again for every joining player, so a change
 * applies to the next join). GameServer::authentificationOk (0x08139950) sends each stock welcome line
 * as a WelcomeMsgEvent (max 63 characters, line index < 10); after it runs, the tags are sent the same
 * way to that player as extra welcome lines, packed into as few lines as fit.
 * Note: the welcome text is shown in the game, so players see the tag lines too.
 */
#include "config.h"

#include <cctype>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <sys/mman.h>
#include <unistd.h>
#include <vector>

namespace plustags {
namespace {

constexpr uintptr_t kAuthOk     = 0x08139950;   // GameServer::authentificationOk(this, int, int connId)
constexpr uintptr_t kGetClient  = 0x08134250;   // GameServer::getClient(this, int) const -> ClientConnection*
constexpr uintptr_t kAddEvent   = 0x0812d610;   // GameEventManager::addEvent(this, StreamableEvent const&)
constexpr uintptr_t kWelcomeVt  = 0x0871a088;   // WelcomeMsgEvent vtable (from its constructor, 0x0811f8c0)
constexpr uintptr_t kSetup      = 0x08716b64;   // dice::bf::setup; +0x318 = number of welcome lines
const uint8_t kExpect[5] = { 0x55, 0x89, 0xE5, 0x57, 0x56 };   // push ebp; mov ebp,esp; push edi; push esi

uint8_t g_tramp[16];
typedef void (*fn_auth_t)(void *, int, int);

// WelcomeMsgEvent as its constructor lays it out: vtable, +8 0, +0xc line index, +0x10 text[64], +0x50 length.
struct WelcomeEv { const void *vt; uint32_t f4, f8; int index; char text[64]; int len; uint8_t pad[44]; };

bool truthy(const std::string &v) { return v == "true" || v == "1" || v == "yes" || v == "on"; }

// Text values must not contain the tag syntax characters.
std::string clean(const std::string &s)
{
    std::string o;
    for (char c : s) if (c != '%' && c != '~' && c != '&' && c != '=') o += c;
    return o;
}

std::string trim(const std::string &s)
{
    size_t a = s.find_first_not_of(" \t\r\n"), b = s.find_last_not_of(" \t\r\n");
    return a == std::string::npos ? "" : s.substr(a, b - a + 1);
}

std::vector<std::string> split_commas(const std::string &s)
{
    std::vector<std::string> v; size_t p = 0;
    while (true) {
        size_t c = s.find(',', p);
        v.push_back(trim(s.substr(p, c == std::string::npos ? std::string::npos : c - p)));
        if (c == std::string::npos) break;
        p = c + 1;
    }
    return v;
}

// Read the plus_* keys and build the tags, in conf order where it matters.
std::vector<std::string> build_tags()
{
    std::vector<std::string> tags;
    bool mines = false, depots = false, cps = false;
    std::string m_dist, m_color, m_text, skid;
    bool intp_fix = false;
    bool ui_death = true, ui_join = true, ui_restart = true, ui_brief = false, ui_names = true;
    std::vector<std::string> objects, raw;

    FILE *f = fopen(g_conf_path_shared, "r");
    if (!f) return tags;
    char line[512];
    while (fgets(line, sizeof line, f)) {
        std::string l = trim(line);
        if (l.empty() || l[0] == '#') continue;
        size_t eq = l.find('=');
        if (eq == std::string::npos) continue;
        std::string k = trim(l.substr(0, eq)), v = trim(l.substr(eq + 1));
        if      (k == "plus_mine_markers")            mines = truthy(v);
        else if (k == "plus_mine_markers_distance")   m_dist = v;
        else if (k == "plus_mine_markers_color")      m_color = v;
        else if (k == "plus_mine_markers_text")       m_text = v;
        else if (k == "plus_supply_depot_markers")    depots = truthy(v);
        else if (k == "plus_control_point_markers")   cps = truthy(v);
        else if (k == "plus_object_marker" && !v.empty()) objects.push_back(v);
        else if (k == "plus_spawn_screen_on_death")   ui_death = truthy(v);
        else if (k == "plus_spawn_screen_on_join")    ui_join = truthy(v);
        else if (k == "plus_faster_restart")          ui_restart = truthy(v);
        else if (k == "plus_skip_briefing")           ui_brief = truthy(v);
        else if (k == "plus_enemy_nametags")          ui_names = truthy(v);
        else if (k == "plus_tag" && !v.empty())       raw.push_back(v);
        else if (k == "enchanted_skid_marks")         skid = v;
        else if (k == "too_high_speed_vertical_interpolation_fix") intp_fix = truthy(v);
        else if (k == "enchanted_interpolation") {       // old name: off / a number = fix on
            std::string w = v; for (auto &c : w) c = (char)tolower((unsigned char)c);
            intp_fix = (w == "off" || (!w.empty() && isdigit((unsigned char)w[0])));
        }
    }
    fclose(f);

    if (mines) {
        std::string t = "%3DM";
        if (!m_dist.empty())  t += "&D=" + std::to_string(atoi(m_dist.c_str()));
        if (!m_color.empty()) t += "&C=" + clean(m_color);
        if (!m_text.empty())  t += "&T=" + clean(m_text);
        tags.push_back(t + "~");
    }
    // (BF42Plus 2.1 reads a D= on 3DS/3DCP into the MINE distance, so no distance is sent for these)
    if (depots) tags.push_back("%3DS~");
    if (cps)    tags.push_back("%3DCP~");
    for (const auto &o : objects) {
        // plus_object_marker = template, text, distance, color, all teams (yes/no), show distance (yes/no)
        auto p = split_commas(o);
        if (p.empty() || p[0].empty()) continue;
        std::string t = "%3DO&t=" + clean(p[0]);
        if (p.size() > 1 && !p[1].empty()) t += "&T=" + clean(p[1]);
        if (p.size() > 2 && !p[2].empty()) t += "&D=" + std::to_string(atoi(p[2].c_str()));
        if (p.size() > 3 && !p[3].empty()) t += "&C=" + clean(p[3]);
        if (p.size() > 4 && truthy(p[4]))  t += "&A";
        if (p.size() > 5 && truthy(p[5]))  t += "&sD";
        tags.push_back(t + "~");
    }
    std::string ui;
    if (!ui_death)  ui += "&hssdeath";
    if (!ui_join)   ui += "&hssjoin";
    if (!ui_restart) ui += "&nfr";
    if (ui_brief)   ui += "&sbw";
    if (!ui_names)  ui += "&hen";
    if (!ui.empty()) tags.push_back("%UI" + ui + "~");
    for (const auto &r : raw) tags.push_back(r);           // plus_tag = %XYZ&...~ as written
    // BF1942 Enchanted (client mod): %SK / %IP (short forms of %SKID / %INTP), see SERVER_TAGS.md. Empty / "default" = no tag.
    for (auto &c : skid) c = (char)tolower((unsigned char)c);
    // enchanted_skid_marks = team | all | off (own / enemy: the old names). No key = no tag.
    if (skid == "team" || skid == "own")       tags.push_back("%SK~");
    else if (skid == "all" || skid == "enemy") tags.push_back("%SK&e~");
    else if (skid == "off")                    tags.push_back("%SK&o~");
    // too_high_speed_vertical_interpolation_fix = true: vertical interpolation never skipped.
    if (intp_fix) tags.push_back("%IP&o~");
    return tags;
}

// Pack the tags into welcome lines of at most 63 characters (a tag is never split).
std::vector<std::string> pack(const std::vector<std::string> &tags)
{
    std::vector<std::string> lines; std::string cur;
    for (const auto &t : tags) {
        if (t.size() > 63) { gfprintf(stderr, "[plustags] tag longer than 63 characters, skipped: %s\n", t.c_str()); continue; }
        if (!cur.empty() && cur.size() + t.size() > 63) { lines.push_back(cur); cur.clear(); }
        cur += t;
    }
    if (!cur.empty()) lines.push_back(cur);
    return lines;
}

void detour(void *gs, int a, int conn)
{
    reinterpret_cast<fn_auth_t>((void *)g_tramp)(gs, a, conn);

    std::vector<std::string> lines = pack(build_tags());
    if (lines.empty()) return;
    uint8_t *cc = reinterpret_cast<uint8_t *(*)(void *, int)>(kGetClient)(gs, conn);
    void *gem = cc ? *(void **)(cc + 0x20) : nullptr;
    if (!gem) return;
    void *setup = *(void **)kSetup;
    // The client shows only welcome lines 1-5; the tags go on the hidden lines 6-10 (index 5..9),
    // or after the stock lines if a server has more than 5.
    int index = setup ? *(int *)((uint8_t *)setup + 0x318) : 0;
    if (index < 5) index = 5;
    int sent = 0;
    for (const auto &l : lines) {
        if (index > 9) {
            gfprintf(stderr, "[plustags] no welcome line left for: %s (10 lines max, the stock ones come first)\n", l.c_str());
            break;
        }
        WelcomeEv ev; memset(&ev, 0, sizeof ev);
        ev.vt = (const void *)kWelcomeVt;
        ev.index = index++;
        ev.len = (int)l.size();
        memcpy(ev.text, l.c_str(), l.size());
        reinterpret_cast<void (*)(void *, const void *)>(kAddEvent)(gem, &ev);
        ++sent;
    }
    gprintf("[plustags] connection %d: %d BF42Plus tag line(s): %s%s\n", conn, sent, lines[0].c_str(),
            lines.size() > 1 ? " ..." : "");
}

} // namespace

void init()
{
    if (memcmp((void *)kAuthOk, kExpect, 5) != 0) {
        gfprintf(stderr, "[plustags] unexpected bytes at 0x%08x, NOT installed\n", (unsigned)kAuthOk);
        return;
    }
    long pg = getpagesize();
    if (mprotect((void *)(kAuthOk & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC) ||
        mprotect((void *)((uintptr_t)g_tramp & ~(uintptr_t)(pg - 1)), (size_t)pg * 2, PROT_READ | PROT_WRITE | PROT_EXEC)) {
        gfprintf(stderr, "[plustags] mprotect failed, NOT installed\n");
        return;
    }
    memcpy(g_tramp, kExpect, 5);
    g_tramp[5] = 0xE9;
    int32_t back = (int32_t)((kAuthOk + 5) - ((uintptr_t)g_tramp + 10));
    memcpy(g_tramp + 6, &back, 4);
    uint8_t jmp[5] = { 0xE9 };
    int32_t fwd = (int32_t)((uintptr_t)&detour - (kAuthOk + 5));
    memcpy(jmp + 1, &fwd, 4);
    memcpy((void *)kAuthOk, jmp, 5);
    std::vector<std::string> l = pack(build_tags());
    gprintf("[plustags] BF42Plus settings in the welcome message: %s\n",
            l.empty() ? "none (no plus_* keys on)" : l[0].c_str());
}

} // namespace plustags
