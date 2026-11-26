#include "rechigros/render/fx/RpeNoisePass.hpp"

#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <stdexcept>
#include <string_view>
#include <utility>

namespace rechigros::render::fx {
namespace {

struct Token {
  std::string_view word;
  std::size_t begin{}, end{};
};
struct Edit {
  std::size_t begin{}, end{};
  std::string text;
  int order{};
};

bool identifier(char value) {
  const auto c = static_cast<unsigned char>(value);
  return std::isalnum(c) != 0 || c == '_';
}

std::vector<Token> tokens(std::string_view source) {
  std::vector<Token> result;
  for (std::size_t at = 0; at < source.size();) {
    const char c = source[at];
    if (std::isspace(static_cast<unsigned char>(c)) != 0) { ++at; continue; }
    if (source.substr(at, 2) == "//") {
      const auto end = source.find('\n', at + 2);
      at = end == std::string_view::npos ? source.size() : end + 1;
      continue;
    }
    if (source.substr(at, 2) == "/*") {
      const auto end = source.find("*/", at + 2);
      if (end == std::string_view::npos) throw std::invalid_argument("Unclosed shader comment");
      at = end + 2;
      continue;
    }
    if (c == '#') {
      do {
        const auto end = source.find('\n', at + 1);
        if (end == std::string_view::npos) { at = source.size(); break; }
        const bool continued = end > at && (source[end - 1] == '\\'
            || (source[end - 1] == '\r' && end > at + 1 && source[end - 2] == '\\'));
        at = end + 1;
        if (!continued) break;
      } while (at < source.size());
      continue;
    }
    const auto begin = at++;
    if (identifier(c)) while (at < source.size() && identifier(source[at])) ++at;
    result.push_back({source.substr(begin, at - begin), begin, at});
  }
  return result;
}

bool precision(std::string_view token) {
  return token == "lowp" || token == "mediump" || token == "highp";
}

bool valueType(std::string_view token) {
  if (token == "void" || token == "float" || token == "int" || token == "uint" || token == "bool") return true;
  if (token.substr(0, 3) == "vec" || token.substr(0, 3) == "mat") return true;
  return token.size() == 5 && token.substr(1, 3) == "vec";
}

std::string aliases(const std::set<std::string>& names, bool enable) {
  std::string text = "\n";
  for (const auto& name : names) {
    text += "#undef " + name + "\n";
    if (enable) text += "#define " + name + " rpenGuardSampler_" + name + ", rpenGuardRect_" + name + "\n";
  }
  return text;
}

} // namespace

std::string paddedRpeNoiseShader(const std::string& input) {
  std::string source;
  source.reserve(input.size());
  for (std::size_t begin = 0; begin < input.size();) {
    auto end = input.find('\n', begin);
    if (end == std::string::npos) end = input.size();
    const std::string_view line(input.data() + begin, end - begin);
    auto first = line.find_first_not_of(" \t\r");
    bool version = false;
    if (first != std::string_view::npos && line[first] == '#') {
      first = line.find_first_not_of(" \t", first + 1);
      version = first != std::string_view::npos && line.substr(first, 7) == "version";
    }
    if (!version) source.append(line);
    source.push_back('\n');
    begin = end == input.size() ? end : end + 1;
  }
  const auto ts = tokens(source);
  if (ts.empty()) throw std::invalid_argument("Empty noise shader");
  std::vector<Edit> edits;
  std::vector<std::size_t> pair(ts.size(), ts.size());
  std::vector<std::size_t> parens, braces;
  std::set<std::string> globals;
  std::map<std::size_t, std::string> samplerParameters;
  std::size_t uvBegin = ts.size(), uvEnd = ts.size();
  std::size_t mainName = ts.size();

  for (std::size_t i = 0; i < ts.size(); ++i) {
    const auto word = ts[i].word;
    if (word == "(" || word == "{") (word == "(" ? parens : braces).push_back(i);
    if (word == ")" || word == "}") {
      auto& stack = word == ")" ? parens : braces;
      if (stack.empty()) throw std::invalid_argument("Unbalanced shader delimiter");
      pair[i] = stack.back(); pair[stack.back()] = i; stack.pop_back();
    }
    if ((word == "varying" || word == "in") && i + 3 < ts.size()) {
      std::size_t next = i + 1;
      if (precision(ts[next].word)) ++next;
      if (next + 2 < ts.size() && ts[next].word == "vec2" && ts[next + 1].word == "uv"
          && ts[next + 2].word == ";") { uvBegin = i; uvEnd = next + 2; }
    }
    if (word == "void" && i + 2 < ts.size() && ts[i + 1].word == "main" && ts[i + 2].word == "(") {
      mainName = i + 1;
    }
    if (word == "sampler2D" && i + 1 < ts.size()) {
      const auto& name = ts[i + 1];
      const bool uniform = i > 0 && (ts[i - 1].word == "uniform"
          || (precision(ts[i - 1].word) && i > 1 && ts[i - 2].word == "uniform"));
      const std::string key(name.word);
      if (i + 2 < ts.size() && ts[i + 2].word == "[") {
        throw std::invalid_argument("Noise sampler bindings require individual sampler uniforms");
      }
      std::string replacement = "rpenGuardSampler_" + key;
      if (uniform) {
        globals.insert(key);
        auto end = i + 2;
        std::string rectangles = "\nuniform highp vec4 rpenGuardRect_" + key + ";\n";
        while (end < ts.size() && ts[end].word != ";") {
          if (ts[end].word == "," && end + 1 < ts.size()) {
            const auto& additional = ts[end + 1];
            if (end + 2 < ts.size() && ts[end + 2].word == "[") {
              throw std::invalid_argument("Noise sampler arrays do not have individual bindings");
            }
            const std::string other(additional.word);
            globals.insert(other);
            rectangles += "uniform highp vec4 rpenGuardRect_" + other + ";\n";
            edits.push_back({additional.begin, additional.end, "rpenGuardSampler_" + other, 0});
          }
          ++end;
        }
        if (end == ts.size()) throw std::invalid_argument("Unclosed sampler declaration");
        edits.push_back({ts[end].end, ts[end].end, std::move(rectangles), 0});
      } else {
        samplerParameters.emplace(i + 1, key);
        replacement += ", highp vec4 rpenGuardRect_" + key;
      }
      edits.push_back({name.begin, name.end, std::move(replacement), 0});
    }
    // Normalize legacy spellings before the language-specific source preparation.
    for (const auto& spelling : {std::pair{"texture2D", "texture"},
        std::pair{"texture2DProj", "textureProj"}, std::pair{"texture2DLod", "textureLod"},
        std::pair{"texture2DGradEXT", "textureGrad"}}) {
      if (word == spelling.first) edits.push_back({ts[i].begin, ts[i].end, spelling.second, 0});
    }
  }
  if (!parens.empty() || !braces.empty()) throw std::invalid_argument("Unbalanced shader delimiter");
  if (uvBegin != ts.size()) {
    if (mainName == ts.size()) throw std::invalid_argument("Noise shader has no main function");
    edits.push_back({ts[uvBegin].begin, ts[uvEnd].end, "highp vec2 uv;", 0});
    edits.push_back({ts[mainName].begin, ts[mainName].end, "rpenGuardMain", 0});
  }

  int depth = 0;
  for (std::size_t i = 0; i < ts.size(); ++i) {
    const bool definition = ts[i].word == "{" && depth == 0 && i > 0 && ts[i - 1].word == ")";
    const bool prototype = ts[i].word == ";" && depth == 0 && i > 0 && ts[i - 1].word == ")";
    if (definition || prototype) {
      const auto opening = pair[i - 1];
      if (opening < 2 || opening == ts.size()) throw std::invalid_argument("Invalid shader signature");
      auto start = opening - 2;
      while (start > 0 && precision(ts[start - 1].word)) --start;
      if (prototype && !valueType(ts[start].word) && !precision(ts[start].word)) continue;
      edits.push_back({ts[start].begin, ts[start].begin, aliases(globals, false), -2});
      if (definition) {
        std::set<std::string> active = globals;
        std::set<std::string> parameters;
        for (auto p = opening + 1; p + 1 < i; ++p) {
          if (const auto sampler = samplerParameters.find(p); sampler != samplerParameters.end()) {
            active.insert(sampler->second); parameters.insert(sampler->second);
          } else if (p > opening + 1 && valueType(ts[p - 1].word)) {
            active.erase(std::string(ts[p].word));
          }
        }
        const auto closing = pair[i];
        if (closing == ts.size()) throw std::invalid_argument("Unclosed shader function");
        edits.push_back({ts[i].end, ts[i].end, aliases(active, true), 2});
        struct Scope { std::size_t end; std::set<std::string> names; };
        std::vector<Scope> scopes{{closing, active}};
        for (auto p = i + 1; p < closing; ++p) {
          if (p == scopes.back().end && scopes.size() > 1) {
            const auto local = std::move(scopes.back().names); scopes.pop_back();
            std::set<std::string> restored;
            for (const auto& name : scopes.back().names) if (!local.contains(name)) restored.insert(name);
            edits.push_back({ts[p].end, ts[p].end, aliases(restored, true), 1});
          }
          if (ts[p].word == "{") scopes.push_back({pair[p], scopes.back().names});
          if (p > 0 && valueType(ts[p - 1].word) && scopes.back().names.contains(std::string(ts[p].word))) {
            const std::set<std::string> shadow{std::string(ts[p].word)};
            edits.push_back({ts[p].begin, ts[p].begin, aliases(shadow, false), 0});
            scopes.back().names.erase(std::string(ts[p].word));
          }
        }
        auto allAliases = globals;
        allAliases.insert(parameters.begin(), parameters.end());
        edits.push_back({ts[closing].begin, ts[closing].begin, aliases(allAliases, false), -1});
        edits.push_back({ts[closing].end, ts[closing].end, aliases(globals, true), 2});
      } else {
        edits.push_back({ts[i].end, ts[i].end, aliases(globals, true), 2});
      }
    }
    if (ts[i].word == "{") ++depth;
    else if (ts[i].word == "}") --depth;
  }
  edits.push_back({0, 0, aliases(globals, true), 5});
  std::stable_sort(edits.begin(), edits.end(), [](const auto& a, const auto& b) {
    if (a.begin != b.begin) return a.begin > b.begin;
    if (a.end != b.end) return a.end > b.end;
    return a.order > b.order;
  });
  for (const auto& edit : edits) source.replace(edit.begin, edit.end - edit.begin, edit.text);

  const std::string helpers = R"(
precision highp float;
uniform highp vec2 rpenGuardOrigin;
uniform highp vec2 rpenGuardLogicalSize;
vec4 rpenGuardFragment(){return vec4(gl_FragCoord.xy-rpenGuardOrigin,gl_FragCoord.zw);}
vec4 rpenGuardSample(sampler2D s,vec4 r,vec2 p){return texture(s,r.xy+p*r.zw);}
vec4 rpenGuardSample(sampler2D s,vec4 r,vec2 p,float b){return texture(s,r.xy+p*r.zw,b);}
vec4 rpenGuardProj(sampler2D s,vec4 r,vec3 p){return rpenGuardSample(s,r,p.xy/p.z);}
vec4 rpenGuardProj(sampler2D s,vec4 r,vec4 p){return rpenGuardSample(s,r,p.xy/p.w);}
vec4 rpenGuardProj(sampler2D s,vec4 r,vec3 p,float b){return rpenGuardSample(s,r,p.xy/p.z,b);}
vec4 rpenGuardProj(sampler2D s,vec4 r,vec4 p,float b){return rpenGuardSample(s,r,p.xy/p.w,b);}
ivec2 rpenGuardSize(sampler2D s,vec4 r,int l){return ivec2(round(vec2(textureSize(s,l))*r.zw));}
vec4 rpenGuardFetch(sampler2D s,vec4 r,ivec2 p,int l){return texelFetch(s,p+ivec2(round(r.xy*vec2(textureSize(s,l)))),l);}
vec4 rpenGuardLod(sampler2D s,vec4 r,vec2 p,float l){return textureLod(s,r.xy+p*r.zw,l);}
vec4 rpenGuardGrad(sampler2D s,vec4 r,vec2 p,vec2 x,vec2 y){return textureGrad(s,r.xy+p*r.zw,x*r.zw,y*r.zw);}
#define gl_FragCoord rpenGuardFragment()
#define texture rpenGuardSample
#define textureProj rpenGuardProj
#define textureSize rpenGuardSize
#define texelFetch rpenGuardFetch
#define textureLod rpenGuardLod
#define textureGrad rpenGuardGrad
)";
  if (uvBegin != ts.size()) source += "\nvoid main(){uv=rpenGuardFragment().xy/rpenGuardLogicalSize;rpenGuardMain();}\n";
  return helpers + source;
}

} // namespace rechigros::render::fx
