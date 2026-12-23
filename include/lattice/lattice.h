#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

struct ID3D11Device;
struct ID3D11DeviceContext;
struct ID3D11ShaderResourceView;

struct LatColor {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;

  constexpr LatColor alpha(float new_a) const {
    return {r, g, b, std::clamp(new_a, 0.0f, 1.0f)};
  }

  constexpr LatColor opacity(float factor) const {
    return {r, g, b, a * std::clamp(factor, 0.0f, 1.0f)};
  }

  constexpr LatColor blend(LatColor over) const {
    if (over.a >= 1.0f) { return over; }
    if (over.a <= 0.0f) { return *this; }
    float inv = 1.0f - over.a;
    return {
      r * inv + over.r * over.a,
      g * inv + over.g * over.a,
      b * inv + over.b * over.a,
      a,
    };
  }
};


constexpr LatColor lat_rgb(uint32_t hex) {
  return {
    ((hex >> 16) & 0xff) / 255.0f,
    ((hex >> 8) & 0xff) / 255.0f,
    (hex & 0xff) / 255.0f,
    1.0f,
  };
}


constexpr LatColor lat_rgba(uint32_t hex) {
  return {
    ((hex >> 24) & 0xff) / 255.0f,
    ((hex >> 16) & 0xff) / 255.0f,
    ((hex >> 8) & 0xff) / 255.0f,
    (hex & 0xff) / 255.0f,
  };
}


inline LatColor lat_hsla(float h, float s, float l, float a = 1.0f) {
  h = std::clamp(h, 0.0f, 1.0f);
  s = std::clamp(s, 0.0f, 1.0f);
  l = std::clamp(l, 0.0f, 1.0f);
  a = std::clamp(a, 0.0f, 1.0f);

  float c = (1.0f - std::fabs(2.0f * l - 1.0f)) * s;
  float x = c * (1.0f - std::fabs(std::fmod(h * 6.0f, 2.0f) - 1.0f));
  float m = l - c * 0.5f;
  float cm = c + m;
  float xm = x + m;

  float r = m;
  float g = m;
  float b = m;
  int sector = int(std::floor(h * 6.0f));
  if (sector == 0 || sector == 6) { r = cm; g = xm; }
  else if (sector == 1) { r = xm; g = cm; }
  else if (sector == 2) { g = cm; b = xm; }
  else if (sector == 3) { g = xm; b = cm; }
  else if (sector == 4) { r = xm; b = cm; }
  else { r = cm; b = xm; }

  return {std::clamp(r, 0.0f, 1.0f), std::clamp(g, 0.0f, 1.0f), std::clamp(b, 0.0f, 1.0f), a};
}

enum class LatAlign {
  Leading,
  Center,
  Trailing
};

enum class LatWeight {
  Regular = 400,
  Medium = 500,
  SemiBold = 600,
  Bold = 700
};

enum class LatFont : uint8_t {
  UI = 0,
  Mono = 1,
  Serif = 2,
  Icon = 3
};

class LatContext {
public:
  LatContext();
  ~LatContext();

  LatContext(const LatContext&) = delete;
  LatContext& operator=(const LatContext&) = delete;
  LatContext(LatContext&&) noexcept;
  LatContext& operator=(LatContext&&) noexcept;

  bool init(HWND hwnd, uint32_t width_px, uint32_t height_px, float dpi_scale = 1.0f);
  void shutdown();
  bool is_ready() const;
  const std::string& last_error() const;

  void resize(uint32_t width_px, uint32_t height_px);
  void set_dpi_scale(float dpi_scale);
  float dpi_scale() const;
  float width_dip() const;
  float height_dip() const;
  uint32_t width_px() const;
  uint32_t height_px() const;
  ID3D11Device* d3d_device() const;
  ID3D11DeviceContext* d3d_context() const;

  bool load_font(const void* data, size_t size);
  bool load_font_file(const wchar_t* path);

  void begin_frame(LatColor clear_color);
  void end_frame(bool vsync = true);
  void flush();

  void push_clip(float x, float y, float w, float h);
  void pop_clip();

  void draw_rect(float x, float y, float w, float h, LatColor color, float radius = 0.0f);
  void draw_circle(float cx, float cy, float radius, LatColor color);
  void draw_texture(ID3D11ShaderResourceView* srv, float x, float y, float w, float h, float radius = 0.0f);
  void draw_svg(const char* svg, float x, float y, float size_dip, LatColor color);
  void draw_svg_colored(const char* svg, float x, float y, float size_dip, float opacity = 1.0f);
  void draw_text(const std::wstring& text, float x, float y, float w, float h,
                 float size_dip, LatColor color,
                 LatWeight weight = LatWeight::Regular,
                 LatAlign align = LatAlign::Leading,
                 LatFont font = LatFont::UI);
  float measure_text(const std::wstring& text, float size_dip,
                     LatWeight weight = LatWeight::Regular,
                     LatFont font = LatFont::UI);

private:
  struct Impl;
  std::unique_ptr<Impl> impl;
};