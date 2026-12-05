#include "rechigros/render/gl/ShaderProgram.hpp"

#include <cctype>
#include <utility>
#include <vector>

namespace rechigros::render::gl {
namespace {

std::string replaceWord(const std::string& source, const char* needle, const char* replacement) {
  std::string out;
  out.reserve(source.size() + 32);
  std::size_t index = 0;
  const std::size_t length = std::char_traits<char>::length(needle);
  while (index < source.size()) {
    if (source.compare(index, length, needle) == 0) {
      const bool leftOk = index == 0 ||
          !(std::isalnum(static_cast<unsigned char>(source[index - 1])) || source[index - 1] == '_');
      const std::size_t after = index + length;
      const bool rightOk = after >= source.size() ||
          !(std::isalnum(static_cast<unsigned char>(source[after])) || source[after] == '_');
      if (leftOk && rightOk) {
        out += replacement;
        index = after;
        continue;
      }
    }
    out.push_back(source[index++]);
  }
  return out;
}

bool startsWithVersion(const std::string& line) {
  std::size_t index = 0;
  while (index < line.size() && std::isspace(static_cast<unsigned char>(line[index]))) ++index;
  if (index >= line.size() || line[index] != '#') return false;
  ++index;
  // A directive may carry whitespace between the '#' and its name, and one shipped
  // preset writes its version that way; it still has to be removed, because a second
  // version directive after the injected one is a compile error.
  while (index < line.size() && (line[index] == ' ' || line[index] == '\t')) ++index;
  return line.compare(index, 7, "version") == 0;
}

bool isBlankOrComment(const std::string& line) {
  std::size_t index = 0;
  while (index < line.size() && std::isspace(static_cast<unsigned char>(line[index]))) ++index;
  return index >= line.size() || (line[index] == '/' && index + 1 < line.size() &&
                                  (line[index + 1] == '/' || line[index + 1] == '*'));
}

std::vector<std::string> splitLines(const std::string& text) {
  std::vector<std::string> lines;
  std::string current;
  for (const char character : text) {
    if (character == '\n') {
      lines.push_back(current);
      current.clear();
    } else if (character != '\r') {
      current.push_back(character);
    }
  }
  lines.push_back(current);
  return lines;
}

// True when the source already declares the shader's colour output, e.g. a preset
// that names its own out variable.
bool declaresFragmentOutput(const std::string& source) {
  const auto lines = splitLines(source);
  for (const auto& line : lines) {
    std::size_t begin = 0;
    while (begin < line.size() && (line[begin] == ' ' || line[begin] == '\t')) ++begin;
    if (line.compare(begin, 4, "out ") != 0) continue;
    if (line.find(';', begin) != std::string::npos && line.find('{', begin) == std::string::npos) {
      return true;
    }
  }
  return false;
}

void replaceAllText(std::string& text, const std::string& from, const std::string& to) {
  for (std::size_t position = 0; (position = text.find(from, position)) != std::string::npos;) {
    text.replace(position, from.size(), to);
    position += to.size();
  }
}

std::pair<std::size_t, std::size_t> screenTextureDeclaration(std::string_view source) {
  struct Token { std::string_view word; std::size_t begin, end; };
  std::vector<Token> tokens;
  for (std::size_t at = 0; at < source.size();) {
    if (std::isspace(static_cast<unsigned char>(source[at]))) { ++at; continue; }
    if (source.substr(at, 2) == "//") {
      const auto end = source.find('\n', at + 2);
      at = end == std::string_view::npos ? source.size() : end + 1;
      continue;
    }
    if (source.substr(at, 2) == "/*") {
      const auto end = source.find("*/", at + 2);
      at = end == std::string_view::npos ? source.size() : end + 2;
      continue;
    }
    const auto begin = at++;
    if (std::isalnum(static_cast<unsigned char>(source[begin])) || source[begin] == '_') {
      while (at < source.size() && (std::isalnum(static_cast<unsigned char>(source[at])) || source[at] == '_')) ++at;
    }
    tokens.push_back({source.substr(begin, at - begin), begin, at});
  }
  for (std::size_t i = 0; i < tokens.size(); ++i) {
    if (tokens[i].word != "uniform") continue;
    auto next = i + 1;
    if (next < tokens.size() && (tokens[next].word == "lowp" || tokens[next].word == "mediump"
        || tokens[next].word == "highp")) ++next;
    if (next + 2 < tokens.size() && tokens[next].word == "sampler2D"
        && tokens[next + 1].word == "screenTexture" && tokens[next + 2].word == ";") {
      return {tokens[i].begin, tokens[next + 2].end};
    }
  }
  return {std::string::npos, std::string::npos};
}

std::string adaptLegacyEffect(std::string body, bool rpeViewport, bool physicalPixels) {
  if (!rpeViewport && body.find("CC_Texture0") == std::string::npos &&
      body.find("v_texCoord") == std::string::npos) return body;
  const auto declaration = screenTextureDeclaration(body);
  const bool portable = declaration.first != std::string::npos;
  if (portable) body.erase(declaration.first, declaration.second - declaration.first);
  const std::string coordinate = portable ? "uv" : "v_texCoord";
  const std::string origin = portable ? "vec2(0.0)" : "vec2(0.0, 0.0333)";
  const std::string size = portable ? "vec2(1.0)" : "vec2(0.7031, 1.0 / 1.2)";
  body = replaceWord(body, "CC_Texture0", "u_texture");
  body = replaceWord(body, "screenTexture", "u_texture");
  physicalPixels = physicalPixels && portable;
  if (!physicalPixels) body = replaceWord(body, "screenSize", "resolution");
  replaceAllText(body, "uniform sampler2D u_texture;", "");
  if (!portable) {
    const auto replaceRectangle = [&body](const char* name, const std::string& value) {
      const std::string declaration = std::string("const vec2 ") + name;
      const auto begin = body.find(declaration);
      if (begin == std::string::npos) return;
      const auto equal = body.find('=', begin + declaration.size());
      const auto end = body.find(';', equal);
      if (equal != std::string::npos && end != std::string::npos) {
        body.replace(equal + 1, end - equal - 1, " " + value + " ");
      }
    };
    replaceRectangle("rectMin", origin);
    replaceRectangle("rectMax", origin + " + " + size);
  }
  if (physicalPixels) body = replaceWord(body, "gl_FragCoord", "effectFragCoord");
  else replaceAllText(body, "gl_FragCoord.xy",
      "((v_texCoord - rpeRectMin) / (rpeRectMax - rpeRectMin) * resolution)");
  for (const std::string declaration : {
      "varying vec2 " + coordinate + ";",
      "varying highp vec2 " + coordinate + ";",
      "varying mediump vec2 " + coordinate + ";",
      "varying lowp vec2 " + coordinate + ";"}) {
    replaceAllText(body, declaration, "");
  }
  body = replaceWord(body, coordinate.c_str(), "rpeCoordinate");
  for (std::size_t at = 0; (at = body.find("texture", at)) != std::string::npos;) {
    auto after = at + 7;
    while (after < body.size() && std::isspace(static_cast<unsigned char>(body[after]))) ++after;
    const bool boundary = at == 0 || !(std::isalnum(static_cast<unsigned char>(body[at - 1])) || body[at - 1] == '_');
    if (boundary && after < body.size() && body[after] == '(') {
      body.replace(at, 7, "rpeSample");
      at += 9;
    } else at += 7;
  }
  replaceAllText(body, "texture2DProj", "rpeSampleProj");
  replaceAllText(body, "texture2D", "rpeSample");
  body = replaceWord(body, "texture", "u_texture_legacy");
  replaceAllText(body, "void main", "void rpeMain");
  replaceAllText(body, "uniform vec2 resolution;", "");
  return std::string(physicalPixels ? "precision highp float;\n" : "precision mediump float;\n") +
      (physicalPixels ? "uniform highp vec2 effectSurfaceSize;\nhighp vec4 effectFragCoord;\n" : "") +
      "uniform sampler2D u_texture;\n"
      "varying vec2 v_texCoord;\n"
      "uniform vec2 rpeRectMin;\n"
      "uniform vec2 rpeRectMax;\n"
      "uniform vec2 resolution;\n"
      "vec2 rpeCoordinate;\n"
      "vec4 rpeSample(sampler2D source, vec2 coordinate) {\n"
      "  vec2 local = (coordinate - " + origin + ") / " + size + ";\n"
      "  if (local.x < 0.0 || local.x > 1.0 || local.y < 0.0 || local.y > 1.0) return vec4(0.0);\n"
      "  return texture2D(source, mix(rpeRectMin, rpeRectMax, local));\n"
      "}\n"
      "vec4 rpeSampleProj(sampler2D source, vec4 coordinate) { return rpeSample(source, coordinate.xy / coordinate.w); }\n"
      "vec4 rpeSampleProj(sampler2D source, vec3 coordinate) { return rpeSample(source, coordinate.xy / coordinate.z); }\n" +
      body +
      "\nvoid main() {\n"
      "  if (v_texCoord.x < rpeRectMin.x || v_texCoord.x > rpeRectMax.x || "
      "v_texCoord.y < rpeRectMin.y || v_texCoord.y > rpeRectMax.y) gl_FragColor = vec4(0.0);\n"
      "  else {\n"
      "    rpeCoordinate = " + origin + " + (v_texCoord - rpeRectMin) / "
      "(rpeRectMax - rpeRectMin) * " + size + ";\n"
      + (physicalPixels ? "    effectFragCoord = vec4(gl_FragCoord.xy - rpeRectMin * effectSurfaceSize, gl_FragCoord.zw);\n" : "") +
      "    rpeMain();\n"
      "  }\n"
      "}\n";
}

} // namespace

bool declaresRpeScreenTexture(std::string_view source) {
  return screenTextureDeclaration(source).first != std::string::npos;
}

std::string prepareShaderSourceForLanguage(bool fragment, bool esProfile,
    const std::string& source, bool rpeViewport, bool physicalPixels) {
  const std::string adapted = fragment ? adaptLegacyEffect(source, rpeViewport, physicalPixels) : source;
  std::string body = replaceWord(adapted, "attribute", "in");
  body = replaceWord(body, "varying", fragment ? "in" : "out");
  body = replaceWord(body, "texture2D", "texture");
  body = replaceWord(body, "gl_FragColor", "fragmentColor");
  body = replaceWord(body, "gl_FragData[0]", "fragmentColor");

  // Drop any author-supplied version directive: the build context decides it.
  std::string stripped;
  for (const auto& line : splitLines(body)) {
    if (startsWithVersion(line)) continue;
    stripped += line;
    stripped.push_back('\n');
  }

  const bool needsOutput = fragment && !declaresFragmentOutput(stripped);
  std::string out;
  if (esProfile) {
    out = "#version 300 es\n";
    if (fragment) {
      // The ES fragment language declares no default precision for floating point types,
      // so a precision statement has to be in scope before the first float declaration.
      // That declaration can come from the body itself as well as from the injected colour
      // output, and a body may place its own precision statement after anything injected
      // here, so the default is always emitted first. Without it the program fails to
      // compile on a conforming ES implementation, and every draw that uses it is lost.
      out += "#ifdef GL_FRAGMENT_PRECISION_HIGH\n"
          "precision highp float;\n"
          "#else\n"
          "precision mediump float;\n"
          "#endif\n";
    }
  } else {
    out = "#version 330 core\n";
  }
  if (needsOutput) out += "out vec4 fragmentColor;\n";
  out += stripped;
  return out;
}

std::string prepareShaderSource(bool fragment, const std::string& source, bool rpeViewport, bool physicalPixels) {
#ifdef RECHIGROS_GLES
  return prepareShaderSourceForLanguage(fragment, true, source, rpeViewport, physicalPixels);
#else
  return prepareShaderSourceForLanguage(fragment, false, source, rpeViewport, physicalPixels);
#endif
}

ShaderProgram::~ShaderProgram() { reset(); }

ShaderProgram::ShaderProgram(ShaderProgram&& other) noexcept
    : program_(other.program_), locations_(std::move(other.locations_)),
      types_(std::move(other.types_)), log_(std::move(other.log_)) {
  other.program_ = 0;
}

ShaderProgram& ShaderProgram::operator=(ShaderProgram&& other) noexcept {
  if (this != &other) {
    reset();
    program_ = other.program_;
    locations_ = std::move(other.locations_);
    types_ = std::move(other.types_);
    log_ = std::move(other.log_);
    other.program_ = 0;
  }
  return *this;
}

void ShaderProgram::reset() noexcept {
  if (program_ != 0) glDeleteProgram(program_);
  program_ = 0;
  locations_.clear();
  types_.clear();
  log_.clear();
}

namespace {
unsigned int compile(GLenum type, const std::string& source, std::string& log) {
  const unsigned int shader = glCreateShader(type);
  if (shader == 0) {
    log += "glCreateShader failed\n";
    return 0;
  }
  const char* text = source.c_str();
  glShaderSource(shader, 1, &text, nullptr);
  glCompileShader(shader);
  GLint ok = GL_FALSE;
  glGetShaderiv(shader, GL_COMPILE_STATUS, &ok);
  if (ok != GL_TRUE) {
    GLint length = 0;
    glGetShaderiv(shader, GL_INFO_LOG_LENGTH, &length);
    std::string info(static_cast<std::size_t>(length > 1 ? length : 1), '\0');
    glGetShaderInfoLog(shader, static_cast<GLsizei>(info.size()), nullptr, info.data());
    log += (type == GL_VERTEX_SHADER ? "vertex: " : "fragment: ");
    log += info;
    log.push_back('\n');
    glDeleteShader(shader);
    return 0;
  }
  return shader;
}
} // namespace

bool ShaderProgram::build(const std::string& vertexSource, const std::string& fragmentSource,
    bool rpeViewport, bool physicalPixels) noexcept {
  reset();
  const std::string vertex = prepareShaderSource(false, vertexSource);
  const std::string fragment = prepareShaderSource(true, fragmentSource, rpeViewport, physicalPixels);
  const unsigned int vertexShader = compile(GL_VERTEX_SHADER, vertex, log_);
  const unsigned int fragmentShader = compile(GL_FRAGMENT_SHADER, fragment, log_);
  if (vertexShader == 0 || fragmentShader == 0) {
    if (vertexShader != 0) glDeleteShader(vertexShader);
    if (fragmentShader != 0) glDeleteShader(fragmentShader);
    return false;
  }
  program_ = glCreateProgram();
  glAttachShader(program_, vertexShader);
  glAttachShader(program_, fragmentShader);
  glLinkProgram(program_);
  glDeleteShader(vertexShader);
  glDeleteShader(fragmentShader);
  GLint linked = GL_FALSE;
  glGetProgramiv(program_, GL_LINK_STATUS, &linked);
  if (linked != GL_TRUE) {
    GLint length = 0;
    glGetProgramiv(program_, GL_INFO_LOG_LENGTH, &length);
    std::string info(static_cast<std::size_t>(length > 1 ? length : 1), '\0');
    glGetProgramInfoLog(program_, static_cast<GLsizei>(info.size()), nullptr, info.data());
    log_ += "link: ";
    log_ += info;
    glDeleteProgram(program_);
    program_ = 0;
    return false;
  }
  GLint count = 0;
  GLint maximumNameLength = 0;
  glGetProgramiv(program_, GL_ACTIVE_UNIFORMS, &count);
  glGetProgramiv(program_, GL_ACTIVE_UNIFORM_MAX_LENGTH, &maximumNameLength);
  std::vector<GLchar> uniformName(static_cast<std::size_t>(
      maximumNameLength > 0 ? maximumNameLength : 1));
  for (GLint index = 0; index < count; ++index) {
    GLsizei length = 0;
    GLint size = 0;
    GLenum type = 0;
    glGetActiveUniform(program_, static_cast<GLuint>(index),
        static_cast<GLsizei>(uniformName.size()), &length, &size, &type, uniformName.data());
    std::string name(uniformName.data(), static_cast<std::size_t>(length > 0 ? length : 0));
    if (name.ends_with("[0]")) name.resize(name.size() - 3);
    types_[name] = static_cast<int>(type);
  }
  return true;
}

void ShaderProgram::use() const noexcept { glUseProgram(program_); }

int ShaderProgram::attribute(const char* name) const {
  if (program_ == 0) return -1;
  const std::string key(name);
  if (const auto it = locations_.find(key); it != locations_.end()) return it->second;
  const int location = glGetAttribLocation(program_, name);
  locations_.emplace(key, location);
  return location;
}

int ShaderProgram::uniform(const char* name) const {
  if (program_ == 0) return -1;
  const std::string key(name);
  if (const auto it = locations_.find(key); it != locations_.end()) return it->second;
  const int location = glGetUniformLocation(program_, key.c_str());
  locations_.emplace(key, location);
  return location;
}

int ShaderProgram::uniformType(const char* name) const {
  if (const auto it = types_.find(name); it != types_.end()) return it->second;
  return 0;
}

void ShaderProgram::set1f(const char* name, float value) const {
  const int location = uniform(name);
  if (location >= 0) glUniform1f(location, value);
}

void ShaderProgram::set2f(const char* name, float a, float b) const {
  const int location = uniform(name);
  if (location >= 0) glUniform2f(location, a, b);
}

void ShaderProgram::set3f(const char* name, float a, float b, float c) const {
  const int location = uniform(name);
  if (location >= 0) glUniform3f(location, a, b, c);
}

void ShaderProgram::set4f(const char* name, float a, float b, float c, float d) const {
  const int location = uniform(name);
  if (location >= 0) glUniform4f(location, a, b, c, d);
}

void ShaderProgram::set1i(const char* name, int value) const {
  const int location = uniform(name);
  if (location >= 0) glUniform1i(location, value);
}

void ShaderProgram::set2fv(const char* name, int count, const float* values) const {
  if (count <= 0 || values == nullptr) return;
  // An array uniform may be registered under its base name or as "name[0]" depending on the
  // driver and the reflection path, so both are probed.
  int location = uniform(name);
  if (location < 0) {
    std::string indexed(name);
    indexed += "[0]";
    location = uniform(indexed.c_str());
  }
  if (location >= 0) glUniform2fv(location, count, values);
}

void ShaderProgram::set4fv(const char* name, int count, const float* values) const {
  if (count <= 0 || values == nullptr) return;
  int location = uniform(name);
  if (location < 0) {
    const std::string indexed = std::string(name) + "[0]";
    location = uniform(indexed.c_str());
  }
  if (location >= 0) glUniform4fv(location, count, values);
}

void ShaderProgram::setMat4(const char* name, const float* value) const {
  const int location = uniform(name);
  if (location >= 0) glUniformMatrix4fv(location, 1, GL_FALSE, value);
}

} // namespace rechigros::render::gl
