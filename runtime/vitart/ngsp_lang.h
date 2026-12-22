#pragma once
#include <cctype>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <sstream>
#include <string>
#include <unordered_map>
#include <vector>

namespace ngsp_lang {
struct ArForm { uint16_t iso, fin, ini, med; bool ronly; };
static inline bool ar_lookup(uint32_t cp, ArForm &out) {
  static const ArForm t[] = {
    {0xFE80,0xFE80,0xFE80,0xFE80,1},{0xFE81,0xFE82,0xFE81,0xFE82,1},
    {0xFE83,0xFE84,0xFE83,0xFE84,1},{0xFE85,0xFE86,0xFE85,0xFE86,1},
    {0xFE87,0xFE88,0xFE87,0xFE88,1},{0xFE89,0xFE8A,0xFE8B,0xFE8C,0},
    {0xFE8D,0xFE8E,0xFE8D,0xFE8E,1},{0xFE8F,0xFE90,0xFE91,0xFE92,0},
    {0xFE93,0xFE94,0xFE93,0xFE94,1},{0xFE95,0xFE96,0xFE97,0xFE98,0},
    {0xFE99,0xFE9A,0xFE9B,0xFE9C,0},{0xFE9D,0xFE9E,0xFE9F,0xFEA0,0},
    {0xFEA1,0xFEA2,0xFEA3,0xFEA4,0},{0xFEA5,0xFEA6,0xFEA7,0xFEA8,0},
    {0xFEA9,0xFEAA,0xFEA9,0xFEAA,1},{0xFEAB,0xFEAC,0xFEAB,0xFEAC,1},
    {0xFEAD,0xFEAE,0xFEAD,0xFEAE,1},{0xFEAF,0xFEB0,0xFEAF,0xFEB0,1},
    {0xFEB1,0xFEB2,0xFEB3,0xFEB4,0},{0xFEB5,0xFEB6,0xFEB7,0xFEB8,0},
    {0xFEB9,0xFEBA,0xFEBB,0xFEBC,0},{0xFEBD,0xFEBE,0xFEBF,0xFEC0,0},
    {0xFEC1,0xFEC2,0xFEC3,0xFEC4,0},{0xFEC5,0xFEC6,0xFEC7,0xFEC8,0},
    {0xFEC9,0xFECA,0xFECB,0xFECC,0},{0xFECD,0xFECE,0xFECF,0xFED0,0},
    {0,0,0,0,1},{0,0,0,0,1},{0,0,0,0,1},{0,0,0,0,1},{0,0,0,0,1},
    {0x0640,0x0640,0x0640,0x0640,0},{0xFED1,0xFED2,0xFED3,0xFED4,0},
    {0xFED5,0xFED6,0xFED7,0xFED8,0},{0xFED9,0xFEDA,0xFEDB,0xFEDC,0},
    {0xFEDD,0xFEDE,0xFEDF,0xFEE0,0},{0xFEE1,0xFEE2,0xFEE3,0xFEE4,0},
    {0xFEE5,0xFEE6,0xFEE7,0xFEE8,0},{0xFEE9,0xFEEA,0xFEEB,0xFEEC,0},
    {0xFEED,0xFEEE,0xFEED,0xFEEE,1},{0xFEEF,0xFEF0,0xFEEF,0xFEF0,1},
    {0xFEF1,0xFEF2,0xFEF3,0xFEF4,0},
  };
  if (cp < 0x0621 || cp > 0x064A || !t[cp - 0x0621].iso) return false;
  out = t[cp - 0x0621]; return true;
}

static inline bool is_diac(uint32_t cp) { return (cp >= 0x064B && cp <= 0x065F) || cp == 0x0670; }
static inline std::vector<uint32_t> utf8_to_cp(const std::string &s) {
  std::vector<uint32_t> o;
  for (size_t i = 0, n = s.size(); i < n;) {
    uint8_t c = s[i];
    if (c < 0x80) { o.push_back(c); i++; }
    else if ((c & 0xE0) == 0xC0 && i + 1 < n) { o.push_back(((c & 31) << 6) | (s[i+1] & 63)); i += 2; }
    else if ((c & 0xF0) == 0xE0 && i + 2 < n) { o.push_back(((c & 15) << 12) | ((s[i+1] & 63) << 6) | (s[i+2] & 63)); i += 3; }
    else if ((c & 0xF8) == 0xF0 && i + 3 < n) { o.push_back(((c & 7) << 18) | ((s[i+1] & 63) << 12) | ((s[i+2] & 63) << 6) | (s[i+3] & 63)); i += 4; }
    else { o.push_back('?'); i++; }
  }
  return o;
}
static inline void append_utf8(std::string &o, uint32_t cp) {
  if (cp < 0x80) o.push_back((char)cp);
  else if (cp < 0x800) { o.push_back((char)(0xC0 | (cp >> 6))); o.push_back((char)(0x80 | (cp & 63))); }
  else if (cp < 0x10000) { o.push_back((char)(0xE0 | (cp >> 12))); o.push_back((char)(0x80 | ((cp >> 6) & 63))); o.push_back((char)(0x80 | (cp & 63))); }
  else { o.push_back((char)(0xF0 | (cp >> 18))); o.push_back((char)(0x80 | ((cp >> 12) & 63))); o.push_back((char)(0x80 | ((cp >> 6) & 63))); o.push_back((char)(0x80 | (cp & 63))); }
}
static inline bool has_ar(const std::vector<uint32_t> &v) {
  for (uint32_t c : v) if ((c >= 0x0600 && c <= 0x06FF) || (c >= 0xFB50 && c <= 0xFEFF)) return true;
  return false;
}
static inline std::string shape_line(const std::vector<uint32_t> &in) {
  std::string out;
  if (true || !has_ar(in)) { for (uint32_t c : in) append_utf8(out, c); return out; }
  std::vector<uint32_t> sh;
  auto pj = [&](size_t i){ while (i > 0 && is_diac(in[i-1])) i--; ArForm p{}; return i > 0 && ar_lookup(in[i-1], p) && !p.ronly; };
  auto nj = [&](size_t i){ size_t j = i + 1; while (j < in.size() && is_diac(in[j])) j++; ArForm n{}; return j < in.size() && ar_lookup(in[j], n); };
  for (size_t i = 0; i < in.size(); i++) {
    uint32_t cp = in[i]; if (is_diac(cp)) continue;
    if (cp == 0x0644 && i + 1 < in.size()) {
      uint32_t nx = in[i+1], l = nx==0x0622?0xFEF5:nx==0x0623?0xFEF7:nx==0x0625?0xFEF9:nx==0x0627?0xFEFB:0;
      if (l) { sh.push_back(pj(i) ? l + 1 : l); i++; continue; }
    }
    ArForm f{};
    if (!ar_lookup(cp, f)) { sh.push_back(cp=='('?')':cp==')'?'(':cp); continue; }
    bool p = pj(i), n = !f.ronly && nj(i);
    sh.push_back(p && n ? f.med : p ? f.fin : n ? f.ini : f.iso);
  }
  for (size_t i = sh.size(); i > 0;) {
    uint32_t c = sh[i-1];
    if ((c>='0'&&c<='9')||(c>='A'&&c<='Z')||(c>='a'&&c<='z')||c=='@'||c=='%') {
      size_t e = i, b = i;
      while (b > 0) { uint32_t x = sh[b-1]; if ((x>='0'&&x<='9')||(x>='A'&&x<='Z')||(x>='a'&&x<='z')||x=='@'||x=='%'||x=='_'||x=='.'||x=='-') b--; else break; }
      for (size_t k = b; k < e; k++) append_utf8(out, sh[k]);
      i = b;
    } else { append_utf8(out, c); i--; }
  }
  return out;
}

static inline std::string shape_arabic(const std::string &s) {
  auto cps = utf8_to_cp(s);
  if (!has_ar(cps)) return s;
  std::string out; size_t st = 0;
  for (size_t i = 0; i <= cps.size(); i++) {
    if (i == cps.size() || cps[i] == '\n') {
      out += shape_line(std::vector<uint32_t>(cps.begin()+st, cps.begin()+i));
      if (i < cps.size()) out.push_back('\n');
      st = i + 1;
    }
  }
  return out;
}
static inline bool parse_str(const std::string &s, size_t &i, std::string &o) {
  if (i >= s.size() || s[i] != '"') return false;
  i++; o.clear();
  while (i < s.size()) {
    char c = s[i++]; if (c == '"') return true;
    if (c == '\\' && i < s.size()) {
      char e = s[i++];
      if (e=='n') o+='\n'; else if (e=='r') o+='\r'; else if (e=='t') o+='\t';
      else if (e=='u' && i+4<=s.size()) { append_utf8(o,(uint32_t)strtoul(s.substr(i,4).c_str(),nullptr,16)); i+=4; }
      else o+=e;
    } else o+=c;
  }
  return false;
}
static inline void skip_ws(const std::string &s, size_t &i) {
  while (i < s.size()) {
    if (isspace((unsigned char)s[i])) i++;
    else if (s[i]=='/' && i+1<s.size() && s[i+1]=='/') { while (i<s.size() && s[i]!='\n') i++; }
    else break;
  }
}

static inline void parse_kv(const std::string &p, std::unordered_map<std::string,std::string> &m, bool ar) {
  std::ifstream f(p, std::ios::binary); if (!f) return;
  std::stringstream ss; ss << f.rdbuf(); std::string s = ss.str(); size_t i = 0;
  if (s.size()>=3 && (uint8_t)s[0]==0xEF && (uint8_t)s[1]==0xBB && (uint8_t)s[2]==0xBF) i=3;
  while (i < s.size()) {
    skip_ws(s,i); if (i>=s.size()) break;
    if (s[i]=='{'||s[i]=='}'||s[i]==',') { i++; continue; }
    std::string k, v;
    if (s[i]=='"') { if (!parse_str(s,i,k)) break; }
    else { size_t b=i; while (i<s.size()&&(isalnum((unsigned char)s[i])||s[i]=='_'||s[i]=='-')) i++; if (i==b){i++;continue;} k=s.substr(b,i-b); }
    skip_ws(s,i); if (i>=s.size()||(s[i]!=':'&&s[i]!='=')) continue; i++;
    skip_ws(s,i); if (i<s.size() && parse_str(s,i,v) && !v.empty()) m[k] = v;
  }
}

class Store {
public:
  std::string lang = "English", font_file, font_path;
  std::unordered_map<std::string,std::string> map;
  bool loaded = false;
  static std::string trim(std::string t) {
    while (!t.empty() && isspace((unsigned char)t.back())) t.pop_back();
    while (!t.empty() && isspace((unsigned char)t.front())) t.erase(t.begin());
    return t;
  }
  void load(const std::string &root = "/storage/emulated/0/Street Fighter X Tekken") {
    map.clear(); lang.clear(); font_file.clear(); font_path.clear();
    std::ifstream lf(root + "/language.txt"); std::string line;
    while (lf && std::getline(lf, line)) {
      line = trim(line); if (line.empty() || line[0]=='#') continue;
      size_t eq = line.find('=');
      if (eq != std::string::npos) {
        std::string k = trim(line.substr(0,eq)), v = trim(line.substr(eq+1));
        if (k=="language" && !v.empty()) lang = v;
        else if (k=="font" && !v.empty()) font_file = v;
      } else if (lang.empty()) lang = line;
    }
    if (lang.empty()) {
      const char *e = std::getenv("VITART_LANG"); int c = e ? std::atoi(e) : 1;
      lang = c==100?"Arabic":c==2?"French":c==3?"Spanish":c==4?"German":c==5?"Italian":c==0?"Japanese":"English";
    }
    try {
      if (!font_file.empty()) { auto fp = std::filesystem::path(root)/"Fonts"/font_file; if (std::filesystem::is_regular_file(fp)) font_path = fp.string(); }
      bool ar = (lang == "Arabic");
      for (const char *sb : {"Subtitles","Tutorials","UI"}) {
        auto d = std::filesystem::path(root)/"Languages"/lang/sb;
        if (!std::filesystem::is_directory(d)) continue;
        for (const auto &ent : std::filesystem::directory_iterator(d)) {
          auto ex = ent.path().extension().string();
          if (ent.is_regular_file() && (ex==".json"||ex==".sjson")) parse_kv(ent.path().string(), map, ar);
        }
      }
    } catch (...) {}
    loaded = true;
  }
  const std::string *get(const std::string &id) const { auto it = map.find(id); return it!=map.end() ? &it->second : nullptr; }
};
} // namespace ngsp_lang
