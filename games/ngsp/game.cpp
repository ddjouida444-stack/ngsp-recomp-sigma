#include "game.h"
#include "plat.h"
#include "gxm_vk.h"
#include "vitart.h"
#include "ngsp_lang.h"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

namespace vt {

struct ArSlot {
  std::string txt;
  float x, y, sp;
  int ttl;
};

static std::mutex g_ar_m;
// Slot key: either exact button ID (for Main Menu & Difficulty) or group key >= 0xF0000000 so texts never overlap!
static std::unordered_map<uint32_t, ArSlot> g_ar_slots;
struct ArEntry { uint32_t id; std::string txt; };
static std::unordered_map<uint32_t, std::string> g_ar_by_id;
static std::unordered_map<uint32_t, ArEntry> g_ar_by_ptr;
static std::unordered_map<std::string, std::string> g_ar_by_text;
static uint32_t g_ar_empty = 0;

static std::string norm_story_key(const std::string &s) {
  std::string o;
  o.reserve(s.size());
  bool sp = false;
  for (unsigned char c : s) {
    if (c == '\r' || c == '\n' || c == '\t' || c == ' ') {
      if (!o.empty() && !sp) { o.push_back(' '); sp = true; }
    } else if (c == '~') {
      o.push_back('"'); sp = false;
    } else {
      o.push_back((char)(c >= 'A' && c <= 'Z' ? c + 32 : c));
      sp = false;
    }
  }
  if (!o.empty() && o.back() == ' ') o.pop_back();
  return o;
}

static constexpr uint32_t GRP_BOTTOM   = 0xF0000001u;
static constexpr uint32_t GRP_DIALOG   = 0xF0000002u;
static constexpr uint32_t GRP_SUBTITLE = 0xF0000003u;
static constexpr uint32_t GRP_SCROLL   = 0xF0000004u;
static constexpr uint32_t GRP_ITEM     = 0xF0000005u;
static constexpr uint32_t GRP_DESC     = 0xF0000006u;
static constexpr uint32_t GRP_CHAPTER  = 0xF0000007u;

static bool is_utf8_ar(const std::string &s) {
  for (size_t i = 0; i + 1 < s.size(); i++) {
    uint8_t b = (uint8_t)s[i];
    if (b == 0xD8 || b == 0xD9 || b == 0xDA || b == 0xDB) return true;
  }
  return false;
}

static bool has_btn_code(const std::string &s) {
  return s.find("@B") != std::string::npos || s.find("@b") != std::string::npos;
}

static void encode_newlines(const std::string &src, std::string &dst) {
  for (char c : src) {
    if (c == '\r') continue;
    if (c == '\n') dst += "\\n";
    else if (c == '|') dst.push_back(' ');
    else dst.push_back(c);
  }
}

static void place_ar_slot(uint32_t id, const std::string &raw) {
  uint32_t slot = GRP_DIALOG;
  float x = 0.50f, y = 0.78f, sp = 17.0f;
  int ttl = 6;

  // Difficulty selection buttons (verified exact positions from 1000237397.jpg)
  if (id == 0x00090001u || id == 0x00090002u) { slot = id; y = 0.36f; sp = 18.0f; ttl = 6; }
  else if (id == 0x00090003u) { slot = id; y = 0.54f; sp = 18.0f; ttl = 6; }
  else if (id == 0x00090004u || id == 0x00090005u || id == 0x00090006u) { slot = id; y = 0.72f; sp = 18.0f; ttl = 6; }

  // Main Menu buttons (verified exact positions from 1000237396.jpg)
  else if (id == 0x00090007u) { slot = id; y = 0.32f; sp = 18.0f; ttl = 6; }
  else if (id == 0x00090008u) { slot = id; y = 0.42f; sp = 18.0f; ttl = 6; }
  else if (id == 0x00090009u || id == 0x00090011u) { slot = id; y = 0.53f; sp = 18.0f; ttl = 6; }
  else if (id == 0x0009000eu || id == 0x0009000fu) { slot = id; y = 0.64f; sp = 18.0f; ttl = 6; }
  else if (id >= 0x0009000au && id <= 0x00090012u) {
    slot = id;
    y = 0.42f + (float)((id - 0x0009000au) % 4) * 0.10f;
    sp = 17.0f;
    ttl = 6;
  }

  // Bottom prompt bar - single non-overlapping slot
  else if ((id >= 0x00000038u && id <= 0x00000050u) || has_btn_code(raw)) {
    slot = GRP_BOTTOM;
    y = 0.93f;
    sp = 16.0f;
    ttl = 6;
  }

  // Confirmation / system / save dialogs (short TTL - never lingers!)
  else if ((id >= 0x00000001u && id <= 0x00000037u) || (id >= 0x00040000u && id <= 0x0004ffffu)) {
    slot = GRP_DIALOG;
    y = 0.50f;
    sp = 17.0f;
    ttl = 6;
  }

  // Chapter stories (0x000f) and Ayane purple scrolls (0x0010) - short TTL so never stuck during gameplay!
  else if ((id >= 0x000f0000u && id <= 0x000fffffu) || (id >= 0x00100000u && id <= 0x0010ffffu)) {
    slot = GRP_SCROLL;
    y = 0.50f;
    sp = 17.0f;
    ttl = 6;
  }

  // Cutscene dialogues & Muramasa Scarabs
  else if ((id >= 0x00060000u && id <= 0x0006ffffu) || (id >= 0x00030000u && id <= 0x0003ffffu)) {
    slot = GRP_SUBTITLE;
    y = 0.80f;
    sp = 18.0f;
    ttl = 6;
  }

  // messtr.mes: weapon/item names
  else if (id >= 0x000b0000u && id <= 0x000bffffu) {
    slot = GRP_ITEM;
    y = 0.57f;
    sp = 17.0f;
    ttl = 6;
  }

  // messtr.mes: weapon/item descriptions & diary notes
  else if ((id >= 0x000c0000u && id <= 0x000dffffu) || (id >= 0x00150000u && id <= 0x001affffu)) {
    slot = GRP_DESC;
    y = 0.72f;
    sp = 15.0f;
    ttl = 6;
  }

  // messtr.mes: chapter names / maps / locations
  else if ((id >= 0x000e0000u && id <= 0x000effffu) || (id >= 0x00110000u && id <= 0x0014ffffu)) {
    slot = GRP_CHAPTER;
    y = 0.42f;
    sp = 17.0f;
    ttl = 6;
  }

  // Options / Missions / Controls
  else if ((id >= 0x00020000u && id <= 0x0002ffffu) || (id >= 0x00080000u && id <= 0x0008ffffu)) {
    slot = GRP_DIALOG;
    y = 0.72f;
    sp = 16.0f;
    ttl = 6;
  }

  std::lock_guard<std::mutex> lk(g_ar_m);
  if (id >= 0x00090001u && id <= 0x00090012u) {
    g_ar_slots.erase(GRP_SCROLL);
    g_ar_slots.erase(GRP_SUBTITLE);
    g_ar_slots.erase(GRP_ITEM);
    g_ar_slots.erase(GRP_DESC);
    g_ar_slots.erase(GRP_DIALOG);
  }
  if (slot == GRP_ITEM || slot == GRP_DESC) {
    g_ar_slots.erase(GRP_SCROLL);
  }
  g_ar_slots[slot] = {raw, x, y, sp, ttl};
}

std::string arabic_overlay_text() {
  std::lock_guard<std::mutex> lk(g_ar_m);
  if (g_ar_slots.empty()) return "";
  std::string out;
  std::vector<uint32_t> keys;
  keys.reserve(g_ar_slots.size());
  for (auto &kv : g_ar_slots) keys.push_back(kv.first);
  std::sort(keys.begin(), keys.end());
  char buf[64];
  for (uint32_t k : keys) {
    auto it = g_ar_slots.find(k);
    if (it == g_ar_slots.end()) continue;
    if (!out.empty()) out.push_back('\n');
    std::snprintf(buf, sizeof(buf), "%.2f|%.2f|%.0f|", it->second.x, it->second.y, it->second.sp);
    out += buf;
    encode_newlines(it->second.txt, out);
    if (--it->second.ttl <= 0) g_ar_slots.erase(it);
  }
  return out;
}

static void ngsp_str_hook(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
  const uint32_t id = ctx->r[0];
  orig(ctx);
  if (!g_ar_by_id.empty()) {
    auto it = g_ar_by_id.find(id);
    if (it != g_ar_by_id.end() && ctx->r[0] >= 0x80000000u) {
      // Keep original pointer intact so 0x812022f0 receives it every frame it is actually drawn!
      std::lock_guard<std::mutex> lk(g_ar_m);
      g_ar_by_ptr[ctx->r[0]] = {id, it->second};
    }
  }
}

static void ngsp_draw_hook(arc_ctx *ctx, void (*orig)(arc_ctx *)) {
  const uint32_t obj = ctx->r[0];
  if (obj < 0x80000000u || (g_ar_by_ptr.empty() && g_ar_by_text.empty())) {
    orig(ctx);
    return;
  }
  const uint32_t ptr = rd32(obj + 0x24u);
  if (ptr < 0x80000000u || ptr == g_ar_empty) {
    orig(ctx);
    return;
  }

  uint32_t match_id = 0;
  std::string match_txt;
  bool matched = false;

  {
    std::lock_guard<std::mutex> lk(g_ar_m);
    auto it = g_ar_by_ptr.find(ptr);
    if (it != g_ar_by_ptr.end()) {
      match_id = it->second.id;
      match_txt = it->second.txt;
      matched = true;
    }
  }

  if (!matched && !g_ar_by_text.empty()) {
    const char *raw = reinterpret_cast<const char *>(mem_base() + ptr);
    if (raw && *raw) {
      auto it = g_ar_by_text.find(norm_story_key(raw));
      if (it != g_ar_by_text.end()) {
        match_id = 0x000f0000u; // stage/corpse/story text -> centered/subtitle slot
        match_txt = it->second;
        matched = true;
      }
    }
  }

  if (matched) {
    static int dlog = 0;
    if (dlog < 12) {
      dlog++;
      logf("ngsp draw_hook #%d ptr=%08x id=%08x", dlog, ptr, match_id);
    }
    place_ar_slot(match_id, match_txt);
    if (g_ar_empty) {
      wr32(obj + 0x24u, g_ar_empty);
      orig(ctx);
      wr32(obj + 0x24u, ptr);
      return;
    }
  }
  orig(ctx);
}

static void ngsp_apply_lang() {
  static bool done = false;
  if (done) return;
  done = true;
  ngsp_lang::Store st;
  st.load();
  if (st.map.empty()) {
    logf("ngsp lang: lang=%s font=%s (no external files, using original)",
         st.lang.c_str(), st.font_path.c_str());
    return;
  }
  uint32_t need = 16;
  auto add_str = [&](const std::string *s) { if (s) need += (uint32_t)s->size() + 1; };
  struct Tbl { uint32_t va, cnt; };
  const Tbl tbls[] = {{0x81a55990u, 1198}, {0x81a5fc10u, 409}};
  char idbuf[16];
  for (auto &t : tbls)
    for (uint32_t i = 0; i < t.cnt; i++) {
      std::snprintf(idbuf, sizeof(idbuf), "0x%08x", rd32(t.va + i * 28));
      add_str(st.get(idbuf));
    }
  const char *mm[] = {"NEW_GAME", "LOAD", "MISSIONS", "INSTALL"};
  for (auto *k : mm) add_str(st.get(k));
  uint32_t base = galloc(Pool::user, need, 16, "ngsp_lang");
  uint32_t cur = base, patched = 0;
  auto put = [&](const std::string &s) -> uint32_t {
    uint32_t a = cur;
    std::memcpy(mem_base() + a, s.data(), s.size());
    mem_base()[a + s.size()] = 0;
    cur += (uint32_t)s.size() + 1;
    return a;
  };
  for (auto &t : tbls)
    for (uint32_t i = 0; i < t.cnt; i++) {
      uint32_t row = t.va + i * 28;
      uint32_t idv = rd32(row);
      std::snprintf(idbuf, sizeof(idbuf), "0x%08x", idv);
      if (const std::string *v = st.get(idbuf)) {
        if (st.lang == "Arabic" && is_utf8_ar(*v)) g_ar_by_id[idv] = *v;
        uint32_t a = put(*v);
        for (uint32_t c = 1; c <= 6; c++) wr32(row + c * 4, a);
        patched++;
      }
    }
  for (uint32_t i = 0; i < 4; i++)
    if (const std::string *v = st.get(mm[i])) {
      wr32(0x819d664cu + i * 4, put(*v));
      patched++;
    }
  if (st.lang == "Arabic") {
    for (auto &kv : st.map) {
      if (!is_utf8_ar(kv.second)) continue;
      if (kv.first.size() >= 3 && kv.first[0] == '0' && (kv.first[1] == 'x' || kv.first[1] == 'X')) {
        uint32_t idv = (uint32_t)std::strtoul(kv.first.c_str(), nullptr, 16);
        g_ar_by_id[idv] = kv.second;
      } else if (kv.first.size() >= 4) {
        g_ar_by_text[norm_story_key(kv.first)] = kv.second;
      }
    }
  }
  uint32_t loaded_n = (uint32_t)st.map.size();
  std::unordered_map<std::string, std::string>().swap(st.map);
  if (st.lang == "Arabic") {
    g_ar_empty = put("");
    guest_hook(0x81201969u, ngsp_str_hook);
    guest_hook(0x812022f1u, ngsp_draw_hook);
  }
  logf("ngsp lang: lang=%s font=%s loaded=%u patched=%u ar_ids=%u ar_texts=%u bytes=%u",
       st.lang.c_str(), st.font_path.c_str(), loaded_n, patched,
       (uint32_t)g_ar_by_id.size(), (uint32_t)g_ar_by_text.size(), cur - base);
}

int game_id() { return 2; }
const char *game_tag() { return "ngsp"; }
const char *game_audio_prefix() { return ""; }
const wchar_t *game_window_title() { return L"Ninja Gaiden Sigma Plus"; }
uint32_t game_keyboard_buttons(KeyDown) { return 0; }
const char *game_default_controls() { return ""; }
bool game_wad_has_body(uint16_t, const std::string &) { return false; }
void pedir_graficos(int escala, int) {
  if (escala >= 1 && escala <= 4) gvk::set_render_scale((uint32_t)escala);
}
static inline uint16_t ngsp_rd16(uint32_t a) {
  uint16_t v = 0;
  std::memcpy(&v, mem_base() + a, sizeof(v));
  return v;
}

static void ngsp_charge_watch() {
  static constexpr uint32_t kBase = 0x81E34E9Cu;
  static constexpr uint32_t kCount = 6u; // 0x81E34E9C .. 0x81E34EA7
  static bool has_prev = false;
  static uint16_t prev[kCount] = {};

  if (!mem_base()) return;
  uint32_t rs = 0, sz = 0;
  std::string what;
  if (!region_of(kBase, &rs, &sz, &what)) return;
  if ((uint64_t)(kBase - rs) + kCount * 2u > sz) return;

  uint16_t cur[kCount];
  bool changed = !has_prev;
  for (uint32_t i = 0; i < kCount; i++) {
    cur[i] = ngsp_rd16(kBase + i * 2u);
    if (cur[i] != prev[i]) changed = true;
  }
  if (!changed) return;

  std::memcpy(prev, cur, sizeof(prev));
  has_prev = true;
  logf("[CHARGE] frame=%u oxy@E9C=%u chg@E9E=%u u0@EA0=%u cond@EA2=%u u1@EA4=%u u2@EA6=%u",
       present_count(), cur[0], cur[1], cur[2], cur[3], cur[4], cur[5]);
}

void game_options_tick() {
  ngsp_apply_lang();
  ngsp_charge_watch();
}
void enemy_hp_draw(uint32_t) {}
bool game_in_gameplay() { return false; }
uint32_t game_qte_auto(uint8_t &, uint8_t &) { return 0; }
std::string renderer_choice() {
  const char *r = getenv("VITART_RENDERER");
  return r ? r : "vulkan";
}

} // namespace vt
