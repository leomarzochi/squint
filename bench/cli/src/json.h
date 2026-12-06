// Minimal JSON value + parser + string escaper for the bench manifests and reports.
// Not a general-purpose library: enough for manifest.json (objects, arrays, strings with
// escapes incl. \uXXXX surrogate pairs, numbers, bools, null).
#pragma once
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <memory>
#include <string>
#include <vector>

namespace bench {

struct JsonMember;  // object entry; std::pair<std::string, Json> would need Json complete (libstdc++)

struct Json {
  enum Type { Null, Bool, Num, Str, Arr, Obj } type = Null;
  bool b = false;
  double n = 0;
  std::string s;
  std::vector<Json> a;
  std::vector<JsonMember> o;

  const Json* get(const std::string& k) const;
  bool isNull() const { return type == Null; }
  std::string str(const std::string& k, const std::string& def = "") const {
    auto* v = get(k);
    return (v && v->type == Str) ? v->s : def;
  }
  double num(const std::string& k, double def = 0) const {
    auto* v = get(k);
    return (v && v->type == Num) ? v->n : def;
  }
};

struct JsonMember {
  std::string first;
  Json second;
  JsonMember(std::string k, Json v) : first(std::move(k)), second(std::move(v)) {}
};

inline const Json* Json::get(const std::string& k) const {
  for (auto& kv : o)
    if (kv.first == k) return &kv.second;
  return nullptr;
}

class JsonParser {
 public:
  explicit JsonParser(const std::string& t) : t_(t) {}
  bool parse(Json& out) {
    ws();
    if (!value(out)) return false;
    ws();
    return i_ == t_.size();
  }

 private:
  const std::string& t_;
  size_t i_ = 0;
  void ws() {
    while (i_ < t_.size() && (t_[i_] == ' ' || t_[i_] == '\n' || t_[i_] == '\r' || t_[i_] == '\t')) ++i_;
  }
  bool lit(const char* s) {
    size_t n = 0;
    while (s[n]) ++n;
    if (t_.compare(i_, n, s) != 0) return false;
    i_ += n;
    return true;
  }
  static void utf8(std::string& o, uint32_t cp) {
    if (cp < 0x80) o += char(cp);
    else if (cp < 0x800) { o += char(0xC0 | (cp >> 6)); o += char(0x80 | (cp & 0x3F)); }
    else if (cp < 0x10000) { o += char(0xE0 | (cp >> 12)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
    else { o += char(0xF0 | (cp >> 18)); o += char(0x80 | ((cp >> 12) & 0x3F)); o += char(0x80 | ((cp >> 6) & 0x3F)); o += char(0x80 | (cp & 0x3F)); }
  }
  bool hex4(uint32_t& v) {
    if (i_ + 4 > t_.size()) return false;
    v = uint32_t(strtoul(t_.substr(i_, 4).c_str(), nullptr, 16));
    i_ += 4;
    return true;
  }
  bool string(std::string& o) {
    if (t_[i_] != '"') return false;
    ++i_;
    while (i_ < t_.size()) {
      char c = t_[i_++];
      if (c == '"') return true;
      if (c != '\\') { o += c; continue; }
      if (i_ >= t_.size()) return false;
      char e = t_[i_++];
      switch (e) {
        case '"': o += '"'; break;
        case '\\': o += '\\'; break;
        case '/': o += '/'; break;
        case 'b': o += '\b'; break;
        case 'f': o += '\f'; break;
        case 'n': o += '\n'; break;
        case 'r': o += '\r'; break;
        case 't': o += '\t'; break;
        case 'u': {
          uint32_t cp;
          if (!hex4(cp)) return false;
          if (cp >= 0xD800 && cp < 0xDC00 && t_.compare(i_, 2, "\\u") == 0) {
            i_ += 2;
            uint32_t lo;
            if (!hex4(lo)) return false;
            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
          }
          utf8(o, cp);
          break;
        }
        default: return false;
      }
    }
    return false;
  }
  bool value(Json& v) {
    if (i_ >= t_.size()) return false;
    char c = t_[i_];
    if (c == '{') {
      v.type = Json::Obj;
      ++i_;
      ws();
      if (t_[i_] == '}') { ++i_; return true; }
      while (true) {
        ws();
        std::string k;
        if (!string(k)) return false;
        ws();
        if (t_[i_++] != ':') return false;
        ws();
        Json child;
        if (!value(child)) return false;
        v.o.emplace_back(std::move(k), std::move(child));
        ws();
        if (t_[i_] == ',') { ++i_; continue; }
        if (t_[i_] == '}') { ++i_; return true; }
        return false;
      }
    }
    if (c == '[') {
      v.type = Json::Arr;
      ++i_;
      ws();
      if (t_[i_] == ']') { ++i_; return true; }
      while (true) {
        ws();
        Json child;
        if (!value(child)) return false;
        v.a.push_back(std::move(child));
        ws();
        if (t_[i_] == ',') { ++i_; continue; }
        if (t_[i_] == ']') { ++i_; return true; }
        return false;
      }
    }
    if (c == '"') { v.type = Json::Str; return string(v.s); }
    if (lit("null")) { v.type = Json::Null; return true; }
    if (lit("true")) { v.type = Json::Bool; v.b = true; return true; }
    if (lit("false")) { v.type = Json::Bool; v.b = false; return true; }
    char* end = nullptr;
    v.n = strtod(t_.c_str() + i_, &end);
    if (end == t_.c_str() + i_) return false;
    i_ = size_t(end - t_.c_str());
    v.type = Json::Num;
    return true;
  }
};

inline std::string jsonEscape(const std::string& s) {
  std::string o = "\"";
  for (unsigned char c : s) {
    switch (c) {
      case '"': o += "\\\""; break;
      case '\\': o += "\\\\"; break;
      case '\n': o += "\\n"; break;
      case '\r': o += "\\r"; break;
      case '\t': o += "\\t"; break;
      default:
        if (c < 0x20) {
          char buf[8];
          snprintf(buf, sizeof buf, "\\u%04x", c);
          o += buf;
        } else {
          o += char(c);
        }
    }
  }
  return o + "\"";
}

// zxing-style EscapeNonGraphical for ASCII controls: "\x1d" -> "<GS>", DEL -> "<DEL>".
inline std::string escapeNonGraphical(const std::string& s) {
  static const char* names[33] = {"NUL", "SOH", "STX", "ETX", "EOT", "ENQ", "ACK", "BEL", "BS", "HT", "LF",
                                  "VT", "FF", "CR", "SO", "SI", "DLE", "DC1", "DC2", "DC3", "DC4", "NAK",
                                  "SYN", "ETB", "CAN", "EM", "SUB", "ESC", "FS", "GS", "RS", "US", "DEL"};
  std::string o;
  for (unsigned char c : s) {
    if (c < 32 || c == 127) {
      o += '<';
      o += names[c == 127 ? 32 : c];
      o += '>';
    } else {
      o += char(c);
    }
  }
  return o;
}

}  // namespace bench
