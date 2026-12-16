// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// bones_or_verts.bin (PGEOM001): per recorded draw, the XF position matrices it used (one
// 3x4 block per matrix row, the slot list holding the row numbers), the model-space vertices
// (x, y, z, matrix row) and the post-XF vertices in clip space. Keyed like draws.jsonl.

#include <array>
#include <cstring>
#include <memory>
#include <utility>
#include <vector>

#include "Common/IOFile.h"
#include "Core/QaExport/QaState.h"
#include "VideoCommon/NativeVertexFormat.h"
#include "VideoCommon/XFMemory.h"

namespace QaExport::Detail
{
namespace
{
constexpr size_t MATRIX_ROWS = 64;

std::unique_ptr<File::IOFile> s_file;
std::vector<std::pair<QaDraw, std::vector<u8>>> s_frame;  // records of the frame in progress
std::vector<float> s_pre;
std::vector<QaPostVertex> s_post;
std::array<bool, MATRIX_ROWS> s_rows{};

template <typename T>
void Append(std::vector<u8>* out, const T* data, size_t count)
{
  const u8* p = reinterpret_cast<const u8*>(data);
  out->insert(out->end(), p, p + count * sizeof(T));
}

// Fans and line strips have no PGEOM001 topology, so they become indexed lists.
std::vector<u16> Indices(int primitive, u32 count, u16* topo)
{
  std::vector<u16> out;
  switch (primitive)
  {
  case 2:
    *topo = QA_TRI_LIST;
    break;
  case 3:
    *topo = QA_TRI_STRIP;
    break;
  case 4:
    *topo = QA_TRI_LIST;
    for (u32 i = 1; i + 1 < count; ++i)
      out.insert(out.end(), {u16(0), u16(i), u16(i + 1)});
    break;
  case 5:
    *topo = QA_LINES;
    break;
  case 6:
    *topo = QA_LINES;
    for (u32 i = 0; i + 1 < count; ++i)
      out.insert(out.end(), {u16(i), u16(i + 1)});
    break;
  case 7:
    *topo = QA_POINTS;
    break;
  default:
    *topo = QA_QUADS;
    break;
  }
  return out;
}
}  // namespace

void ClipPosition(const float pos[3], u32 matrix_row, float out[4])
{
  float v[3];
  for (int r = 0; r < 3; ++r)
  {
    const u32 base = (matrix_row & 63) * 4 + r * 4;
    const auto m = [&](u32 c) { return xfmem.posMatrices[(base + c) & 255]; };
    v[r] = m(0) * pos[0] + m(1) * pos[1] + m(2) * pos[2] + m(3);
  }
  const auto& p = xfmem.projection.rawProjection;
  if (xfmem.projection.type == ProjectionType::Perspective)
    out[0] = p[0] * v[0] + p[1] * v[2], out[1] = p[2] * v[1] + p[3] * v[2], out[3] = -v[2];
  else
    out[0] = p[0] * v[0] + p[1], out[1] = p[2] * v[1] + p[3], out[3] = 1.0f;
  out[2] = p[4] * v[2] + p[5];
}

void GeomOpen()
{
  s_file = OpenOut("bones_or_verts.bin");
  if (s_file && !qa_geom_begin(s_file->GetHandle(), QA_GC))
    ++S().dropped;
}

void GeomDrawBegin()
{
  s_pre.clear();
  s_post.clear();
  s_rows.fill(false);
}

void GeomVertex(const float pos[3], const float clip[4], u32 matrix_row, const u8* vertex,
                const PortableVertexDeclaration& decl)
{
  if (!s_file)
    return;
  const u32 row = matrix_row & 63;
  s_rows[row] = true;
  s_pre.insert(s_pre.end(), {pos[0], pos[1], pos[2], static_cast<float>(row)});
  QaPostVertex out{clip[0], clip[1], clip[2], clip[3], 0.0f, 0.0f, 0, 0};
  const auto& uv = decl.texcoords[0];
  if (uv.enable && uv.type == ComponentFormat::Float)
  {
    float st[2] = {0.0f, 0.0f};
    std::memcpy(st, vertex + uv.offset, sizeof(float) * std::min(uv.components, 2));
    out.u = st[0], out.v = st[1];
  }
  u32 colors[2] = {0, 0};
  for (int i = 0; i < 2; ++i)
  {
    if (decl.colors[i].enable)
      std::memcpy(&colors[i], vertex + decl.colors[i].offset, sizeof(u32));
  }
  out.base = colors[0], out.offset = colors[1];
  s_post.push_back(out);
}

void GeomDrawEnd(u32 vblank, u32 draw_n, int primitive)
{
  if (!s_file)
    return;
  std::vector<u16> slots;
  std::vector<float> matrices;
  for (u32 row = 0; row < MATRIX_ROWS; ++row)
  {
    if (!s_rows[row])
      continue;
    slots.push_back(static_cast<u16>(row));
    for (u32 i = 0; i < 12; ++i)
      matrices.push_back(xfmem.posMatrices[(row * 4 + i) & 255]);
  }
  QaDraw h{};
  h.vblank = vblank;
  h.draw_n = draw_n;
  const u32 count = static_cast<u32>(s_post.size());
  const std::vector<u16> indices = Indices(primitive, count, &h.topo);
  h.flags = QA_MATRICES | QA_PRE | QA_POST | (indices.empty() ? 0 : QA_INDICES);
  h.matrix_floats = static_cast<u32>(matrices.size());
  h.active_slot_count = static_cast<u16>(slots.size());
  h.pre_vtx_count = count;
  h.pre_vtx_stride_floats = 4;
  h.post_vtx_count = count;
  h.post_vtx_stride_floats = sizeof(QaPostVertex) / sizeof(float);
  h.index_count = static_cast<u32>(indices.size());
  h.index_stride_bytes = indices.empty() ? 0 : sizeof(u16);

  std::vector<u8> payload;
  Append(&payload, slots.data(), slots.size());
  payload.resize((payload.size() + 15) & ~size_t(15));
  Append(&payload, matrices.data(), matrices.size());
  const size_t index_start = payload.size();
  Append(&payload, indices.data(), indices.size());
  payload.resize(index_start + ((indices.size() * sizeof(u16) + 15) & ~size_t(15)));
  Append(&payload, s_pre.data(), s_pre.size());
  Append(&payload, s_post.data(), s_post.size());
  s_frame.emplace_back(h, std::move(payload));
}

void GeomFrameEnd(bool keep)
{
  if (keep && s_file)
  {
    for (const auto& [header, payload] : s_frame)
    {
      if (!qa_geom_write(s_file->GetHandle(), header, payload.data(), payload.size()))
        ++S().dropped;
    }
  }
  s_frame.clear();
}

void GeomClose()
{
  s_frame.clear();
  s_file.reset();
}
}  // namespace QaExport::Detail
