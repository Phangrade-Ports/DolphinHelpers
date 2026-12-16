// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// passes/frame_NNNNNN/: EFB snapshots at pass boundaries of one rendered frame.
// The window opens at the first XFB copy on or after vblank N and closes at the next one, so
// it holds exactly one complete guest frame. Boundaries: frame start (after the clear), each
// EFB texture copy, each blend-mode change with draws since the last boundary, the XFB copy.

#include <memory>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "Common/FileUtil.h"
#include "Common/Image.h"
#include "Core/QaExport/QaState.h"
#include "VideoCommon/AbstractGfx.h"
#include "VideoCommon/AbstractStagingTexture.h"
#include "VideoCommon/AbstractTexture.h"
#include "VideoCommon/FramebufferManager.h"
#include "VideoCommon/VertexManagerBase.h"

namespace QaExport::Detail
{
namespace
{
constexpr size_t MAX_PASSES = 96;

enum class Window
{
  Idle,
  Armed,
  Open,
  Done
};

Window s_window = Window::Idle;
u32 s_start_vblank = 0, s_end_vblank = 0, s_width = 0, s_height = 0;
u32 s_draws = 0, s_blend_changes = 0, s_last_blend_hex = 0, s_capped = 0;
int s_last_blend_enable = -1;
std::vector<u8> s_previous;
std::vector<std::string> s_records;
std::string s_note;

std::string Dir()
{
  return OutPath(fmt::format("passes/frame_{:06}", S().opt.pass_frame));
}

bool Grab(std::vector<u8>* rgb)
{
  if (!g_framebuffer_manager || !g_gfx || !g_vertex_manager)
    return false;
  g_vertex_manager->Flush();
  AbstractTexture* efb = g_framebuffer_manager->GetEFBColorTexture();
  if (!efb)
    return false;
  const MathUtil::Rectangle<int> rect = efb->GetRect();
  AbstractTexture* src = g_framebuffer_manager->ResolveEFBColorTexture(rect);
  const TextureConfig& cfg = src->GetConfig();
  const bool bgra = cfg.format == AbstractTextureFormat::BGRA8;
  if (!bgra && cfg.format != AbstractTextureFormat::RGBA8)
  {
    s_note = fmt::format("EFB format {} is not RGBA8/BGRA8; no PNG", static_cast<int>(cfg.format));
    return false;
  }
  // Created per snapshot so nothing outlives the video backend.
  std::unique_ptr<AbstractStagingTexture> staging = g_gfx->CreateStagingTexture(
      StagingTextureType::Readback, TextureConfig(cfg.width, cfg.height, 1, 1, 1, cfg.format, 0,
                                                  AbstractTextureType::Texture_2DArray));
  if (!staging)
    return false;
  staging->CopyFromTexture(src, rect, 0, 0, rect);
  staging->Flush();
  if (!staging->Map())
    return false;
  const u8* base = reinterpret_cast<const u8*>(staging->GetMappedPointer());
  const size_t stride = staging->GetMappedStride();
  s_width = cfg.width, s_height = cfg.height;
  rgb->resize(static_cast<size_t>(s_width) * s_height * 3);
  for (u32 y = 0; y < s_height; ++y)
  {
    const u8* row = base + y * stride;
    u8* out = rgb->data() + static_cast<size_t>(y) * s_width * 3;
    for (u32 x = 0; x < s_width; ++x, row += 4, out += 3)
    {
      out[0] = row[bgra ? 2 : 0];
      out[1] = row[1];
      out[2] = row[bgra ? 0 : 2];
    }
  }
  staging->Unmap();
  return true;
}

void Snapshot(const char* kind, u32 vblank, const std::string& copy)
{
  if (s_records.size() >= MAX_PASSES)
  {
    ++s_capped;
    return;
  }
  const size_t index = s_records.size();
  std::vector<u8> rgb;
  std::string file = "null", changed = "null";
  if (Grab(&rgb))
  {
    if (s_previous.size() == rgb.size())
    {
      u64 count = 0;
      for (size_t i = 0; i < rgb.size(); i += 3)
        count += rgb[i] != s_previous[i] || rgb[i + 1] != s_previous[i + 1] ||
                 rgb[i + 2] != s_previous[i + 2];
      changed = std::to_string(count);
    }
    const std::string name = fmt::format("pass_{:02}.png", index);
    if (Common::SavePNG(Dir() + "/" + name, rgb.data(), Common::ImageByteFormat::RGB, s_width,
                        s_height, s_width * 3, 1))
    {
      file = "\"" + name + "\"";
    }
    else
    {
      ++S().dropped;
    }
    s_previous = std::move(rgb);
  }
  s_records.push_back(fmt::format(
      "    {{\"index\": {}, \"kind\": \"{}\", \"vblank\": {}, \"file\": {}, "
      "\"draws_in_pass\": {}, \"blend_changes_in_pass\": {}, \"changed_pixels\": {}{}}}",
      index, kind, vblank, file, s_draws, s_blend_changes, changed, copy));
  s_draws = 0;
  s_blend_changes = 0;
}

void WriteJson(bool complete)
{
  std::string passes;
  for (const std::string& r : s_records)
    passes += (passes.empty() ? "\n" : ",\n") + r;
  WriteText(
      OpenOut(fmt::format("passes/frame_{:06}/passes.json", S().opt.pass_frame)).get(),
      fmt::format("{{\n  \"schema\": \"phangrade.emu_export.passes.v1\",\n  \"complete\": {},\n"
                  "  \"requested_frame_vblank\": {},\n  \"start_vblank\": {},\n"
                  "  \"end_vblank\": {},\n  \"efb_w\": {},\n  \"efb_h\": {},\n"
                  "  \"changed_pixels_vs\": \"previous pass snapshot\",\n"
                  "  \"passes_dropped_over_cap\": {},\n  \"note\": {},\n  \"passes\": [{}\n  ]\n}}\n",
                  complete, S().opt.pass_frame, s_start_vblank, s_end_vblank, s_width, s_height,
                  s_capped, JsonString(s_note), passes));
  s_previous.clear();
  s_previous.shrink_to_fit();
}
}  // namespace

void PassBeforeDraw(u32 vblank, u32 blend_hex, bool blend_enable)
{
  // A replayed frame is dumped exactly: no earlier XFB copy is needed to open the window.
  if (s_window == Window::Idle && Replaying() && S().opt.pass_frame == vblank)
    s_window = Window::Armed;
  if (s_window == Window::Armed)
  {
    s_window = Window::Open;
    s_start_vblank = vblank;
    File::CreateFullPath(Dir() + "/");
    Snapshot("frame_start", vblank, "");
    s_last_blend_enable = blend_enable;
    s_last_blend_hex = blend_hex;
  }
  if (s_window != Window::Open)
    return;
  if (blend_hex != s_last_blend_hex)
  {
    if (s_draws > 0)
      Snapshot(blend_enable != (s_last_blend_enable != 0) ? "blend_toggle" : "blend_change", vblank,
               fmt::format(", \"blend\": {{\"from\": {}, \"to\": {}}}", Hex32(s_last_blend_hex),
                           Hex32(blend_hex)));
    ++s_blend_changes;
  }
  s_last_blend_enable = blend_enable;
  s_last_blend_hex = blend_hex;
}

void PassAfterDraw()
{
  if (s_window == Window::Open)
    ++s_draws;
}

void PassEfbCopy(bool to_xfb, u32 dest, int left, int top, int right, int bottom, bool clear)
{
  const u32 frame = S().opt.pass_frame;
  const u32 vblank = CurrentVBlank();
  if (!frame)
    return;
  if (s_window == Window::Idle && to_xfb && vblank >= frame && !Replaying())
  {
    s_window = Window::Armed;  // opens at the next draw, after this copy's clear
    return;
  }
  if (s_window != Window::Open)
    return;
  Snapshot(to_xfb ? "xfb_copy" : "efb_copy", vblank,
           fmt::format(", \"copy\": {{\"dest\": {}, \"rect\": [{}, {}, {}, {}], \"to_xfb\": {}, "
                       "\"clear\": {}}}",
                       Hex32(dest), left, top, right, bottom, to_xfb, clear));
  if (to_xfb)
  {
    s_window = Window::Done;
    s_end_vblank = vblank;
    WriteJson(true);
  }
}

void GxVBlank(u32)
{
}

void GxClose()
{
  if (s_window == Window::Armed || s_window == Window::Open)
  {
    if (s_window == Window::Armed)
      File::CreateFullPath(Dir() + "/");
    s_note = s_note.empty() ? "run ended before the frame's XFB copy" : s_note;
    WriteJson(false);
  }
  s_window = Window::Done;
}
}  // namespace QaExport::Detail
