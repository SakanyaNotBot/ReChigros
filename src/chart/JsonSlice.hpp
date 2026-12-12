#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cctype>
#include <cstddef>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#if defined(__aarch64__) || defined(__ARM_NEON)
#include <arm_neon.h>
#elif defined(__SSE2__) || defined(_M_X64)
#include <emmintrin.h>
#endif

namespace rechigros::chart::json_slice {

inline bool skipString(std::string_view text, std::size_t& index) {
  if (index >= text.size() || text[index] != '"') return false;
  ++index;
  while (index < text.size()) {
    const auto quote = text.find('"', index);
    if (quote == std::string_view::npos) { index = text.size(); return false; }
    auto escapes = quote;
    while (escapes > index && text[escapes - 1] == '\\') --escapes;
    if ((quote - escapes) % 2 == 0) { index = quote; return true; }
    index = quote + 1;
  }
  return false;
}

inline std::size_t nextStructural(std::string_view text, std::size_t index) {
  while (text.size() - index >= 16) {
#if defined(__aarch64__) || defined(__ARM_NEON)
    const auto bytes = vld1q_u8(reinterpret_cast<const std::uint8_t*>(text.data() + index));
    auto matches = vorrq_u8(vceqq_u8(bytes, vdupq_n_u8('{')), vceqq_u8(bytes, vdupq_n_u8('}')));
    matches = vorrq_u8(matches, vorrq_u8(vceqq_u8(bytes, vdupq_n_u8('[')), vceqq_u8(bytes, vdupq_n_u8(']'))));
    matches = vorrq_u8(matches, vceqq_u8(bytes, vdupq_n_u8('"')));
    const auto words = vreinterpretq_u64_u8(matches);
    const auto first = vgetq_lane_u64(words, 0);
    const auto second = vgetq_lane_u64(words, 1);
    if (first != 0) return index + std::countr_zero(first) / 8;
    if (second != 0) return index + 8 + std::countr_zero(second) / 8;
#elif defined(__SSE2__) || defined(_M_X64)
    const auto bytes = _mm_loadu_si128(reinterpret_cast<const __m128i*>(text.data() + index));
    auto matches = _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_set1_epi8('{')), _mm_cmpeq_epi8(bytes, _mm_set1_epi8('}')));
    matches = _mm_or_si128(matches, _mm_or_si128(_mm_cmpeq_epi8(bytes, _mm_set1_epi8('[')), _mm_cmpeq_epi8(bytes, _mm_set1_epi8(']'))));
    matches = _mm_or_si128(matches, _mm_cmpeq_epi8(bytes, _mm_set1_epi8('"')));
    const auto mask = static_cast<unsigned>(_mm_movemask_epi8(matches));
    if (mask != 0) return index + std::countr_zero(mask);
#else
    break;
#endif
    index += 16;
  }
  while (index < text.size()) {
    const char c = text[index];
    if (c == '{' || c == '}' || c == '[' || c == ']' || c == '"') return index;
    ++index;
  }
  return index;
}

inline bool skipValue(std::string_view text, std::size_t& index) {
  while (index < text.size() && std::isspace(static_cast<unsigned char>(text[index])) != 0) {
    ++index;
  }
  if (index >= text.size()) return false;
  if (text[index] == '"') {
    if (!skipString(text, index)) return false;
    ++index;
    return true;
  }
  if (text[index] == '{' || text[index] == '[') {
    int depth = 0;
    while (index < text.size()) {
      index = nextStructural(text, index);
      if (index == text.size()) return false;
      const char character = text[index];
      if (character == '"') {
        if (!skipString(text, index)) return false;
        ++index;
        continue;
      }
      if (character == '{' || character == '[') {
        ++depth;
      } else if (character == '}' || character == ']') {
        --depth;
        if (depth == 0) {
          ++index;
          return true;
        }
      }
      ++index;
    }
    return false;
  }
  while (index < text.size()) {
    const char character = text[index];
    if (character == ',' || character == ']' || character == '}' ||
        std::isspace(static_cast<unsigned char>(character)) != 0) {
      break;
    }
    ++index;
  }
  return true;
}

inline bool findTopLevelValue(std::string_view text,
    std::initializer_list<std::string_view> keys, std::size_t& valueBegin,
    std::size_t& valueEnd, bool requireUnique = false) {
  std::size_t index = 0;
  int depth = 0;
  bool found = false;
  while (index < text.size()) {
    const char character = text[index];
    if (character == '"') {
      const std::size_t keyStart = index;
      if (!skipString(text, index)) return false;
      const std::size_t keyEnd = index;
      ++index;
      if (depth == 1) {
        std::size_t cursor = index;
        while (cursor < text.size() &&
            std::isspace(static_cast<unsigned char>(text[cursor])) != 0) {
          ++cursor;
        }
        if (cursor < text.size() && text[cursor] == ':') {
          ++cursor;
          const std::string_view key = text.substr(keyStart + 1, keyEnd - keyStart - 1);
          for (const std::string_view wanted : keys) {
            if (key != wanted) continue;
            std::size_t begin = cursor;
            while (begin < text.size() &&
                std::isspace(static_cast<unsigned char>(text[begin])) != 0) {
              ++begin;
            }
            std::size_t end = begin;
            if (!skipValue(text, end)) return false;
            if (found) return false;
            valueBegin = begin;
            valueEnd = end;
            if (!requireUnique) return true;
            found = true;
          }
        }
      }
      continue;
    }
    if (character == '{' || character == '[') {
      ++depth;
    } else if (character == '}' || character == ']') {
      if (depth == 0) return false;
      --depth;
    }
    ++index;
  }
  return found;
}

inline bool splitArray(std::string_view text, std::size_t begin, std::size_t end,
    std::vector<std::pair<std::size_t, std::size_t>>& elements) {
  if (begin >= end || text[begin] != '[' || text[end - 1] != ']') return false;
  const std::size_t closing = end - 1;
  std::size_t index = begin + 1;
  while (index < closing) {
    while (index < closing && std::isspace(static_cast<unsigned char>(text[index])) != 0) {
      ++index;
    }
    if (index >= closing) break;
    const std::size_t elementBegin = index;
    if (!skipValue(text, index)) return false;
    std::size_t elementEnd = index;
    while (elementEnd > elementBegin &&
        std::isspace(static_cast<unsigned char>(text[elementEnd - 1])) != 0) {
      --elementEnd;
    }
    elements.emplace_back(elementBegin, elementEnd);
    while (index < closing && std::isspace(static_cast<unsigned char>(text[index])) != 0) {
      ++index;
    }
    if (index < closing && text[index] == ',') {
      ++index;
      while (index < closing && std::isspace(static_cast<unsigned char>(text[index])) != 0) ++index;
      if (index >= closing) return false;
      continue;
    }
    if (index < closing) return false;
  }
  return true;
}

template<class Visitor>
inline bool forEachMember(std::string_view text, Visitor&& visitor) {
  std::size_t index = 0;
  const auto spaces = [&]() {
    while (index < text.size() && std::isspace(static_cast<unsigned char>(text[index]))) ++index;
  };
  spaces();
  if (index == text.size() || text[index++] != '{') return false;
  for (;;) {
    spaces();
    if (index == text.size()) return false;
    if (text[index] == '}') return true;
    const auto keyStart = index;
    if (!skipString(text, index)) return false;
    const auto keyEnd = index++;
    spaces();
    if (index == text.size() || text[index++] != ':') return false;
    spaces();
    const auto begin = index;
    if (!skipValue(text, index)) return false;
    visitor(text.substr(keyStart + 1, keyEnd - keyStart - 1), begin, index);
    spaces();
    if (index < text.size() && text[index] == ',') { ++index; continue; }
    return index < text.size() && text[index] == '}';
  }
}

inline std::string buildSkeleton(std::string_view text,
    std::vector<std::pair<std::size_t, std::size_t>> replacements) {
  std::sort(replacements.begin(), replacements.end(),
      [](const auto& first, const auto& second) { return first.first < second.first; });
  std::string skeleton;
  skeleton.reserve(text.size() / 32 + 1024);
  std::size_t cursor = 0;
  for (const auto& [begin, end] : replacements) {
    skeleton.append(text.substr(cursor, begin - cursor));
    skeleton += "[]";
    cursor = end;
  }
  skeleton.append(text.substr(cursor));
  return skeleton;
}

} // namespace rechigros::chart::json_slice
