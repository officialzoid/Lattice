#include "lattice/lattice.h"

#define NANOSVG_IMPLEMENTATION
#include "svg.h"

#include <d3d11_4.h>
#include <d3dcompiler.h>
#include <dwrite_3.h>
#include <dxgi1_3.h>
#include <cstring>
#include <string_view>
#include <unordered_map>
#include <vector>

namespace {

constexpr int ATLAS_SIZE = 2048;

const char* SHADER_SRC = R"(
struct Instance {
  float4 rect;
  float4 clip;
  float4 color;
  float u;
  float v;
  float radius;
  uint type;
};

cbuffer ScreenCB : register(b0) {
  float2 screen_size;
  uint is_bgr;
  float pad;
};

StructuredBuffer<Instance> instances : register(t0);
Texture2D<float4> atlas : register(t1);

struct PSIn {
  float4 sv_pos : SV_Position;
  nointerpolation float4 rect : TEXCOORD0;
  nointerpolation float4 clip : TEXCOORD1;
  nointerpolation float4 color : COLOR0;
  nointerpolation float3 srgb : COLOR1;
  nointerpolation float2 uv : TEXCOORD2;
  nointerpolation float radius : TEXCOORD3;
  nointerpolation uint type : TEXCOORD4;
};

struct PSOut {
  float4 color : SV_Target0;
  float4 blend : SV_Target1;
};

float3 srgb_to_linear(float3 c) {
  return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
}

PSIn vs_main(uint vid : SV_VertexID, uint iid : SV_InstanceID) {
  Instance inst = instances[iid];
  float2 corner = float2(vid & 1, vid >> 1);
  float pad = (inst.type == 1 || (inst.type == 0 && inst.radius > 0.001)) ? 2.0 : 0.0;

  float2 min_p = max(inst.rect.xy - pad, inst.clip.xy);
  float2 max_p = min(inst.rect.xy + inst.rect.zw + pad, inst.clip.zw);
  float2 pos = lerp(min_p, max_p, corner);
  if (max_p.x <= min_p.x || max_p.y <= min_p.y) {
    pos = float2(-10.0, -10.0);
  }

  PSIn o;
  o.sv_pos = float4(
    (pos.x / screen_size.x) * 2.0 - 1.0,
    1.0 - (pos.y / screen_size.y) * 2.0,
    0.0,
    1.0
  );
  o.rect = inst.rect;
  o.clip = inst.clip;
  o.color = float4(srgb_to_linear(inst.color.rgb), inst.color.a);
  o.srgb = inst.color.rgb;
  o.uv = float2(inst.u, inst.v);
  o.radius = inst.radius;
  o.type = inst.type;
  return o;
}

PSOut ps_main(PSIn input) {
  float2 p = input.sv_pos.xy;
  PSOut o;

  if (input.type == 2) {
    int2 tc = int2(input.uv + (p - input.rect.xy));
    float3 cov = atlas.Load(int3(tc, 0)).rgb;
    if (is_bgr != 0u) { cov = cov.bgr; }
    float brightness = dot(input.srgb, float3(0.30, 0.59, 0.11));
    float k = 0.5 + 0.5 * saturate(4.0 * (0.75 - brightness));
    cov = cov * (k + 1.0) / (cov * k + 1.0);
    float3 cov_dark = 1.0 - pow(max(1.0 - cov, 0.0), 1.6);
    float3 cov_light = pow(max(cov, 0.0), 1.6);
    cov = lerp(cov_dark, cov_light, brightness) * input.color.a;
    float cov_a = (cov.r + cov.g + cov.b) * (1.0 / 3.0);
    o.color = float4(input.color.rgb * cov, cov_a);
    o.blend = float4(cov, cov_a);
    return o;
  }

  if (input.type == 4) {
    int2 tc = int2(input.uv + (p - input.rect.xy));
    float4 texel = atlas.Load(int3(tc, 0));
    float a = texel.a * input.color.a;
    o.color = float4(srgb_to_linear(texel.rgb) * a, a);
    o.blend = float4(a, a, a, a);
    return o;
  }

  if (input.type == 3) {
    int2 tc = int2(input.uv + (p - input.rect.xy));
    float cov = atlas.Load(int3(tc, 0)).a * input.color.a;
    o.color = float4(input.color.rgb * cov, cov);
    o.blend = float4(cov, cov, cov, cov);
    return o;
  }

  if (input.type == 0 && input.radius <= 0.001) {
    float alpha = input.color.a;
    o.color = float4(input.color.rgb * alpha, alpha);
    o.blend = float4(alpha, alpha, alpha, alpha);
    return o;
  }

  float2 half_size = input.rect.zw * 0.5;
  float2 center = input.rect.xy + half_size;
  float dist;
  float2 grad;

  if (input.type == 1) {
    float2 d = p - center;
    float len = length(d);
    dist = len - input.radius;
    grad = (len > 1e-4) ? (d / len) : float2(1.0, 0.0);
  } else {
    float r = min(input.radius, min(half_size.x, half_size.y));
    float2 q = abs(p - center) - (half_size - r);
    float2 mq = max(q, 0.0);
    float mlen = length(mq);
    dist = mlen + min(max(q.x, q.y), 0.0) - r;
    grad = (mlen > 1e-4) ? (mq / mlen) : ((q.x > q.y) ? float2(1.0, 0.0) : float2(0.0, 1.0));
  }

  float aa = max(abs(grad.x) + abs(grad.y), 1.0) * 1.5;
  float t = saturate(0.5 - dist / aa);
  float alpha = t * t * (3.0 - 2.0 * t) * input.color.a;
  o.color = float4(input.color.rgb * alpha, alpha);
  o.blend = float4(alpha, alpha, alpha, alpha);
  return o;
}
)";

const char* TEX_SHADER_SRC = R"(
cbuffer TexCB : register(b0) {
  float4 rect;
  float4 params;
};

Texture2D<float4> tex : register(t0);
SamplerState smp : register(s0);

struct VSOut {
  float4 pos : SV_Position;
  float2 uv : TEXCOORD0;
  float2 px : TEXCOORD1;
};

float3 srgb_to_linear(float3 c) {
  return (c <= 0.04045) ? (c / 12.92) : pow(max((c + 0.055) / 1.055, 0.0), 2.4);
}

VSOut vs_tex(uint vid : SV_VertexID) {
  float2 c = float2(float(vid & 1u), float(vid >> 1));
  float2 p = rect.xy + c * rect.zw;
  VSOut o;
  o.pos = float4(p.x / params.x * 2.0 - 1.0, 1.0 - p.y / params.y * 2.0, 0.0, 1.0);
  o.uv = c;
  o.px = p;
  return o;
}

float4 ps_tex(VSOut i) : SV_Target {
  float2 half_s = rect.zw * 0.5;
  float2 center = rect.xy + half_s;
  float r = min(params.z, min(half_s.x, half_s.y));
  float dist;
  float aa = 1.0;
  if (r <= 0.001) {
    float2 d = abs(i.px - center) - half_s;
    dist = max(d.x, d.y);
  } else {
    float2 q = abs(i.px - center) - (half_s - r);
    float2 mq = max(q, 0.0);
    float mlen = length(mq);
    dist = mlen + min(max(q.x, q.y), 0.0) - r;
    float2 grad = (mlen > 1e-4) ? (mq / mlen) : ((q.x > q.y) ? float2(1.0, 0.0) : float2(0.0, 1.0));
    aa = max(abs(grad.x) + abs(grad.y), 1.0) * 1.5;
  }
  float t = saturate(0.5 - dist / aa);
  float a = t * t * (3.0 - 2.0 * t) * params.w;
  if (a <= 0.0) { discard; }
  float3 rgb = srgb_to_linear(tex.Sample(smp, i.uv).rgb);
  return float4(rgb * a, a);
}
)";

template <typename T>
class ComPtr {
public:
  ComPtr() = default;
  ComPtr(std::nullptr_t) {}
  ~ComPtr() { reset(); }

  ComPtr(const ComPtr& o) : ptr(o.ptr) {
    if (ptr) { ptr->AddRef(); }
  }

  ComPtr(ComPtr&& o) noexcept : ptr(o.ptr) { o.ptr = nullptr; }

  ComPtr& operator=(const ComPtr& o) {
    if (this != &o) {
      reset();
      ptr = o.ptr;
      if (ptr) { ptr->AddRef(); }
    }
    return *this;
  }

  ComPtr& operator=(ComPtr&& o) noexcept {
    if (this != &o) {
      reset();
      ptr = o.ptr;
      o.ptr = nullptr;
    }
    return *this;
  }

  T* get() const { return ptr; }
  T* operator->() const { return ptr; }
  T** addr() { reset(); return &ptr; }
  explicit operator bool() const { return ptr != nullptr; }

  void reset() {
    if (ptr) {
      ptr->Release();
      ptr = nullptr;
    }
  }

private:
  T* ptr = nullptr;
};

struct alignas(16) Instance {
  float rect[4];
  float clip[4];
  float color[4];
  float u;
  float v;
  float radius;
  uint32_t type;
};

struct CachedGlyph {
  float x;
  float y;
  float w;
  float h;
  float u;
  float v;
  bool valid;
};

struct CachedSvg {
  int size;
  float w;
  float h;
  float u;
  float v;
  float pad;
  bool valid;
};

struct LayoutGlyph {
  ComPtr<IDWriteFontFace> font_face;
  uint16_t glyph_index;
  float x_dip;
  float y_dip;
  float em_size_dip;
};

struct CachedTextLayout {
  std::vector<LayoutGlyph> glyphs;
  float width_dip = 0.0f;
  float height_dip = 0.0f;
  uint64_t last_used_frame = 0;
};

struct GlyphKey {
  uintptr_t face_ptr;
  uint32_t glyph_index;
  uint32_t size_q;
  uint8_t phase;

  bool operator==(const GlyphKey& o) const {
    return face_ptr == o.face_ptr && glyph_index == o.glyph_index &&
           size_q == o.size_q && phase == o.phase;
  }
};

struct GlyphKeyHash {
  size_t operator()(const GlyphKey& k) const {
    uint64_t h = k.face_ptr * 0x9e3779b97f4a7c15ULL;
    h ^= (uint64_t(k.glyph_index) << 32) | (uint64_t(k.size_q) << 4) | k.phase;
    h ^= h >> 33;
    h *= 0xff51afd7ed558ccdULL;
    return size_t(h ^ (h >> 33));
  }
};

struct LayoutKey {
  std::wstring text;
  uint32_t size_q;
  uint32_t max_w_q;
  uint32_t max_h_q;
  uint16_t weight;
  uint8_t align;
  uint8_t font;

  bool operator==(const LayoutKey& o) const {
    return size_q == o.size_q && max_w_q == o.max_w_q && max_h_q == o.max_h_q &&
           weight == o.weight && align == o.align && font == o.font && text == o.text;
  }
};

struct LayoutKeyHash {
  size_t operator()(const LayoutKey& k) const {
    size_t h = std::hash<std::wstring>{}(k.text);
    h ^= k.size_q * 2654435761U + k.max_w_q * 1597334677U + k.max_h_q * 2246822519U +
         (uint32_t(k.weight) << 4) + (uint32_t(k.align) << 2) + k.font;
    return h;
  }
};

struct StringHash {
  using is_transparent = void;
  size_t operator()(std::string_view s) const { return std::hash<std::string_view>{}(s); }
};

uint32_t pack_rgba(uint8_t r, uint8_t g, uint8_t b, uint8_t a) {
  return uint32_t(r) | (uint32_t(g) << 8) | (uint32_t(b) << 16) | (uint32_t(a) << 24);
}

class MemFontFileStream : public IDWriteFontFileStream {
public:
  MemFontFileStream(const uint8_t* buf, UINT64 len) : data(buf), size(len) {}
  virtual ~MemFontFileStream() = default;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) { return E_POINTER; }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileStream)) {
      *ppv = static_cast<IDWriteFontFileStream*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref); }

  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&ref);
    if (r == 0) { delete this; }
    return r;
  }

  HRESULT STDMETHODCALLTYPE ReadFileFragment(const void** fragment_start, UINT64 offset,
                                             UINT64 fragment_size, void** fragment_context) override {
    if (offset + fragment_size > size) { return E_FAIL; }
    *fragment_start = data + offset;
    *fragment_context = nullptr;
    return S_OK;
  }

  void STDMETHODCALLTYPE ReleaseFileFragment(void*) override {}

  HRESULT STDMETHODCALLTYPE GetFileSize(UINT64* out_size) override {
    *out_size = size;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetLastWriteTime(UINT64* last_write) override {
    *last_write = 0;
    return S_OK;
  }

private:
  LONG ref = 1;
  const uint8_t* data;
  UINT64 size;
};

class MemFontFileLoader : public IDWriteFontFileLoader {
public:
  MemFontFileLoader(const uint8_t* buf, UINT64 len) : data(buf), size(len) {}
  virtual ~MemFontFileLoader() = default;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) { return E_POINTER; }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileLoader)) {
      *ppv = static_cast<IDWriteFontFileLoader*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref); }

  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&ref);
    if (r == 0) { delete this; }
    return r;
  }

  HRESULT STDMETHODCALLTYPE CreateStreamFromKey(const void*, UINT32, IDWriteFontFileStream** stream) override {
    *stream = new MemFontFileStream(data, size);
    return S_OK;
  }

private:
  LONG ref = 1;
  const uint8_t* data;
  UINT64 size;
};

class MemFontFileEnumerator : public IDWriteFontFileEnumerator {
public:
  MemFontFileEnumerator(IDWriteFactory* fac, IDWriteFontFileLoader* ldr, uint32_t k)
    : factory(fac), loader(ldr), key(k) {
    factory->AddRef();
    loader->AddRef();
  }

  virtual ~MemFontFileEnumerator() {
    loader->Release();
    factory->Release();
  }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) { return E_POINTER; }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontFileEnumerator)) {
      *ppv = static_cast<IDWriteFontFileEnumerator*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref); }

  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&ref);
    if (r == 0) { delete this; }
    return r;
  }

  HRESULT STDMETHODCALLTYPE MoveNext(WINBOOL* has_file) override {
    if (index == 0) {
      ++index;
      *has_file = TRUE;
    } else {
      *has_file = FALSE;
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetCurrentFontFile(IDWriteFontFile** font_file) override {
    return factory->CreateCustomFontFileReference(&key, sizeof(key), loader, font_file);
  }

private:
  LONG ref = 1;
  IDWriteFactory* factory;
  IDWriteFontFileLoader* loader;
  uint32_t key;
  int index = 0;
};

class MemFontCollectionLoader : public IDWriteFontCollectionLoader {
public:
  explicit MemFontCollectionLoader(IDWriteFontFileLoader* ldr) : file_loader(ldr) {
    file_loader->AddRef();
  }

  virtual ~MemFontCollectionLoader() { file_loader->Release(); }

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) { return E_POINTER; }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWriteFontCollectionLoader)) {
      *ppv = static_cast<IDWriteFontCollectionLoader*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return InterlockedIncrement(&ref); }

  ULONG STDMETHODCALLTYPE Release() override {
    ULONG r = InterlockedDecrement(&ref);
    if (r == 0) { delete this; }
    return r;
  }

  HRESULT STDMETHODCALLTYPE CreateEnumeratorFromKey(IDWriteFactory* fac, const void* key_ptr,
                                                  UINT32 key_size,
                                                  IDWriteFontFileEnumerator** enumerator) override {
    uint32_t key = (key_ptr && key_size == sizeof(uint32_t))
      ? *static_cast<const uint32_t*>(key_ptr)
      : 1u;
    *enumerator = new MemFontFileEnumerator(fac, file_loader, key);
    return S_OK;
  }

private:
  LONG ref = 1;
  IDWriteFontFileLoader* file_loader;
};

class TextRenderer : public IDWriteTextRenderer {
public:
  explicit TextRenderer(CachedTextLayout& target) : layout(target) {}
  virtual ~TextRenderer() = default;

  HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** ppv) override {
    if (!ppv) { return E_POINTER; }
    if (riid == __uuidof(IUnknown) || riid == __uuidof(IDWritePixelSnapping) ||
        riid == __uuidof(IDWriteTextRenderer)) {
      *ppv = static_cast<IDWriteTextRenderer*>(this);
      AddRef();
      return S_OK;
    }
    *ppv = nullptr;
    return E_NOINTERFACE;
  }

  ULONG STDMETHODCALLTYPE AddRef() override { return 1; }
  ULONG STDMETHODCALLTYPE Release() override { return 1; }

  HRESULT STDMETHODCALLTYPE IsPixelSnappingDisabled(void*, WINBOOL* disabled) override {
    *disabled = FALSE;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetCurrentTransform(void*, DWRITE_MATRIX* m) override {
    *m = {1.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f};
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE GetPixelsPerDip(void*, FLOAT* ppd) override {
    *ppd = 1.0f;
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DrawGlyphRun(
      void*, FLOAT bx, FLOAT by, DWRITE_MEASURING_MODE,
      const DWRITE_GLYPH_RUN* run, const DWRITE_GLYPH_RUN_DESCRIPTION*, IUnknown*) override {
    if (!run || !run->fontFace) { return S_OK; }

    float cx = bx;
    bool rtl = (run->bidiLevel & 1) != 0;
    for (UINT32 i = 0; i < run->glyphCount; ++i) {
      float adv = run->glyphAdvances ? run->glyphAdvances[i] : 0.0f;
      float off_adv = run->glyphOffsets ? run->glyphOffsets[i].advanceOffset : 0.0f;
      float off_asc = run->glyphOffsets ? run->glyphOffsets[i].ascenderOffset : 0.0f;
      if (rtl) { cx -= adv; }
      float gx = rtl ? (cx - off_adv) : (cx + off_adv);
      float gy = by - off_asc;

      ComPtr<IDWriteFontFace> face_ref;
      *face_ref.addr() = run->fontFace;
      run->fontFace->AddRef();
      layout.glyphs.push_back({std::move(face_ref), run->glyphIndices[i], gx, gy, run->fontEmSize});

      if (!rtl) { cx += adv; }
    }
    return S_OK;
  }

  HRESULT STDMETHODCALLTYPE DrawUnderline(void*, FLOAT, FLOAT, const DWRITE_UNDERLINE*, IUnknown*) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE DrawStrikethrough(void*, FLOAT, FLOAT, const DWRITE_STRIKETHROUGH*, IUnknown*) override { return S_OK; }
  HRESULT STDMETHODCALLTYPE DrawInlineObject(void*, FLOAT, FLOAT, IDWriteInlineObject*, WINBOOL, WINBOOL, IUnknown*) override { return S_OK; }

private:
  CachedTextLayout& layout;
};


float srgb_to_linear_f(float c) {
  return (c <= 0.04045f) ? (c / 12.92f) : std::pow((c + 0.055f) / 1.055f, 2.4f);
}


std::wstring pick_font(IDWriteFontCollection* fonts, const wchar_t* primary, const wchar_t* fallback) {
  if (fonts) {
    UINT32 idx = 0;
    WINBOOL exists = FALSE;
    if (SUCCEEDED(fonts->FindFamilyName(primary, &idx, &exists)) && exists) { return primary; }
  }
  return fallback;
}

}

struct LatContext::Impl {
  bool initialized = false;
  HWND hwnd = nullptr;
  uint32_t w_px = 1;
  uint32_t h_px = 1;
  float dpi = 1.0f;
  std::string error;

  ComPtr<ID3D11Device> device;
  ComPtr<ID3D11DeviceContext> ctx;
  ComPtr<ID3D11DeviceContext1> ctx1;
  ComPtr<IDXGISwapChain1> swap_chain;
  UINT swap_chain_flags = 0;
  HANDLE frame_waitable = nullptr;
  bool frame_started = false;
  ComPtr<ID3D11RenderTargetView> rtv;

  ComPtr<ID3D11VertexShader> vs;
  ComPtr<ID3D11PixelShader> ps;
  ComPtr<ID3D11BlendState> blend_state;
  ComPtr<ID3D11RasterizerState> rast_state;
  ComPtr<ID3D11Buffer> cb_screen;
  ComPtr<ID3D11Buffer> instance_buf;
  ComPtr<ID3D11ShaderResourceView> instance_srv;
  size_t instance_cap = 0;

  ComPtr<ID3D11VertexShader> tex_vs;
  ComPtr<ID3D11PixelShader> tex_ps;
  ComPtr<ID3D11Buffer> tex_cb;
  ComPtr<ID3D11BlendState> tex_blend;
  ComPtr<ID3D11RasterizerState> tex_rast;
  ComPtr<ID3D11SamplerState> tex_samp;
  bool tex_init = false;

  ComPtr<ID3D11Texture2D> atlas_tex;
  ComPtr<ID3D11ShaderResourceView> atlas_srv;
  int atlas_x = 1;
  int atlas_y = 1;
  int atlas_row_h = 0;
  uint64_t atlas_reset_frame = 0;

  ComPtr<IDWriteFactory> dwrite;
  ComPtr<IDWriteFactory2> dwrite2;
  ComPtr<IDWriteRenderingParams> rendering_params;
  bool is_bgr = false;
  bool cb_dirty = true;
  ComPtr<IDWriteFontFileLoader> mem_file_loader;
  ComPtr<IDWriteFontCollectionLoader> mem_col_loader;
  ComPtr<IDWriteFontCollection> custom_collection;
  std::vector<uint8_t> custom_font_data;
  uint32_t custom_font_gen = 0;
  std::wstring ui_font_family;
  std::wstring mono_font_family;
  std::wstring serif_font_family;
  std::wstring icon_font_family;

  std::vector<Instance> instances;
  struct ClipRect { float x0, y0, x1, y1; };
  std::vector<ClipRect> clip_stack;

  std::unordered_map<GlyphKey, CachedGlyph, GlyphKeyHash> glyph_cache;
  std::vector<ComPtr<IDWriteFontFace>> atlas_faces;
  std::unordered_map<std::string, std::vector<CachedSvg>, StringHash, std::equal_to<>> svg_cache;
  std::unordered_map<LayoutKey, CachedTextLayout, LayoutKeyHash> layout_cache;
  uint64_t frame_index = 0;

  bool create_render_target();
  bool create_pipeline();
  bool create_tex_pipeline();
  bool create_atlas();
  bool apply_custom_font();
  void unregister_custom_font();
  void ensure_instance_capacity(size_t needed);
  void flush_instances();
  bool alloc_atlas_rect(int w, int h, int& out_x, int& out_y);
  void upload_atlas(const D3D11_BOX& box, const void* data, UINT row_pitch);
  void reset_atlas();
  const CachedGlyph& get_or_rasterize_glyph(IDWriteFontFace* face, uint16_t glyph_index,
                                            float em_size_px, int phase_x);
  CachedSvg get_or_rasterize_svg(const char* svg, int size_px);
  void push_svg(const char* svg, float x, float y, float size_dip, LatColor color, uint32_t type);
  const CachedTextLayout& get_or_build_layout(const std::wstring& text, float max_w, float max_h,
                                            float size_dip, LatWeight weight,
                                            LatAlign align, LatFont font);
  void active_clip(float& x0, float& y0, float& x1, float& y1) const;
};


bool LatContext::Impl::create_render_target() {
  rtv.reset();
  ComPtr<ID3D11Texture2D> back_buf;
  if (FAILED(swap_chain->GetBuffer(0, __uuidof(ID3D11Texture2D),
                                   reinterpret_cast<void**>(back_buf.addr())))) {
    error = "Failed to acquire swap chain back buffer";
    return false;
  }

  D3D11_RENDER_TARGET_VIEW_DESC rtv_desc = {};
  rtv_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM_SRGB;
  rtv_desc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
  if (FAILED(device->CreateRenderTargetView(back_buf.get(), &rtv_desc, rtv.addr()))) {
    error = "Failed to create sRGB render target view";
    return false;
  }
  return true;
}


bool LatContext::Impl::create_pipeline() {
  ComPtr<ID3DBlob> vs_blob;
  ComPtr<ID3DBlob> ps_blob;
  ComPtr<ID3DBlob> err_blob;
  UINT cflags = D3DCOMPILE_OPTIMIZATION_LEVEL3;

  HRESULT hr = D3DCompile(SHADER_SRC, std::strlen(SHADER_SRC), nullptr, nullptr, nullptr,
                          "vs_main", "vs_5_0", cflags, 0, vs_blob.addr(), err_blob.addr());
  if (FAILED(hr)) {
    error = err_blob
      ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()), err_blob->GetBufferSize())
      : "Vertex shader compilation failed";
    return false;
  }

  err_blob.reset();
  hr = D3DCompile(SHADER_SRC, std::strlen(SHADER_SRC), nullptr, nullptr, nullptr,
                  "ps_main", "ps_5_0", cflags, 0, ps_blob.addr(), err_blob.addr());
  if (FAILED(hr)) {
    error = err_blob
      ? std::string(static_cast<const char*>(err_blob->GetBufferPointer()), err_blob->GetBufferSize())
      : "Pixel shader compilation failed";
    return false;
  }

  if (FAILED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(),
                                        nullptr, vs.addr()))) {
    error = "Failed to create vertex shader";
    return false;
  }
  if (FAILED(device->CreatePixelShader(ps_blob->GetBufferPointer(), ps_blob->GetBufferSize(),
                                       nullptr, ps.addr()))) {
    error = "Failed to create pixel shader";
    return false;
  }

  D3D11_BLEND_DESC bd = {};
  bd.RenderTarget[0].BlendEnable = TRUE;
  bd.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC1_COLOR;
  bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC1_ALPHA;
  bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  if (FAILED(device->CreateBlendState(&bd, blend_state.addr()))) {
    error = "Failed to create blend state";
    return false;
  }

  D3D11_RASTERIZER_DESC rd = {};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.DepthClipEnable = TRUE;
  if (FAILED(device->CreateRasterizerState(&rd, rast_state.addr()))) {
    error = "Failed to create rasterizer state";
    return false;
  }

  D3D11_BUFFER_DESC cbd = {};
  cbd.ByteWidth = 16;
  cbd.Usage = D3D11_USAGE_DYNAMIC;
  cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  cbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(device->CreateBuffer(&cbd, nullptr, cb_screen.addr()))) {
    error = "Failed to create screen constant buffer";
    return false;
  }
  return true;
}


bool LatContext::Impl::create_tex_pipeline() {
  if (tex_init) { return true; }

  ComPtr<ID3DBlob> vb;
  ComPtr<ID3DBlob> pb;
  ComPtr<ID3DBlob> err;
  UINT cflags = D3DCOMPILE_OPTIMIZATION_LEVEL3;

  if (FAILED(D3DCompile(TEX_SHADER_SRC, std::strlen(TEX_SHADER_SRC), nullptr, nullptr, nullptr,
                        "vs_tex", "vs_5_0", cflags, 0, vb.addr(), err.addr()))) {
    return false;
  }
  if (FAILED(D3DCompile(TEX_SHADER_SRC, std::strlen(TEX_SHADER_SRC), nullptr, nullptr, nullptr,
                        "ps_tex", "ps_5_0", cflags, 0, pb.addr(), err.addr()))) {
    return false;
  }
  if (FAILED(device->CreateVertexShader(vb->GetBufferPointer(), vb->GetBufferSize(),
                                        nullptr, tex_vs.addr()))) {
    return false;
  }
  if (FAILED(device->CreatePixelShader(pb->GetBufferPointer(), pb->GetBufferSize(),
                                       nullptr, tex_ps.addr()))) {
    return false;
  }

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = 32;
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  if (FAILED(device->CreateBuffer(&bd, nullptr, tex_cb.addr()))) { return false; }

  D3D11_BLEND_DESC bl = {};
  bl.RenderTarget[0].BlendEnable = TRUE;
  bl.RenderTarget[0].SrcBlend = D3D11_BLEND_ONE;
  bl.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
  bl.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
  bl.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_ONE;
  bl.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
  bl.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
  bl.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
  if (FAILED(device->CreateBlendState(&bl, tex_blend.addr()))) { return false; }

  D3D11_RASTERIZER_DESC rd = {};
  rd.FillMode = D3D11_FILL_SOLID;
  rd.CullMode = D3D11_CULL_NONE;
  rd.DepthClipEnable = TRUE;
  rd.ScissorEnable = TRUE;
  if (FAILED(device->CreateRasterizerState(&rd, tex_rast.addr()))) { return false; }

  D3D11_SAMPLER_DESC sd = {};
  sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
  sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
  sd.MaxLOD = D3D11_FLOAT32_MAX;
  sd.ComparisonFunc = D3D11_COMPARISON_NEVER;
  if (FAILED(device->CreateSamplerState(&sd, tex_samp.addr()))) { return false; }

  tex_init = true;
  return true;
}


bool LatContext::Impl::create_atlas() {
  D3D11_TEXTURE2D_DESC td = {};
  td.Width = ATLAS_SIZE;
  td.Height = ATLAS_SIZE;
  td.MipLevels = 1;
  td.ArraySize = 1;
  td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
  td.SampleDesc = {1, 0};
  td.Usage = D3D11_USAGE_DEFAULT;
  td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  if (FAILED(device->CreateTexture2D(&td, nullptr, atlas_tex.addr()))) {
    error = "Failed to create atlas texture";
    return false;
  }
  if (FAILED(device->CreateShaderResourceView(atlas_tex.get(), nullptr, atlas_srv.addr()))) {
    error = "Failed to create atlas shader resource view";
    return false;
  }
  return true;
}


void LatContext::Impl::unregister_custom_font() {
  custom_collection.reset();
  if (dwrite) {
    if (mem_col_loader) { dwrite->UnregisterFontCollectionLoader(mem_col_loader.get()); }
    if (mem_file_loader) { dwrite->UnregisterFontFileLoader(mem_file_loader.get()); }
  }
  mem_col_loader.reset();
  mem_file_loader.reset();
}


bool LatContext::Impl::apply_custom_font() {
  if (!dwrite || custom_font_data.empty()) { return false; }

  layout_cache.clear();
  reset_atlas();
  unregister_custom_font();

  *mem_file_loader.addr() = new MemFontFileLoader(custom_font_data.data(), custom_font_data.size());
  *mem_col_loader.addr() = new MemFontCollectionLoader(mem_file_loader.get());
  if (FAILED(dwrite->RegisterFontFileLoader(mem_file_loader.get()))) {
    unregister_custom_font();
    return false;
  }
  if (FAILED(dwrite->RegisterFontCollectionLoader(mem_col_loader.get()))) {
    unregister_custom_font();
    return false;
  }

  ++custom_font_gen;
  if (FAILED(dwrite->CreateCustomFontCollection(mem_col_loader.get(), &custom_font_gen,
                                                sizeof(custom_font_gen), custom_collection.addr()))) {
    unregister_custom_font();
    return false;
  }
  if (!custom_collection || custom_collection->GetFontFamilyCount() == 0) {
    unregister_custom_font();
    return false;
  }

  ComPtr<IDWriteFontFamily> fam;
  if (FAILED(custom_collection->GetFontFamily(0, fam.addr()))) { return false; }

  ComPtr<IDWriteLocalizedStrings> names;
  if (FAILED(fam->GetFamilyNames(names.addr())) || names->GetCount() == 0) { return false; }

  UINT32 len = 0;
  if (FAILED(names->GetStringLength(0, &len))) { return false; }

  std::wstring buf(len + 1, L'\0');
  if (FAILED(names->GetString(0, buf.data(), len + 1))) { return false; }

  buf.resize(len);
  ui_font_family = buf;
  return true;
}


void LatContext::Impl::ensure_instance_capacity(size_t needed) {
  if (needed <= instance_cap) { return; }

  size_t new_cap = std::max<size_t>(4096, instance_cap);
  while (new_cap < needed) { new_cap *= 2; }
  instance_srv.reset();
  instance_buf.reset();

  D3D11_BUFFER_DESC bd = {};
  bd.ByteWidth = UINT(new_cap * sizeof(Instance));
  bd.Usage = D3D11_USAGE_DYNAMIC;
  bd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
  bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
  bd.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
  bd.StructureByteStride = sizeof(Instance);
  device->CreateBuffer(&bd, nullptr, instance_buf.addr());

  D3D11_SHADER_RESOURCE_VIEW_DESC srv_desc = {};
  srv_desc.Format = DXGI_FORMAT_UNKNOWN;
  srv_desc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
  srv_desc.Buffer.FirstElement = 0;
  srv_desc.Buffer.NumElements = UINT(new_cap);
  device->CreateShaderResourceView(instance_buf.get(), &srv_desc, instance_srv.addr());
  instance_cap = new_cap;
}


void LatContext::Impl::flush_instances() {
  if (!initialized || !rtv || instances.empty()) { return; }

  ensure_instance_capacity(instances.size());
  if (!instance_buf || !instance_srv) { return; }

  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (cb_dirty) {
    if (SUCCEEDED(ctx->Map(cb_screen.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
      struct ScreenCB {
        float w;
        float h;
        uint32_t bgr;
        float pad;
      };
      ScreenCB dims = {float(w_px), float(h_px), is_bgr ? 1u : 0u, 0.0f};
      std::memcpy(mapped.pData, &dims, sizeof(dims));
      ctx->Unmap(cb_screen.get(), 0);
      cb_dirty = false;
    }
  }

  if (SUCCEEDED(ctx->Map(instance_buf.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    std::memcpy(mapped.pData, instances.data(), instances.size() * sizeof(Instance));
    ctx->Unmap(instance_buf.get(), 0);
  }

  D3D11_VIEWPORT vp = {0.0f, 0.0f, float(w_px), float(h_px), 0.0f, 1.0f};
  ctx->RSSetViewports(1, &vp);
  ctx->RSSetState(rast_state.get());

  float blend_factor[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  ctx->OMSetBlendState(blend_state.get(), blend_factor, 0xFFFFFFFF);
  ID3D11RenderTargetView* rtvs[] = {rtv.get()};
  ctx->OMSetRenderTargets(1, rtvs, nullptr);

  ctx->IASetInputLayout(nullptr);
  ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

  ID3D11Buffer* cbs[] = {cb_screen.get()};
  ctx->VSSetConstantBuffers(0, 1, cbs);
  ctx->VSSetShader(vs.get(), nullptr, 0);
  ID3D11ShaderResourceView* vs_srvs[] = {instance_srv.get()};
  ctx->VSSetShaderResources(0, 1, vs_srvs);

  ctx->PSSetConstantBuffers(0, 1, cbs);
  ctx->PSSetShader(ps.get(), nullptr, 0);
  ID3D11ShaderResourceView* ps_srvs[] = {atlas_srv.get()};
  ctx->PSSetShaderResources(1, 1, ps_srvs);

  ctx->DrawInstanced(4, UINT(instances.size()), 0, 0);
  instances.clear();
}


void LatContext::Impl::upload_atlas(const D3D11_BOX& box, const void* data, UINT row_pitch) {
  if (ctx1 && frame_index > atlas_reset_frame + 2) {
    ctx1->UpdateSubresource1(atlas_tex.get(), 0, &box, data, row_pitch, 0,
                             D3D11_COPY_NO_OVERWRITE);
  } else {
    ctx->UpdateSubresource(atlas_tex.get(), 0, &box, data, row_pitch, 0);
  }
}


void LatContext::Impl::reset_atlas() {
  flush_instances();
  glyph_cache.clear();
  svg_cache.clear();
  atlas_faces.clear();
  atlas_x = 1;
  atlas_y = 1;
  atlas_row_h = 0;
  atlas_reset_frame = frame_index;
}


bool LatContext::Impl::alloc_atlas_rect(int w, int h, int& out_x, int& out_y) {
  if (w > ATLAS_SIZE - 2 || h > ATLAS_SIZE - 2) { return false; }

  if (atlas_x + w + 1 > ATLAS_SIZE) {
    atlas_x = 1;
    atlas_y += atlas_row_h + 1;
    atlas_row_h = 0;
  }
  if (atlas_y + h + 1 > ATLAS_SIZE) { reset_atlas(); }

  out_x = atlas_x;
  out_y = atlas_y;
  atlas_x += w + 1;
  atlas_row_h = std::max(atlas_row_h, h);
  return true;
}


const CachedGlyph& LatContext::Impl::get_or_rasterize_glyph(IDWriteFontFace* face, uint16_t glyph_index,
                                                            float em_size_px, int phase_x) {
  uint32_t size_q = uint32_t(std::roundf(em_size_px * 4.0f));
  GlyphKey key{reinterpret_cast<uintptr_t>(face), glyph_index, size_q, uint8_t(phase_x & 3)};
  auto it = glyph_cache.find(key);
  if (it != glyph_cache.end()) { return it->second; }

  CachedGlyph cg = {};
  float adv = 0.0f;
  DWRITE_GLYPH_OFFSET off = {0.0f, 0.0f};
  DWRITE_GLYPH_RUN run = {};
  run.fontFace = face;
  run.fontEmSize = size_q * 0.25f;
  run.glyphCount = 1;
  run.glyphIndices = &glyph_index;
  run.glyphAdvances = &adv;
  run.glyphOffsets = &off;

  DWRITE_RENDERING_MODE rmode = DWRITE_RENDERING_MODE_CLEARTYPE_NATURAL_SYMMETRIC;
  DWRITE_GRID_FIT_MODE gmode = DWRITE_GRID_FIT_MODE_DEFAULT;
  ComPtr<IDWriteGlyphRunAnalysis> analysis;
  HRESULT hr = E_FAIL;

  if (dwrite2) {
    ComPtr<IDWriteFontFace2> face2;
    if (rendering_params &&
        SUCCEEDED(face->QueryInterface(__uuidof(IDWriteFontFace2),
                                       reinterpret_cast<void**>(face2.addr())))) {
      DWRITE_RENDERING_MODE rec = rmode;
      DWRITE_GRID_FIT_MODE crec = gmode;
      if (SUCCEEDED(face2->GetRecommendedRenderingMode(
              run.fontEmSize, 96.0f, 96.0f, nullptr, FALSE,
              DWRITE_OUTLINE_THRESHOLD_ANTIALIASED,
              DWRITE_MEASURING_MODE_NATURAL,
              rendering_params.get(), &rec, &crec)) &&
          rec != DWRITE_RENDERING_MODE_DEFAULT &&
          rec != DWRITE_RENDERING_MODE_OUTLINE &&
          rec != DWRITE_RENDERING_MODE_ALIASED) {
        rmode = rec;
        gmode = crec;
      }
    }
    DWRITE_TEXT_ANTIALIAS_MODE aa_mode =
      (rendering_params && rendering_params->GetClearTypeLevel() == 0.0f)
        ? DWRITE_TEXT_ANTIALIAS_MODE_GRAYSCALE
        : DWRITE_TEXT_ANTIALIAS_MODE_CLEARTYPE;
    hr = dwrite2->CreateGlyphRunAnalysis(
      &run, nullptr, rmode, DWRITE_MEASURING_MODE_NATURAL, gmode,
      aa_mode, (phase_x & 3) * 0.25f, 0.0f, analysis.addr());
  } else {
    if (rendering_params) {
      DWRITE_RENDERING_MODE rec = rmode;
      if (SUCCEEDED(face->GetRecommendedRenderingMode(
              run.fontEmSize, 1.0f, DWRITE_MEASURING_MODE_NATURAL,
              rendering_params.get(), &rec)) &&
          rec != DWRITE_RENDERING_MODE_DEFAULT &&
          rec != DWRITE_RENDERING_MODE_OUTLINE &&
          rec != DWRITE_RENDERING_MODE_ALIASED) {
        rmode = rec;
      }
    }
    hr = dwrite->CreateGlyphRunAnalysis(
      &run, 1.0f, nullptr, rmode, DWRITE_MEASURING_MODE_NATURAL,
      (phase_x & 3) * 0.25f, 0.0f, analysis.addr());
  }

  if (SUCCEEDED(hr)) {
    RECT rc = {};
    DWRITE_TEXTURE_TYPE tex_type = DWRITE_TEXTURE_CLEARTYPE_3x1;
    hr = analysis->GetAlphaTextureBounds(tex_type, &rc);
    if (FAILED(hr) || rc.right <= rc.left || rc.bottom <= rc.top) {
      tex_type = DWRITE_TEXTURE_ALIASED_1x1;
      hr = analysis->GetAlphaTextureBounds(tex_type, &rc);
    }

    if (SUCCEEDED(hr) && rc.right > rc.left && rc.bottom > rc.top) {
      int w = rc.right - rc.left;
      int h = rc.bottom - rc.top;
      int ax = 0;
      int ay = 0;
      if (alloc_atlas_rect(w, h, ax, ay)) {
        size_t stride = size_t(tex_type == DWRITE_TEXTURE_CLEARTYPE_3x1 ? 3 : 1);
        std::vector<uint8_t> raw(size_t(w) * size_t(h) * stride);
        if (SUCCEEDED(analysis->CreateAlphaTexture(tex_type, &rc, raw.data(), UINT32(raw.size())))) {
          std::vector<uint32_t> rgba(size_t(w) * size_t(h));
          if (tex_type == DWRITE_TEXTURE_CLEARTYPE_3x1) {
            for (int i = 0; i < w * h; ++i) {
              uint8_t r = raw[i * 3 + 0];
              uint8_t g = raw[i * 3 + 1];
              uint8_t b = raw[i * 3 + 2];
              uint8_t a = std::max({r, g, b});
              rgba[i] = pack_rgba(r, g, b, a);
            }
          } else {
            for (int i = 0; i < w * h; ++i) {
              uint8_t a = raw[i];
              rgba[i] = pack_rgba(a, a, a, a);
            }
          }

          D3D11_BOX box = {UINT(ax), UINT(ay), 0, UINT(ax + w), UINT(ay + h), 1};
          upload_atlas(box, rgba.data(), UINT(w * 4));

          cg.x = float(rc.left);
          cg.y = float(rc.top);
          cg.w = float(w);
          cg.h = float(h);
          cg.u = float(ax);
          cg.v = float(ay);
          cg.valid = true;
        }
      }
    }
  }

  bool seen = false;
  for (const auto& f : atlas_faces) {
    if (f.get() == face) {
      seen = true;
      break;
    }
  }
  if (!seen) {
    ComPtr<IDWriteFontFace> ref;
    *ref.addr() = face;
    face->AddRef();
    atlas_faces.push_back(std::move(ref));
  }

  auto [ins, _] = glyph_cache.emplace(key, cg);
  return ins->second;
}


CachedSvg LatContext::Impl::get_or_rasterize_svg(const char* svg, int size_px) {
  auto it = svg_cache.find(std::string_view(svg));
  if (it != svg_cache.end()) {
    for (const CachedSvg& entry : it->second) {
      if (entry.size == size_px) { return entry; }
    }
  }

  CachedSvg cs = {};
  cs.size = size_px;
  SvgBitmap bmp = svg_rasterize(svg, size_px <= ATLAS_SIZE ? size_px : 0);
  int ax = 0;
  int ay = 0;

  if (bmp.w > 0 && alloc_atlas_rect(bmp.w, bmp.h, ax, ay)) {
    D3D11_BOX box = {UINT(ax), UINT(ay), 0, UINT(ax + bmp.w), UINT(ay + bmp.h), 1};
    upload_atlas(box, bmp.pixels.data(), UINT(bmp.w * 4));
    cs.w = float(bmp.w);
    cs.h = float(bmp.h);
    cs.u = float(ax);
    cs.v = float(ay);
    cs.pad = float(bmp.pad);
    cs.valid = true;
  }

  svg_cache[svg].push_back(cs);
  return cs;
}


void LatContext::Impl::push_svg(const char* svg, float x, float y, float size_dip,
                                LatColor color, uint32_t type) {
  if (!initialized || !svg || color.a <= 0.0f) { return; }

  CachedSvg cs = get_or_rasterize_svg(svg, int(std::roundf(size_dip * dpi)));
  if (!cs.valid) { return; }

  Instance inst = {};
  inst.rect[0] = std::roundf(x * dpi) - cs.pad;
  inst.rect[1] = std::roundf(y * dpi) - cs.pad;
  inst.rect[2] = cs.w;
  inst.rect[3] = cs.h;
  active_clip(inst.clip[0], inst.clip[1], inst.clip[2], inst.clip[3]);
  inst.color[0] = color.r;
  inst.color[1] = color.g;
  inst.color[2] = color.b;
  inst.color[3] = color.a;
  inst.u = cs.u;
  inst.v = cs.v;
  inst.type = type;
  instances.push_back(inst);
}


const CachedTextLayout& LatContext::Impl::get_or_build_layout(const std::wstring& text, float max_w, float max_h,
                                                              float size_dip, LatWeight weight,
                                                              LatAlign align, LatFont font) {
  uint32_t size_q = uint32_t(std::roundf(size_dip * 16.0f));
  uint32_t max_w_q = uint32_t(std::roundf(max_w * 4.0f));
  uint32_t max_h_q = uint32_t(std::roundf(max_h * 4.0f));
  LayoutKey key{text, size_q, max_w_q, max_h_q, uint16_t(weight), uint8_t(align), uint8_t(font)};

  auto it = layout_cache.find(key);
  if (it != layout_cache.end()) {
    it->second.last_used_frame = frame_index;
    return it->second;
  }

  if (layout_cache.size() > 1024) {
    for (auto iter = layout_cache.begin(); iter != layout_cache.end();) {
      if (frame_index - iter->second.last_used_frame > 120) {
        iter = layout_cache.erase(iter);
      } else {
        ++iter;
      }
    }
    if (layout_cache.size() > 1024) { layout_cache.clear(); }
  }

  CachedTextLayout entry;
  entry.last_used_frame = frame_index;

  const std::wstring* family = &ui_font_family;
  IDWriteFontCollection* col = (font == LatFont::UI && custom_collection) ? custom_collection.get() : nullptr;
  if (font == LatFont::Mono) { family = &mono_font_family; }
  else if (font == LatFont::Serif) { family = &serif_font_family; }
  else if (font == LatFont::Icon) { family = &icon_font_family; }

  ComPtr<IDWriteTextFormat> fmt;
  if (SUCCEEDED(dwrite->CreateTextFormat(
          family->c_str(), col, DWRITE_FONT_WEIGHT(int(weight)),
          DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
          size_dip, L"en-US", fmt.addr()))) {
    DWRITE_TEXT_ALIGNMENT dalign = DWRITE_TEXT_ALIGNMENT_LEADING;
    if (align == LatAlign::Center) { dalign = DWRITE_TEXT_ALIGNMENT_CENTER; }
    else if (align == LatAlign::Trailing) { dalign = DWRITE_TEXT_ALIGNMENT_TRAILING; }
    fmt->SetTextAlignment(dalign);

    if (max_h > 0.0f) { fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER); }

    ComPtr<IDWriteTextFormat3> fmt3;
    if (SUCCEEDED(fmt->QueryInterface(__uuidof(IDWriteTextFormat3),
                                      reinterpret_cast<void**>(fmt3.addr())))) {
      DWRITE_FONT_AXIS_VALUE axis = {DWRITE_FONT_AXIS_TAG_WEIGHT, float(int(weight))};
      fmt3->SetFontAxisValues(&axis, 1);
    }

    ComPtr<IDWriteTextLayout> layout;
    if (SUCCEEDED(dwrite->CreateTextLayout(
            text.c_str(), UINT32(text.size()), fmt.get(),
            max_w > 0.0f ? max_w : 10000.0f,
            max_h > 0.0f ? max_h : 10000.0f,
            layout.addr()))) {
      DWRITE_TEXT_METRICS tm = {};
      layout->GetMetrics(&tm);
      entry.width_dip = tm.widthIncludingTrailingWhitespace;
      entry.height_dip = tm.height;

      TextRenderer renderer(entry);
      layout->Draw(nullptr, &renderer, 0.0f, 0.0f);
    }
  }

  auto [ins, _] = layout_cache.emplace(std::move(key), std::move(entry));
  return ins->second;
}


void LatContext::Impl::active_clip(float& x0, float& y0, float& x1, float& y1) const {
  if (clip_stack.empty()) {
    x0 = 0.0f;
    y0 = 0.0f;
    x1 = float(w_px);
    y1 = float(h_px);
    return;
  }
  const auto& c = clip_stack.back();
  x0 = c.x0;
  y0 = c.y0;
  x1 = c.x1;
  y1 = c.y1;
}


LatContext::LatContext() : impl(std::make_unique<Impl>()) {}


LatContext::~LatContext() { shutdown(); }


LatContext::LatContext(LatContext&&) noexcept = default;


LatContext& LatContext::operator=(LatContext&&) noexcept = default;


bool LatContext::init(HWND hwnd, uint32_t width_px, uint32_t height_px, float dpi_scale) {
  if (!impl) { impl = std::make_unique<Impl>(); }
  shutdown();

  impl->hwnd = hwnd;
  impl->w_px = std::max(1u, width_px);
  impl->h_px = std::max(1u, height_px);
  impl->dpi = dpi_scale > 0.0f ? dpi_scale : 1.0f;
  impl->error.clear();

  D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
  UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT | D3D11_CREATE_DEVICE_VIDEO_SUPPORT;
  HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                                 levels, 2, D3D11_SDK_VERSION,
                                 impl->device.addr(), nullptr, impl->ctx.addr());
  if (FAILED(hr)) {
    flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags,
                           levels, 2, D3D11_SDK_VERSION,
                           impl->device.addr(), nullptr, impl->ctx.addr());
  }
  if (FAILED(hr)) {
    hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, flags,
                           levels, 2, D3D11_SDK_VERSION,
                           impl->device.addr(), nullptr, impl->ctx.addr());
    if (FAILED(hr)) {
      impl->error = "D3D11CreateDevice failed";
      shutdown();
      return false;
    }
  }

  ComPtr<ID3D11Multithread> mt;
  if (SUCCEEDED(impl->device->QueryInterface(__uuidof(ID3D11Multithread),
                                           reinterpret_cast<void**>(mt.addr())))) {
    mt->SetMultithreadProtected(TRUE);
  }

  impl->ctx->QueryInterface(__uuidof(ID3D11DeviceContext1),
                            reinterpret_cast<void**>(impl->ctx1.addr()));

  ComPtr<IDXGIDevice1> dxgi_dev;
  if (FAILED(impl->device->QueryInterface(__uuidof(IDXGIDevice1),
                                          reinterpret_cast<void**>(dxgi_dev.addr())))) {
    impl->error = "Failed to query IDXGIDevice1";
    shutdown();
    return false;
  }
  dxgi_dev->SetMaximumFrameLatency(1);

  ComPtr<IDXGIAdapter> adapter;
  dxgi_dev->GetAdapter(adapter.addr());
  ComPtr<IDXGIFactory2> factory;
  if (FAILED(adapter->GetParent(__uuidof(IDXGIFactory2), reinterpret_cast<void**>(factory.addr())))) {
    impl->error = "Failed to query IDXGIFactory2";
    shutdown();
    return false;
  }
  factory->MakeWindowAssociation(hwnd, DXGI_MWA_NO_ALT_ENTER);

  DXGI_SWAP_CHAIN_DESC1 sc_desc = {};
  sc_desc.Width = impl->w_px;
  sc_desc.Height = impl->h_px;
  sc_desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
  sc_desc.SampleDesc = {1, 0};
  sc_desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
  sc_desc.BufferCount = 2;
  sc_desc.Scaling = DXGI_SCALING_NONE;
  sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
  sc_desc.AlphaMode = DXGI_ALPHA_MODE_IGNORE;
  sc_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;

  hr = factory->CreateSwapChainForHwnd(impl->device.get(), hwnd, &sc_desc, nullptr, nullptr,
                                       impl->swap_chain.addr());
  if (FAILED(hr)) {
    sc_desc.Flags = 0;
    hr = factory->CreateSwapChainForHwnd(impl->device.get(), hwnd, &sc_desc, nullptr, nullptr,
                                         impl->swap_chain.addr());
  }
  if (FAILED(hr)) {
    sc_desc.Scaling = DXGI_SCALING_STRETCH;
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    sc_desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    hr = factory->CreateSwapChainForHwnd(impl->device.get(), hwnd, &sc_desc, nullptr, nullptr,
                                         impl->swap_chain.addr());
  }
  if (FAILED(hr)) {
    sc_desc.Flags = 0;
    hr = factory->CreateSwapChainForHwnd(impl->device.get(), hwnd, &sc_desc, nullptr, nullptr,
                                         impl->swap_chain.addr());
  }
  if (FAILED(hr)) {
    sc_desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;
    sc_desc.Flags = 0;
    hr = factory->CreateSwapChainForHwnd(impl->device.get(), hwnd, &sc_desc, nullptr, nullptr,
                                         impl->swap_chain.addr());
  }
  if (FAILED(hr)) {
    impl->error = "CreateSwapChainForHwnd failed";
    shutdown();
    return false;
  }

  impl->swap_chain_flags = sc_desc.Flags;
  if (impl->swap_chain_flags & DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT) {
    ComPtr<IDXGISwapChain2> sc2;
    if (SUCCEEDED(impl->swap_chain->QueryInterface(__uuidof(IDXGISwapChain2),
                                                     reinterpret_cast<void**>(sc2.addr())))) {
      sc2->SetMaximumFrameLatency(1);
      impl->frame_waitable = sc2->GetFrameLatencyWaitableObject();
    }
  }

  if (!impl->create_render_target() || !impl->create_pipeline() || !impl->create_atlas()) {
    shutdown();
    return false;
  }

  if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                 reinterpret_cast<IUnknown**>(impl->dwrite.addr())))) {
    impl->error = "DWriteCreateFactory failed";
    shutdown();
    return false;
  }

  impl->dwrite->QueryInterface(__uuidof(IDWriteFactory2),
                               reinterpret_cast<void**>(impl->dwrite2.addr()));

  HMONITOR mon = MonitorFromWindow(hwnd, MONITOR_DEFAULTTOPRIMARY);
  if (FAILED(impl->dwrite->CreateMonitorRenderingParams(mon, impl->rendering_params.addr())) ||
      !impl->rendering_params) {
    impl->dwrite->CreateRenderingParams(impl->rendering_params.addr());
  }
  impl->is_bgr = impl->rendering_params &&
                 impl->rendering_params->GetPixelGeometry() == DWRITE_PIXEL_GEOMETRY_BGR;
  impl->cb_dirty = true;

  ComPtr<IDWriteFontCollection> sys_fonts;
  impl->dwrite->GetSystemFontCollection(sys_fonts.addr(), FALSE);
  impl->ui_font_family = pick_font(sys_fonts.get(), L"Segoe UI Variable Text", L"Segoe UI");
  impl->mono_font_family = pick_font(sys_fonts.get(), L"Cascadia Mono", L"Consolas");
  impl->serif_font_family = pick_font(sys_fonts.get(), L"Georgia", L"Times New Roman");
  impl->icon_font_family = pick_font(sys_fonts.get(), L"Segoe Fluent Icons", L"Segoe MDL2 Assets");

  if (!impl->custom_font_data.empty()) { impl->apply_custom_font(); }

  impl->ensure_instance_capacity(4096);
  impl->initialized = true;
  return true;
}


void LatContext::shutdown() {
  if (!impl) { return; }

  impl->initialized = false;
  impl->layout_cache.clear();
  impl->svg_cache.clear();
  impl->glyph_cache.clear();
  impl->atlas_faces.clear();
  impl->instances.clear();
  impl->clip_stack.clear();
  impl->unregister_custom_font();
  impl->rendering_params.reset();
  impl->is_bgr = false;
  impl->cb_dirty = true;
  impl->atlas_reset_frame = 0;
  impl->dwrite2.reset();
  impl->dwrite.reset();
  impl->tex_samp.reset();
  impl->tex_rast.reset();
  impl->tex_blend.reset();
  impl->tex_cb.reset();
  impl->tex_ps.reset();
  impl->tex_vs.reset();
  impl->tex_init = false;
  impl->atlas_srv.reset();
  impl->atlas_tex.reset();
  impl->instance_srv.reset();
  impl->instance_buf.reset();
  impl->instance_cap = 0;
  impl->cb_screen.reset();
  impl->rast_state.reset();
  impl->blend_state.reset();
  impl->ps.reset();
  impl->vs.reset();
  impl->rtv.reset();
  if (impl->frame_waitable) {
    CloseHandle(impl->frame_waitable);
    impl->frame_waitable = nullptr;
  }
  impl->swap_chain_flags = 0;
  impl->frame_started = false;
  impl->swap_chain.reset();
  impl->ctx1.reset();
  impl->ctx.reset();
  impl->device.reset();
}


bool LatContext::is_ready() const { return impl && impl->initialized; }


const std::string& LatContext::last_error() const {
  static const std::string EMPTY_ERR;
  return impl ? impl->error : EMPTY_ERR;
}


void LatContext::resize(uint32_t width_px, uint32_t height_px) {
  if (!impl || !impl->initialized) { return; }

  width_px = std::max(1u, width_px);
  height_px = std::max(1u, height_px);
  if (width_px == impl->w_px && height_px == impl->h_px) { return; }

  impl->w_px = width_px;
  impl->h_px = height_px;
  if (!impl->swap_chain) { return; }

  impl->ctx->OMSetRenderTargets(0, nullptr, nullptr);
  impl->rtv.reset();
  if (SUCCEEDED(impl->swap_chain->ResizeBuffers(0, impl->w_px, impl->h_px, DXGI_FORMAT_UNKNOWN,
                                                impl->swap_chain_flags))) {
    impl->create_render_target();
  }
  impl->cb_dirty = true;
}


void LatContext::set_dpi_scale(float dpi_scale) {
  if (!impl || dpi_scale <= 0.0f) { return; }
  if (std::fabs(dpi_scale - impl->dpi) > 0.001f) { impl->dpi = dpi_scale; }
}


float LatContext::dpi_scale() const { return impl ? impl->dpi : 1.0f; }
float LatContext::width_dip() const { return impl ? impl->w_px / impl->dpi : 0.0f; }
float LatContext::height_dip() const { return impl ? impl->h_px / impl->dpi : 0.0f; }
uint32_t LatContext::width_px() const { return impl ? impl->w_px : 0; }
uint32_t LatContext::height_px() const { return impl ? impl->h_px : 0; }
ID3D11Device* LatContext::d3d_device() const { return impl ? impl->device.get() : nullptr; }
ID3D11DeviceContext* LatContext::d3d_context() const { return impl ? impl->ctx.get() : nullptr; }


bool LatContext::load_font(const void* data, size_t size) {
  if (!impl || !data || size == 0) { return false; }

  const uint8_t* bytes = static_cast<const uint8_t*>(data);
  impl->custom_font_data.assign(bytes, bytes + size);
  if (!impl->dwrite) { return true; }
  return impl->apply_custom_font();
}


bool LatContext::load_font_file(const wchar_t* path) {
  if (!impl || !path) { return false; }

  HANDLE hf = CreateFileW(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                          OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
  if (hf == INVALID_HANDLE_VALUE) { return false; }

  LARGE_INTEGER fsz = {};
  if (!GetFileSizeEx(hf, &fsz) || fsz.QuadPart <= 0) {
    CloseHandle(hf);
    return false;
  }

  std::vector<uint8_t> buf(size_t(fsz.QuadPart));
  DWORD read_bytes = 0;
  BOOL ok = ReadFile(hf, buf.data(), DWORD(fsz.QuadPart), &read_bytes, nullptr);
  CloseHandle(hf);
  if (!ok || read_bytes != fsz.QuadPart) { return false; }

  return load_font(buf.data(), buf.size());
}


void LatContext::begin_frame(LatColor clear_color) {
  if (!impl || !impl->initialized || !impl->rtv) { return; }

  if (impl->frame_waitable && !impl->frame_started) {
    WaitForSingleObjectEx(impl->frame_waitable, 1000, TRUE);
    impl->frame_started = true;
  }

  ++impl->frame_index;
  impl->instances.clear();
  impl->clip_stack.clear();

  float clear_lin[4] = {
    srgb_to_linear_f(clear_color.r),
    srgb_to_linear_f(clear_color.g),
    srgb_to_linear_f(clear_color.b),
    clear_color.a,
  };

  ID3D11RenderTargetView* rtvs[] = {impl->rtv.get()};
  impl->ctx->OMSetRenderTargets(1, rtvs, nullptr);
  impl->ctx->ClearRenderTargetView(impl->rtv.get(), clear_lin);
}


void LatContext::flush() {
  if (!impl) { return; }
  impl->flush_instances();
}


void LatContext::end_frame(bool vsync) {
  if (!impl || !impl->initialized) { return; }
  flush();
  impl->swap_chain->Present(vsync ? 1 : 0, 0);
  impl->frame_started = false;
}


void LatContext::push_clip(float x, float y, float w, float h) {
  if (!impl || !impl->initialized) { return; }

  float x0 = std::roundf(x * impl->dpi);
  float y0 = std::roundf(y * impl->dpi);
  float x1 = std::roundf((x + w) * impl->dpi);
  float y1 = std::roundf((y + h) * impl->dpi);

  if (!impl->clip_stack.empty()) {
    const auto& prev = impl->clip_stack.back();
    x0 = std::max(x0, prev.x0);
    y0 = std::max(y0, prev.y0);
    x1 = std::min(x1, prev.x1);
    y1 = std::min(y1, prev.y1);
  }
  impl->clip_stack.push_back({x0, y0, x1, y1});
}


void LatContext::pop_clip() {
  if (impl && !impl->clip_stack.empty()) { impl->clip_stack.pop_back(); }
}


void LatContext::draw_rect(float x, float y, float w, float h, LatColor color, float radius) {
  if (!impl || !impl->initialized || color.a <= 0.0f) { return; }

  float px = std::roundf(x * impl->dpi);
  float py = std::roundf(y * impl->dpi);
  float pw = std::roundf((x + w) * impl->dpi) - px;
  float ph = std::roundf((y + h) * impl->dpi) - py;
  if (pw <= 0.0f || ph <= 0.0f) { return; }

  float r_px = std::min(std::max(0.0f, radius * impl->dpi), std::min(pw, ph) * 0.5f);

  Instance inst = {};
  inst.rect[0] = px;
  inst.rect[1] = py;
  inst.rect[2] = pw;
  inst.rect[3] = ph;
  impl->active_clip(inst.clip[0], inst.clip[1], inst.clip[2], inst.clip[3]);
  inst.color[0] = color.r;
  inst.color[1] = color.g;
  inst.color[2] = color.b;
  inst.color[3] = color.a;
  inst.radius = r_px;
  inst.type = 0;
  impl->instances.push_back(inst);
}


void LatContext::draw_circle(float cx, float cy, float radius, LatColor color) {
  if (!impl || !impl->initialized || radius <= 0.0f || color.a <= 0.0f) { return; }

  float r_px = radius * impl->dpi;
  float cx_px = cx * impl->dpi;
  float cy_px = cy * impl->dpi;

  Instance inst = {};
  inst.rect[0] = cx_px - r_px;
  inst.rect[1] = cy_px - r_px;
  inst.rect[2] = r_px * 2.0f;
  inst.rect[3] = r_px * 2.0f;
  impl->active_clip(inst.clip[0], inst.clip[1], inst.clip[2], inst.clip[3]);
  inst.color[0] = color.r;
  inst.color[1] = color.g;
  inst.color[2] = color.b;
  inst.color[3] = color.a;
  inst.radius = r_px;
  inst.type = 1;
  impl->instances.push_back(inst);
}


void LatContext::draw_texture(ID3D11ShaderResourceView* srv, float x, float y,
                              float w, float h, float radius) {
  if (!impl || !impl->initialized || !impl->rtv || !srv || w <= 0.0f || h <= 0.0f) { return; }
  if (!impl->create_tex_pipeline()) { return; }

  flush();

  float cx0 = 0.0f;
  float cy0 = 0.0f;
  float cx1 = 0.0f;
  float cy1 = 0.0f;
  impl->active_clip(cx0, cy0, cx1, cy1);
  D3D11_RECT sc = {
    std::max<LONG>(0, LONG(std::floorf(cx0))),
    std::max<LONG>(0, LONG(std::floorf(cy0))),
    std::min<LONG>(LONG(impl->w_px), LONG(std::ceilf(cx1))),
    std::min<LONG>(LONG(impl->h_px), LONG(std::ceilf(cy1)))
  };
  if (sc.right <= sc.left || sc.bottom <= sc.top) { return; }

  ID3D11RenderTargetView* rtvs[] = {impl->rtv.get()};
  impl->ctx->OMSetRenderTargets(1, rtvs, nullptr);
  D3D11_VIEWPORT vp = {0.0f, 0.0f, float(impl->w_px), float(impl->h_px), 0.0f, 1.0f};
  impl->ctx->RSSetViewports(1, &vp);
  impl->ctx->RSSetScissorRects(1, &sc);
  impl->ctx->RSSetState(impl->tex_rast.get());

  float bf[4] = {0.0f, 0.0f, 0.0f, 0.0f};
  impl->ctx->OMSetBlendState(impl->tex_blend.get(), bf, 0xFFFFFFFF);
  impl->ctx->IASetInputLayout(nullptr);
  impl->ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
  impl->ctx->VSSetShader(impl->tex_vs.get(), nullptr, 0);
  impl->ctx->PSSetShader(impl->tex_ps.get(), nullptr, 0);

  float px = std::roundf(x * impl->dpi);
  float py = std::roundf(y * impl->dpi);
  float pw = std::roundf((x + w) * impl->dpi) - px;
  float ph = std::roundf((y + h) * impl->dpi) - py;
  if (pw <= 0.0f || ph <= 0.0f) { return; }

  D3D11_MAPPED_SUBRESOURCE mapped = {};
  if (SUCCEEDED(impl->ctx->Map(impl->tex_cb.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
    float cb[8] = {
      px, py, pw, ph,
      float(impl->w_px), float(impl->h_px), std::max(0.0f, radius * impl->dpi), 1.0f
    };
    std::memcpy(mapped.pData, cb, sizeof(cb));
    impl->ctx->Unmap(impl->tex_cb.get(), 0);
  }

  ID3D11Buffer* cbs[] = {impl->tex_cb.get()};
  impl->ctx->VSSetConstantBuffers(0, 1, cbs);
  impl->ctx->PSSetConstantBuffers(0, 1, cbs);
  ID3D11SamplerState* smp[] = {impl->tex_samp.get()};
  impl->ctx->PSSetSamplers(0, 1, smp);
  impl->ctx->PSSetShaderResources(0, 1, &srv);
  impl->ctx->Draw(4, 0);

  ID3D11ShaderResourceView* nul = nullptr;
  impl->ctx->PSSetShaderResources(0, 1, &nul);
}


void LatContext::draw_svg(const char* svg, float x, float y, float size_dip, LatColor color) {
  if (impl) { impl->push_svg(svg, x, y, size_dip, color, 3); }
}


void LatContext::draw_svg_colored(const char* svg, float x, float y, float size_dip, float opacity) {
  if (impl) { impl->push_svg(svg, x, y, size_dip, {0.0f, 0.0f, 0.0f, std::clamp(opacity, 0.0f, 1.0f)}, 4); }
}


void LatContext::draw_text(const std::wstring& text, float x, float y, float w, float h,
                           float size_dip, LatColor color, LatWeight weight,
                           LatAlign align, LatFont font) {
  if (!impl || !impl->initialized || text.empty() || color.a <= 0.0f) { return; }

  const CachedTextLayout& layout = impl->get_or_build_layout(text, w, h, size_dip, weight, align, font);
  float origin_x_px = x * impl->dpi;
  float origin_y_px = y * impl->dpi;
  float clip[4];
  impl->active_clip(clip[0], clip[1], clip[2], clip[3]);

  for (const auto& g : layout.glyphs) {
    float gx_px = origin_x_px + g.x_dip * impl->dpi;
    float gy_px = origin_y_px + g.y_dip * impl->dpi;
    float ix = std::floorf(gx_px + 0.125f);
    int phase = int((gx_px + 0.125f - ix) * 4.0f) & 3;
    float iy = std::roundf(gy_px);

    const CachedGlyph& cg = impl->get_or_rasterize_glyph(
      g.font_face.get(), g.glyph_index, g.em_size_dip * impl->dpi, phase);
    if (!cg.valid) { continue; }

    Instance inst = {};
    inst.rect[0] = ix + cg.x;
    inst.rect[1] = iy + cg.y;
    inst.rect[2] = cg.w;
    inst.rect[3] = cg.h;
    inst.clip[0] = clip[0];
    inst.clip[1] = clip[1];
    inst.clip[2] = clip[2];
    inst.clip[3] = clip[3];
    inst.color[0] = color.r;
    inst.color[1] = color.g;
    inst.color[2] = color.b;
    inst.color[3] = color.a;
    inst.u = cg.u;
    inst.v = cg.v;
    inst.type = 2;
    impl->instances.push_back(inst);
  }
}


float LatContext::measure_text(const std::wstring& text, float size_dip,
                               LatWeight weight, LatFont font) {
  if (!impl || !impl->initialized || text.empty()) { return 0.0f; }
  return impl->get_or_build_layout(text, 0.0f, 0.0f, size_dip, weight, LatAlign::Leading, font).width_dip;
}