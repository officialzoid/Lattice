#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

#include <nanosvg.h>

struct SvgBitmap {
  int w = 0;
  int h = 0;
  int pad = 0;
  std::vector<uint32_t> pixels;
};

namespace svg_detail {

struct Vec2 {
  float x;
  float y;
};

struct Edge {
  Vec2 a;
  Vec2 b;
};

struct Rgba {
  float r = 0.0f;
  float g = 0.0f;
  float b = 0.0f;
  float a = 0.0f;
};


inline Vec2 mid(Vec2 a, Vec2 b) {
  return {(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f};
}


inline void flatten(std::vector<Edge>& edges, Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, int depth = 0) {
  float ax = 3.0f * p1.x - 2.0f * p0.x - p3.x;
  float ay = 3.0f * p1.y - 2.0f * p0.y - p3.y;
  float bx = 3.0f * p2.x - 2.0f * p3.x - p0.x;
  float by = 3.0f * p2.y - 2.0f * p3.y - p0.y;

  if (depth >= 8 || std::max(ax * ax, bx * bx) + std::max(ay * ay, by * by) <= 0.64f) {
    edges.push_back({p0, p3});
    return;
  }

  Vec2 p01 = mid(p0, p1), p12 = mid(p1, p2), p23 = mid(p2, p3);
  Vec2 p012 = mid(p01, p12), p123 = mid(p12, p23);
  Vec2 m = mid(p012, p123);

  flatten(edges, p0, p01, p012, m, depth + 1);
  flatten(edges, m, p123, p23, p3, depth + 1);
}


inline void fill_coverage(std::vector<float>& mask, int w, int h, const std::vector<Edge>& edges, bool even_odd) {
  std::vector<std::pair<float, int>> hits;
  for (int y = 0; y < h; ++y) {
    for (int s = 0; s < 4; ++s) {
      float sy = y + (s + 0.5f) * 0.25f;
      hits.clear();
      for (const Edge& e : edges) {
        if ((e.a.y <= sy) == (e.b.y <= sy)) { continue; }
        float x = e.a.x + (sy - e.a.y) * (e.b.x - e.a.x) / (e.b.y - e.a.y);
        hits.push_back({x, e.b.y > e.a.y ? 1 : -1});
      }
      std::sort(hits.begin(), hits.end());

      int winding = 0;
      for (size_t i = 0; i + 1 < hits.size(); ++i) {
        winding += hits[i].second;
        if (even_odd ? (winding & 1) == 0 : winding == 0) { continue; }
        float x0 = std::max(0.0f, hits[i].first);
        float x1 = std::min(float(w), hits[i + 1].first);
        for (int x = int(x0); x < x1; ++x) {
          mask[size_t(y) * w + x] += 0.25f * (std::min(x1, x + 1.0f) - std::max(x0, float(x)));
        }
      }
    }
  }
}


inline void stroke_coverage(std::vector<float>& mask, int w, int h, const std::vector<Edge>& edges, float width) {
  float reach = std::max(width, 1.0f) * 0.5f + 0.5f;
  float strength = std::min(width, 1.0f);

  for (const Edge& e : edges) {
    int x0 = std::max(0, int(std::min(e.a.x, e.b.x) - reach));
    int y0 = std::max(0, int(std::min(e.a.y, e.b.y) - reach));
    int x1 = std::min(w - 1, int(std::max(e.a.x, e.b.x) + reach));
    int y1 = std::min(h - 1, int(std::max(e.a.y, e.b.y) + reach));
    float vx = e.b.x - e.a.x;
    float vy = e.b.y - e.a.y;
    float l2 = vx * vx + vy * vy;

    for (int y = y0; y <= y1; ++y) {
      for (int x = x0; x <= x1; ++x) {
        float wx = x + 0.5f - e.a.x;
        float wy = y + 0.5f - e.a.y;
        float t = l2 > 1e-8f ? std::clamp((wx * vx + wy * vy) / l2, 0.0f, 1.0f) : 0.0f;
        float dx = wx - vx * t;
        float dy = wy - vy * t;
        float cov = std::clamp(reach - std::sqrt(dx * dx + dy * dy), 0.0f, 1.0f) * strength;
        float& out = mask[size_t(y) * w + x];
        out = std::max(out, cov);
      }
    }
  }
}


inline Rgba unpack(unsigned int c) {
  return {(c & 0xff) / 255.0f, ((c >> 8) & 0xff) / 255.0f, ((c >> 16) & 0xff) / 255.0f, (c >> 24) / 255.0f};
}


inline Rgba sample(const NSVGpaint& paint, float x, float y) {
  if (paint.type == NSVG_PAINT_COLOR) { return unpack(paint.color); }

  const NSVGgradient& g = *paint.gradient;
  if (g.nstops <= 0) { return {}; }

  const float* m = g.xform;
  float t = x * m[1] + y * m[3] + m[5];
  if (paint.type == NSVG_PAINT_RADIAL_GRADIENT) { t = std::hypot(x * m[0] + y * m[2] + m[4], t); }

  int i = 0;
  while (i < g.nstops && g.stops[i].offset < t) { ++i; }
  if (i == 0) { return unpack(g.stops[0].color); }
  if (i == g.nstops) { return unpack(g.stops[i - 1].color); }

  Rgba a = unpack(g.stops[i - 1].color);
  Rgba b = unpack(g.stops[i].color);
  float k = (t - g.stops[i - 1].offset) / std::max(g.stops[i].offset - g.stops[i - 1].offset, 1e-6f);
  return {a.r + (b.r - a.r) * k, a.g + (b.g - a.g) * k, a.b + (b.b - a.b) * k, a.a + (b.a - a.a) * k};
}


inline uint32_t pack(float v) {
  return uint32_t(std::clamp(v, 0.0f, 1.0f) * 255.0f + 0.5f);
}

}


inline SvgBitmap svg_rasterize(const char* svg, int size_px) {
  using namespace svg_detail;

  SvgBitmap out;
  if (!svg || size_px <= 0) { return out; }

  std::string source = svg;
  NSVGimage* image = nsvgParse(source.data(), "px", 96.0f);
  if (!image) { return out; }
  if (image->width <= 0.0f || image->height <= 0.0f) {
    nsvgDelete(image);
    return out;
  }

  float scale = size_px / std::max(image->width, image->height);
  float max_stroke = 0.0f;
  for (const NSVGshape* s = image->shapes; s; s = s->next) {
    if (s->stroke.type != NSVG_PAINT_NONE) { max_stroke = std::max(max_stroke, s->strokeWidth * scale); }
  }

  out.pad = int(std::ceil(std::min(max_stroke, float(size_px)) * 0.5f)) + 1;
  out.w = out.h = size_px + out.pad * 2;
  float ox = out.pad + (size_px - image->width * scale) * 0.5f;
  float oy = out.pad + (size_px - image->height * scale) * 0.5f;

  size_t count = size_t(out.w) * size_t(out.h);
  std::vector<Rgba> canvas(count);
  std::vector<float> mask(count);
  std::vector<Edge> edges;

  for (const NSVGshape* s = image->shapes; s; s = s->next) {
    if (!(s->flags & NSVG_FLAGS_VISIBLE)) { continue; }

    for (int order = 0; order < 3; ++order) {
      int op = (s->paintOrder >> (order * 2)) & 3;
      if (op == NSVG_PAINT_MARKERS) { continue; }
      bool fill = op == NSVG_PAINT_FILL;
      const NSVGpaint& paint = fill ? s->fill : s->stroke;
      float width = s->strokeWidth * scale;
      if (paint.type <= NSVG_PAINT_NONE || (!fill && width <= 0.01f)) { continue; }

      edges.clear();
      for (const NSVGpath* path = s->paths; path; path = path->next) {
        auto at = [&](int i) { return Vec2{path->pts[i * 2] * scale + ox, path->pts[i * 2 + 1] * scale + oy}; };
        for (int i = 0; i + 3 < path->npts; i += 3) { flatten(edges, at(i), at(i + 1), at(i + 2), at(i + 3)); }
        if (fill && path->npts > 1) { edges.push_back({at(path->npts - 1), at(0)}); }
      }

      std::fill(mask.begin(), mask.end(), 0.0f);
      if (fill) { fill_coverage(mask, out.w, out.h, edges, s->fillRule == NSVG_FILLRULE_EVENODD); }
      else { stroke_coverage(mask, out.w, out.h, edges, width); }

      for (size_t i = 0; i < count; ++i) {
        if (mask[i] <= 0.0f) { continue; }
        float x = (i % out.w + 0.5f - ox) / scale;
        float y = (i / out.w + 0.5f - oy) / scale;
        Rgba c = sample(paint, x, y);
        float a = c.a * s->opacity * std::min(mask[i], 1.0f);
        float inv = 1.0f - a;
        Rgba& d = canvas[i];
        d = {c.r * a + d.r * inv, c.g * a + d.g * inv, c.b * a + d.b * inv, a + d.a * inv};
      }
    }
  }
  nsvgDelete(image);

  out.pixels.resize(count);
  for (size_t i = 0; i < count; ++i) {
    const Rgba& c = canvas[i];
    float k = c.a > 0.0f ? 1.0f / c.a : 0.0f;
    out.pixels[i] = pack(c.r * k) | (pack(c.g * k) << 8) | (pack(c.b * k) << 16) | (pack(c.a) << 24);
  }
  return out;
}
