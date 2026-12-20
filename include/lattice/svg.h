#pragma once

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <vector>

struct SvgBitmap {
  int w = 0;
  int h = 0;
  int pad = 2;
  std::vector<uint32_t> pixels;
};

namespace svg_detail {

struct Vec2 {
  float x;
  float y;
};

struct Subpath {
  std::vector<Vec2> pts;
  bool closed = false;
};


inline uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
}


inline void skip_ws(const char*& p) {
  while (*p && (std::isspace(static_cast<unsigned char>(*p)) || *p == ',')) { ++p; }
}


inline bool has_num(const char* p) {
  skip_ws(p);
  return *p && (std::isdigit(static_cast<unsigned char>(*p)) || *p == '-' || *p == '+' || *p == '.');
}


inline float read_num(const char*& p) {
  skip_ws(p);
  if (!*p) { return 0.0f; }
  char* end = nullptr;
  float val = std::strtof(p, &end);
  p = (end > p) ? end : p + 1;
  return val;
}


inline int read_flag(const char*& p) {
  skip_ws(p);
  int val = (*p == '1') ? 1 : 0;
  if (*p) { ++p; }
  return val;
}


inline void flatten_cubic(std::vector<Vec2>& pts, Vec2 p0, Vec2 p1, Vec2 p2, Vec2 p3, float tol_sq, int depth) {
  if (depth >= 8) {
    pts.push_back(p3);
    return;
  }

  float dx = p3.x - p0.x;
  float dy = p3.y - p0.y;
  float d2 = dx * dx + dy * dy;

  bool flat = false;
  if (d2 < 1e-6f) {
    float l1 = (p1.x - p0.x) * (p1.x - p0.x) + (p1.y - p0.y) * (p1.y - p0.y);
    float l2 = (p2.x - p0.x) * (p2.x - p0.x) + (p2.y - p0.y) * (p2.y - p0.y);
    flat = std::max(l1, l2) <= tol_sq;
  } else {
    float c1 = std::fabs((p1.x - p0.x) * dy - (p1.y - p0.y) * dx);
    float c2 = std::fabs((p2.x - p0.x) * dy - (p2.y - p0.y) * dx);
    float mc = std::max(c1, c2);
    flat = mc * mc <= tol_sq * d2;
  }

  if (flat) {
    pts.push_back(p3);
    return;
  }

  Vec2 p01{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
  Vec2 p12{(p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f};
  Vec2 p23{(p2.x + p3.x) * 0.5f, (p2.y + p3.y) * 0.5f};
  Vec2 p012{(p01.x + p12.x) * 0.5f, (p01.y + p12.y) * 0.5f};
  Vec2 p123{(p12.x + p23.x) * 0.5f, (p12.y + p23.y) * 0.5f};
  Vec2 mid{(p012.x + p123.x) * 0.5f, (p012.y + p123.y) * 0.5f};

  flatten_cubic(pts, p0, p01, p012, mid, tol_sq, depth + 1);
  flatten_cubic(pts, mid, p123, p23, p3, tol_sq, depth + 1);
}


inline void flatten_quad(std::vector<Vec2>& pts, Vec2 p0, Vec2 p1, Vec2 p2, float tol_sq, int depth) {
  if (depth >= 8) {
    pts.push_back(p2);
    return;
  }

  float dx = p2.x - p0.x;
  float dy = p2.y - p0.y;
  float d2 = dx * dx + dy * dy;

  bool flat = false;
  if (d2 < 1e-6f) {
    float l1 = (p1.x - p0.x) * (p1.x - p0.x) + (p1.y - p0.y) * (p1.y - p0.y);
    flat = l1 <= tol_sq;
  } else {
    float c = (p1.x - p0.x) * dy - (p1.y - p0.y) * dx;
    flat = c * c <= tol_sq * d2;
  }

  if (flat) {
    pts.push_back(p2);
    return;
  }

  Vec2 p01{(p0.x + p1.x) * 0.5f, (p0.y + p1.y) * 0.5f};
  Vec2 p12{(p1.x + p2.x) * 0.5f, (p1.y + p2.y) * 0.5f};
  Vec2 mid{(p01.x + p12.x) * 0.5f, (p01.y + p12.y) * 0.5f};

  flatten_quad(pts, p0, p01, mid, tol_sq, depth + 1);
  flatten_quad(pts, mid, p12, p2, tol_sq, depth + 1);
}


inline void flatten_arc(std::vector<Vec2>& pts, Vec2 p0, float rx, float ry, float phi_deg,
                        int large_arc, int sweep, Vec2 p1, float scale) {
  if (std::fabs(p0.x - p1.x) < 1e-4f && std::fabs(p0.y - p1.y) < 1e-4f) { return; }
  if (rx <= 1e-4f || ry <= 1e-4f) {
    pts.push_back(p1);
    return;
  }

  rx = std::fabs(rx);
  ry = std::fabs(ry);

  float phi = phi_deg * (3.14159265f / 180.0f);
  float cos_p = std::cosf(phi);
  float sin_p = std::sinf(phi);
  float dx2 = (p0.x - p1.x) * 0.5f;
  float dy2 = (p0.y - p1.y) * 0.5f;
  float x1p = cos_p * dx2 + sin_p * dy2;
  float y1p = -sin_p * dx2 + cos_p * dy2;

  float lambda = (x1p * x1p) / (rx * rx) + (y1p * y1p) / (ry * ry);
  if (lambda > 1.0f) {
    float s = std::sqrtf(lambda);
    rx *= s;
    ry *= s;
  }

  float rx2 = rx * rx;
  float ry2 = ry * ry;
  float x1p2 = x1p * x1p;
  float y1p2 = y1p * y1p;
  float den = rx2 * y1p2 + ry2 * x1p2;
  float num = std::max(0.0f, rx2 * ry2 - den);
  float coef = std::sqrtf(num / std::max(den, 1e-8f)) * ((large_arc == sweep) ? -1.0f : 1.0f);
  float cxp = coef * (rx * y1p / ry);
  float cyp = coef * -(ry * x1p / rx);

  float cx = cos_p * cxp - sin_p * cyp + (p0.x + p1.x) * 0.5f;
  float cy = sin_p * cxp + cos_p * cyp + (p0.y + p1.y) * 0.5f;

  auto vec_ang = [](float ux, float uy, float vx, float vy) {
    return std::atan2f(ux * vy - uy * vx, ux * vx + uy * vy);
  };

  float ux = (x1p - cxp) / rx;
  float uy = (y1p - cyp) / ry;
  float vx = (-x1p - cxp) / rx;
  float vy = (-y1p - cyp) / ry;
  float theta1 = vec_ang(1.0f, 0.0f, ux, uy);
  float dtheta = vec_ang(ux, uy, vx, vy);
  constexpr float TWO_PI = 6.2831853f;
  if (!sweep && dtheta > 0.0f) { dtheta -= TWO_PI; }
  if (sweep && dtheta < 0.0f) { dtheta += TWO_PI; }

  int steps = std::clamp(int(std::ceilf(std::fabs(dtheta) * std::max(rx, ry) * scale * 2.0f)), 8, 64);
  for (int i = 1; i <= steps; ++i) {
    float a = theta1 + dtheta * (float(i) / steps);
    float px = rx * std::cosf(a);
    float py = ry * std::sinf(a);
    pts.push_back({cx + cos_p * px - sin_p * py, cy + sin_p * px + cos_p * py});
  }
}


inline std::vector<Subpath> parse_path(const char* d, float scale, float offset) {
  std::vector<Subpath> subs;
  const char* p = d;
  char cmd = 0;
  char last_cmd = 0;
  Vec2 cur{0.0f, 0.0f};
  Vec2 start{0.0f, 0.0f};
  Vec2 last_ctrl{0.0f, 0.0f};
  float tol = 0.2f / std::max(scale, 1e-4f);
  float tol_sq = tol * tol;

  auto add_pt = [&](Vec2 v) {
    if (subs.empty()) { subs.push_back({}); }
    subs.back().pts.push_back({v.x * scale + offset, v.y * scale + offset});
  };

  while (*p) {
    skip_ws(p);
    if (!*p) { break; }

    if (std::isalpha(static_cast<unsigned char>(*p))) {
      cmd = *p++;
    } else if (!has_num(p)) {
      ++p;
      continue;
    }

    bool rel = std::islower(static_cast<unsigned char>(cmd)) != 0;
    char uc = static_cast<char>(std::toupper(static_cast<unsigned char>(cmd)));

    if (uc == 'Z') {
      if (!subs.empty()) {
        subs.back().closed = true;
        cur = start;
      }
      last_cmd = uc;
      continue;
    }

    if (uc == 'M') {
      float x = read_num(p);
      float y = read_num(p);
      if (rel) { x += cur.x; y += cur.y; }
      cur = start = {x, y};
      subs.push_back({});
      add_pt(cur);
      cmd = rel ? 'l' : 'L';
      last_cmd = 'M';
      continue;
    }

    if (uc == 'L') {
      float x = read_num(p);
      float y = read_num(p);
      if (rel) { x += cur.x; y += cur.y; }
      cur = {x, y};
      add_pt(cur);
    } else if (uc == 'H') {
      float x = read_num(p);
      if (rel) { x += cur.x; }
      cur.x = x;
      add_pt(cur);
    } else if (uc == 'V') {
      float y = read_num(p);
      if (rel) { y += cur.y; }
      cur.y = y;
      add_pt(cur);
    } else if (uc == 'C') {
      float x1 = read_num(p), y1 = read_num(p);
      float x2 = read_num(p), y2 = read_num(p);
      float x = read_num(p), y = read_num(p);
      if (rel) {
        x1 += cur.x; y1 += cur.y;
        x2 += cur.x; y2 += cur.y;
        x += cur.x; y += cur.y;
      }
      std::vector<Vec2> tmp;
      flatten_cubic(tmp, cur, {x1, y1}, {x2, y2}, {x, y}, tol_sq, 0);
      for (const auto& pt : tmp) { add_pt(pt); }
      last_ctrl = {x2, y2};
      cur = {x, y};
    } else if (uc == 'S') {
      float x2 = read_num(p), y2 = read_num(p);
      float x = read_num(p), y = read_num(p);
      if (rel) {
        x2 += cur.x; y2 += cur.y;
        x += cur.x; y += cur.y;
      }
      Vec2 c1 = (last_cmd == 'C' || last_cmd == 'S')
        ? Vec2{2.0f * cur.x - last_ctrl.x, 2.0f * cur.y - last_ctrl.y}
        : cur;
      std::vector<Vec2> tmp;
      flatten_cubic(tmp, cur, c1, {x2, y2}, {x, y}, tol_sq, 0);
      for (const auto& pt : tmp) { add_pt(pt); }
      last_ctrl = {x2, y2};
      cur = {x, y};
    } else if (uc == 'Q') {
      float x1 = read_num(p), y1 = read_num(p);
      float x = read_num(p), y = read_num(p);
      if (rel) {
        x1 += cur.x; y1 += cur.y;
        x += cur.x; y += cur.y;
      }
      std::vector<Vec2> tmp;
      flatten_quad(tmp, cur, {x1, y1}, {x, y}, tol_sq, 0);
      for (const auto& pt : tmp) { add_pt(pt); }
      last_ctrl = {x1, y1};
      cur = {x, y};
    } else if (uc == 'T') {
      float x = read_num(p), y = read_num(p);
      if (rel) { x += cur.x; y += cur.y; }
      Vec2 c1 = (last_cmd == 'Q' || last_cmd == 'T')
        ? Vec2{2.0f * cur.x - last_ctrl.x, 2.0f * cur.y - last_ctrl.y}
        : cur;
      std::vector<Vec2> tmp;
      flatten_quad(tmp, cur, c1, {x, y}, tol_sq, 0);
      for (const auto& pt : tmp) { add_pt(pt); }
      last_ctrl = c1;
      cur = {x, y};
    } else if (uc == 'A') {
      float rx = read_num(p), ry = read_num(p);
      float rot = read_num(p);
      int large_a = read_flag(p);
      int sweep = read_flag(p);
      float x = read_num(p), y = read_num(p);
      if (rel) { x += cur.x; y += cur.y; }
      std::vector<Vec2> tmp;
      flatten_arc(tmp, cur, rx, ry, rot, large_a, sweep, {x, y}, scale);
      for (const auto& pt : tmp) { add_pt(pt); }
      cur = {x, y};
    }

    last_cmd = uc;
  }

  return subs;
}


inline float dist_point_seg(Vec2 p, Vec2 a, Vec2 b) {
  float vx = b.x - a.x;
  float vy = b.y - a.y;
  float wx = p.x - a.x;
  float wy = p.y - a.y;
  float l2 = vx * vx + vy * vy;
  float t = (l2 > 1e-8f) ? std::clamp((wx * vx + wy * vy) / l2, 0.0f, 1.0f) : 0.0f;
  float dx = p.x - (a.x + vx * t);
  float dy = p.y - (a.y + vy * t);
  return std::sqrtf(dx * dx + dy * dy);
}


inline bool point_in_subpaths(Vec2 p, const std::vector<Subpath>& subs) {
  int winding = 0;
  for (const auto& sp : subs) {
    size_t n = sp.pts.size();
    if (n < 2) { continue; }
    for (size_t i = 0; i < n; ++i) {
      Vec2 a = sp.pts[i];
      Vec2 b = sp.pts[(i + 1) % n];
      if (a.y <= p.y) {
        if (b.y > p.y && (b.x - a.x) * (p.y - a.y) - (p.x - a.x) * (b.y - a.y) > 0.0f) { ++winding; }
      } else {
        if (b.y <= p.y && (b.x - a.x) * (p.y - a.y) - (p.x - a.x) * (b.y - a.y) < 0.0f) { --winding; }
      }
    }
  }
  return winding != 0;
}

}


inline SvgBitmap svg_rasterize(const char* path, float view_box, int size_px, float stroke_px) {
  SvgBitmap out;
  if (!path || size_px <= 0) { return out; }

  int pad = (stroke_px > 0.0f) ? std::max(2, int(std::ceilf(stroke_px * 0.5f + 1.0f))) : 2;
  int clamped_size = std::max(4, size_px);
  out.w = clamped_size + pad * 2;
  out.h = clamped_size + pad * 2;
  out.pad = pad;
  out.pixels.assign(size_t(out.w) * size_t(out.h), 0);

  float scale = float(clamped_size) / std::max(1.0f, view_box);
  std::vector<svg_detail::Subpath> subs = svg_detail::parse_path(path, scale, float(pad));

  if (stroke_px > 0.0f) {
    float half_w = stroke_px * 0.5f;
    for (int y = 0; y < out.h; ++y) {
      for (int x = 0; x < out.w; ++x) {
        svg_detail::Vec2 pt{x + 0.5f, y + 0.5f};
        float min_d = 1e9f;
        for (const auto& sp : subs) {
          size_t n = sp.pts.size();
          if (n == 0) { continue; }
          for (size_t i = 0; i + 1 < n; ++i) {
            min_d = std::min(min_d, svg_detail::dist_point_seg(pt, sp.pts[i], sp.pts[i + 1]));
          }
          if (sp.closed && n > 1) {
            min_d = std::min(min_d, svg_detail::dist_point_seg(pt, sp.pts[n - 1], sp.pts[0]));
          }
        }
        float cov = std::clamp(0.5f + half_w - min_d, 0.0f, 1.0f);
        uint8_t a = static_cast<uint8_t>(std::roundf(cov * 255.0f));
        out.pixels[size_t(y) * size_t(out.w) + size_t(x)] = svg_detail::pack_rgba(255, 255, 255, a);
      }
    }
    return out;
  }

  static constexpr float OFF[4] = {0.125f, 0.375f, 0.625f, 0.875f};
  for (int y = 0; y < out.h; ++y) {
    for (int x = 0; x < out.w; ++x) {
      int hits = 0;
      for (int sy = 0; sy < 4; ++sy) {
        for (int sx = 0; sx < 4; ++sx) {
          if (svg_detail::point_in_subpaths({x + OFF[sx], y + OFF[sy]}, subs)) { ++hits; }
        }
      }
      uint8_t a = static_cast<uint8_t>((hits * 255 + 8) / 16);
      out.pixels[size_t(y) * size_t(out.w) + size_t(x)] = svg_detail::pack_rgba(255, 255, 255, a);
    }
  }

  return out;
}