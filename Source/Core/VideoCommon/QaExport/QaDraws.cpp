// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// draws.jsonl: one line per GX primitive command of each recorded frame. A recorded frame
// runs from an XFB copy to the next one, so it is always a whole guest frame; its "vblank"
// is the vblank in which it began. A frame cut off by the stop vblank is not written.

#include <cmath>
#include <cstring>
#include <limits>
#include <string>

#include <fmt/format.h>

#include "Core/PowerPC/PowerPC.h"
#include "Core/QaExport/QaState.h"
#include "Core/System.h"
#include "VideoCommon/BPMemory.h"
#include "VideoCommon/CPMemory.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/PixelShaderGen.h"
#include "VideoCommon/VertexShaderGen.h"
#include "VideoCommon/XFMemory.h"

namespace QaExport
{
namespace
{
struct Draw
{
  bool record = false;
  int primitive = 0, count = 0, vat = 0;
  u32 verts = 0, nan_inf = 0, behind = 0;
  float model_min[3], model_max[3], px_min[2], px_max[2];
  bool has_px = false;
};

Draw s_draw;
u32 s_draw_n = 0, s_window_vblank = 0, s_last_window = 0;
std::string s_window_lines;

void OnXfbCopy()
{
  Detail::Session& s = Detail::S();
  if (!s.draws || !s.opt.draws_every)
    return;
  if (s_window_vblank)
    Detail::WriteText(s.draws.get(), s_window_lines);
  s_window_lines.clear();
  s_window_vblank = 0;
  const u32 v = CurrentVBlank();
  if (v / s.opt.draws_every > s_last_window / s.opt.draws_every)
    s_window_vblank = s_last_window = v, s_draw_n = 0;
}

const char* PrimitiveName(int p)
{
  static constexpr const char* names[] = {"quads",          "quads",        "triangle_list",
                                          "triangle_strip", "triangle_fan", "line_list",
                                          "line_strip",     "point_list"};
  return names[p & 7];
}

std::string F(float f)
{
  return std::isfinite(f) ? fmt::format("{:.9g}", f) : "null";
}

u64 HashBp(std::initializer_list<std::pair<u32, u32>> ranges)
{
  const u32* bp = reinterpret_cast<const u32*>(&bpmem);
  u32 words[128];
  size_t n = 0;
  for (const auto& [first, last] : ranges)
    for (u32 i = first; i <= last && n < 128; ++i)
      words[n++] = bp[i];
  return qa_fnv1a64(words, n * sizeof(u32));
}

template <typename Uid>
u64 HashUid(const Uid& uid)
{
  return qa_fnv1a64(uid.GetUidData(), uid.GetUidDataSize());
}

void Transform(const float pos[3], u32 matrix_row)
{
  const float* m = &xfmem.posMatrices[(matrix_row & 63) * 4];
  float v[3];
  for (int r = 0; r < 3; ++r)
    v[r] = m[r * 4] * pos[0] + m[r * 4 + 1] * pos[1] + m[r * 4 + 2] * pos[2] + m[r * 4 + 3];
  const auto& p = xfmem.projection.rawProjection;
  float cx, cy, cw;
  if (xfmem.projection.type == ProjectionType::Perspective)
    cx = p[0] * v[0] + p[1] * v[2], cy = p[2] * v[1] + p[3] * v[2], cw = -v[2];
  else
    cx = p[0] * v[0] + p[1], cy = p[2] * v[1] + p[3], cw = 1.0f;
  if (!std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cw))
  {
    ++s_draw.nan_inf;
    return;
  }
  if (cw <= 0.0f)
  {
    ++s_draw.behind;
    return;
  }
  // GX viewport maps NDC to EFB pixels with a 342 pixel guard-band origin.
  const float x = xfmem.viewport.xOrig - 342.0f + xfmem.viewport.wd * (cx / cw);
  const float y = xfmem.viewport.yOrig - 342.0f + xfmem.viewport.ht * (cy / cw);
  const float xy[2] = {x, y};
  for (int i = 0; i < 2; ++i)
  {
    s_draw.px_min[i] = s_draw.has_px ? std::min(s_draw.px_min[i], xy[i]) : xy[i];
    s_draw.px_max[i] = s_draw.has_px ? std::max(s_draw.px_max[i], xy[i]) : xy[i];
  }
  s_draw.has_px = true;
}

std::string Textures()
{
  u32 used = 0;
  const u32 stages = bpmem.genMode.numtevstages + 1;
  for (u32 i = 0; i < stages; ++i)
  {
    const auto& order = bpmem.tevorders[i / 2];
    const bool enabled = (i & 1) ? order.enable_tex_odd : order.enable_tex_even;
    const u32 map = (i & 1) ? order.texmap_odd : order.texmap_even;
    if (enabled)
      used |= 1u << map;
  }
  std::string out;
  for (u32 map = 0; map < 8; ++map)
  {
    if (!(used & (1u << map)))
      continue;
    const TexUnit& tex = bpmem.tex.GetUnit(map);
    out += fmt::format("{}{{\"slot\":{},\"guest_addr\":{},\"w\":{},\"h\":{},\"fmt\":{},"
                       "\"mode0\":{}}}",
                       out.empty() ? "" : ",", map, QaExport::Detail::Hex32(tex.texImage3.image_base << 5),
                       tex.texImage0.width + 1, tex.texImage0.height + 1,
                       static_cast<int>(tex.texImage0.format.Value()),
                       QaExport::Detail::Hex32(tex.texMode0.hex));
  }
  return out;
}

std::string DrawJson(u32 vblank, u32 n)
{
  using Detail::Hex32;
  using Detail::Hex64;
  const auto& b = bpmem.blendmode;
  const auto& z = bpmem.zmode;
  const auto& vp = xfmem.viewport;
  const auto& pr = xfmem.projection.rawProjection;
  const u64 tev = HashBp({{0x00, 0x00}, {0x10, 0x1f}, {0x27, 0x2f}, {0xc0, 0xdf}, {0xf3, 0xf3},
                          {0xf6, 0xfd}});
  const u64 ps = HashUid(GetPixelShaderUid());
  const u64 vs = HashUid(GetVertexShaderUid());
  const u64 prog[2] = {ps, vs};
  const std::string bbox_px =
      s_draw.has_px ? fmt::format("[{},{},{},{}]", F(s_draw.px_min[0]), F(s_draw.px_min[1]),
                                  F(s_draw.px_max[0]), F(s_draw.px_max[1])) :
                      "null";
  const std::string bbox_model =
      s_draw.verts > s_draw.nan_inf ?
          fmt::format("[{},{},{},{},{},{}]", F(s_draw.model_min[0]), F(s_draw.model_min[1]),
                      F(s_draw.model_min[2]), F(s_draw.model_max[0]), F(s_draw.model_max[1]),
                      F(s_draw.model_max[2])) :
          "null";
  const u32 pc = Core::System::GetInstance().GetPPCState().pc;
  return fmt::format(
      "{{\"vblank\":{},\"frame\":{},\"n\":{},\"draw_idx\":{},\"draw_vblank\":{},\"k\":\"draw\","
      "\"owner_pc\":null,"
      "\"prim\":\"{}\",\"gx_prim\":{},\"vat\":{},\"vtx_count\":{},"
      "\"tev_hash\":{},\"ps_hash\":{},\"vs_hash\":{},\"prog_hash\":{},\"tev_stages\":{},"
      "\"texgens\":{},\"blend\":{{\"enable\":{},\"src\":{},\"dst\":{},\"subtract\":{},"
      "\"logic_op\":{},\"logic_mode\":{},\"color_update\":{},\"alpha_update\":{},\"raw\":{}}},"
      "\"depth\":{{\"enable\":{},\"write\":{},\"func\":{},\"raw\":{}}},"
      "\"alpha_test\":{{\"raw\":{}}},\"cull\":{},\"textures\":[{}],"
      "\"viewport\":[{},{},{},{},{},{}],\"projection\":{{\"type\":{},\"raw\":[{},{},{},{},{},{}]}},"
      "\"bbox_model\":{},\"bbox_px\":{},\"nan_inf\":{},\"behind_eye\":{},"
      "\"ext\":{{\"cpu_pc_at_decode\":{},\"pos_mtx_default\":{}}}}}\n",
      vblank, vblank, n, n, CurrentVBlank(), PrimitiveName(s_draw.primitive), s_draw.primitive, s_draw.vat,
      s_draw.count, Hex64(tev), Hex64(ps), Hex64(vs), Hex64(qa_fnv1a64(prog, sizeof(prog))),
      bpmem.genMode.numtevstages + 1, bpmem.genMode.numtexgens.Value(), b.blend_enable.Value(),
      static_cast<int>(b.src_factor.Value()), static_cast<int>(b.dst_factor.Value()),
      b.subtract.Value(), b.logic_op_enable.Value(), static_cast<int>(b.logic_mode.Value()),
      b.color_update.Value(), b.alpha_update.Value(), Hex32(b.hex), z.test_enable.Value(),
      z.update_enable.Value(), static_cast<int>(z.func.Value()), Hex32(z.hex),
      Hex32(bpmem.alpha_test.hex), static_cast<int>(bpmem.genMode.cull_mode.Value()), Textures(),
      F(vp.wd), F(vp.ht), F(vp.zRange), F(vp.xOrig), F(vp.yOrig), F(vp.farZ),
      static_cast<int>(xfmem.projection.type), F(pr[0]), F(pr[1]), F(pr[2]), F(pr[3]), F(pr[4]),
      F(pr[5]), bbox_model, bbox_px, s_draw.nan_inf, s_draw.behind, Hex32(pc),
      g_main_cp_state.matrix_index_a.PosNormalMtxIdx.Value());
}
}  // namespace

bool DrawBegin(int primitive, int count, int vat)
{
  Detail::Session& s = Detail::S();
  if (!g_active)
    return false;
  Detail::PassBeforeDraw(CurrentVBlank(), bpmem.blendmode.hex, bpmem.blendmode.blend_enable);
  s_draw = Draw{};
  s_draw.record = s.draws && s_window_vblank != 0;
  s_draw.primitive = primitive, s_draw.count = count, s_draw.vat = vat;
  return true;
}

void DrawVertices(const uint8_t* data, int count, const PortableVertexDeclaration& decl)
{
  if (!s_draw.record || !decl.position.enable || decl.position.type != ComponentFormat::Float)
    return;
  const u32 default_row = g_main_cp_state.matrix_index_a.PosNormalMtxIdx;
  for (int i = 0; i < count; ++i, data += decl.stride)
  {
    float pos[3] = {0.0f, 0.0f, 0.0f};
    std::memcpy(pos, data + decl.position.offset,
                sizeof(float) * std::min(decl.position.components, 3));
    ++s_draw.verts;
    if (!std::isfinite(pos[0]) || !std::isfinite(pos[1]) || !std::isfinite(pos[2]))
    {
      ++s_draw.nan_inf;
      continue;
    }
    for (int a = 0; a < 3; ++a)
    {
      const bool first = s_draw.verts - s_draw.nan_inf == 1;
      s_draw.model_min[a] = first ? pos[a] : std::min(s_draw.model_min[a], pos[a]);
      s_draw.model_max[a] = first ? pos[a] : std::max(s_draw.model_max[a], pos[a]);
    }
    Transform(pos, decl.posmtx.enable ? data[decl.posmtx.offset] : default_row);
  }
}

void DrawEnd()
{
  Detail::PassAfterDraw();
  const u32 n = s_draw_n++;
  if (s_draw.record)
    s_window_lines += DrawJson(s_window_vblank, n);
}

void OnEfbCopy(bool to_xfb, uint32_t dest, int left, int top, int right, int bottom, bool clear)
{
  if (!g_active)
    return;
  Detail::PassEfbCopy(to_xfb, dest, left, top, right, bottom, clear);
  if (to_xfb)
    OnXfbCopy();
}

namespace Detail
{
void DrawsClose()
{
  s_window_lines.clear();
  s_window_lines.shrink_to_fit();
  s_window_vblank = 0;
}
}  // namespace Detail
}  // namespace QaExport
