// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <filesystem>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "Common/FileUtil.h"
#include "Common/StringUtil.h"
#include "Common/Version.h"
#include "Core/Config/MainSettings.h"
#include "Core/ConfigManager.h"
#include "Core/CoreTiming.h"
#include "Core/HW/Memmap.h"
#include "Core/HW/SystemTimers.h"
#include "Core/HW/VideoInterface.h"
#include "Core/Host.h"
#include "Core/QaExport/QaState.h"
#include "Core/System.h"

namespace QaExport
{
namespace Detail
{
Session& S()
{
  static Session session;
  return session;
}

std::string Hex64(u64 value)
{
  return fmt::format("\"0x{:016x}\"", value);
}

std::string Hex32(u32 value)
{
  return fmt::format("\"0x{:08x}\"", value);
}

std::string JsonString(const std::string& text)
{
  std::string out = "\"";
  for (const char c : text)
  {
    if (c == '"' || c == '\\')
      out += {'\\', c};
    else if (static_cast<unsigned char>(c) < 0x20)
      out += fmt::format("\\u{:04x}", static_cast<int>(c));
    else
      out += c;
  }
  return out + "\"";
}

std::string OutPath(const std::string& name)
{
  return S().opt.dir + "/" + name;
}

std::unique_ptr<File::IOFile> OpenOut(const std::string& name, const char* mode)
{
  auto file = std::make_unique<File::IOFile>(OutPath(name), mode);
  if (!file->IsOpen())
  {
    std::fprintf(stderr, "qa-export: cannot open %s\n", name.c_str());
    ++S().dropped;
    return nullptr;
  }
  return file;
}

bool WriteText(File::IOFile* file, const std::string& text)
{
  if (file && file->WriteBytes(text.data(), text.size()))
    return true;
  ++S().dropped;
  return false;
}

namespace
{
void CloseStreams()
{
  Session& s = S();
  if (s.closed)
    return;
  s.closed = true;
  g_active = false;
  g_gx = false;
  GxClose();
  DrawsClose();
  GeomClose();
  RamClose();
  AudioClose();
  s.digests.reset();
  s.draws.reset();
}

std::vector<u32> CapturedFrames()
{
  std::vector<u32> frames;
  std::error_code ec;
  const std::filesystem::path dir = StringToPath(OutPath("frames"));
  for (const auto& entry : std::filesystem::directory_iterator(dir, ec))
  {
    const std::string name = PathToString(entry.path().filename());
    if (name.size() == 16 && name.rfind("frame_", 0) == 0 && name.ends_with(".png"))
      frames.push_back(static_cast<u32>(std::stoul(name.substr(6, 6))));
  }
  std::sort(frames.begin(), frames.end());
  return frames;
}

std::string MetaJson(bool complete)
{
  const Session& s = S();
  const Options& o = s.opt;
  std::string exports = "\"meta\",\"cpu\"";
  if (o.png_every)
    exports += ",\"frames\"";
  if (o.draws_every)
    exports += ",\"draws\"";
  if (o.pass_frame)
    exports += ",\"passes\"";
  if (o.ram)
    exports += ",\"ram4k\"";
  if (o.audio)
    exports += ",\"audio\"";
  if (o.geom)
    exports += ",\"geom\"";
  std::string snapshot;
  if (!o.snapshot.empty())
  {
    const SnapshotInfo& n = s.snapshot;
    snapshot = fmt::format(
        "  \"snapshot_base_vblank\": {},\n  \"snapshot_tier\": 2,\n  \"snapshot\": "
        "{{\"sha256\": \"{}\", \"frame_span\": {}, \"fifo_frames\": {}}},\n",
        n.qa_base_vblank, n.sha256, n.frame_span, n.fifo_frames);
  }
  std::string captured;
  for (const u32 v : CapturedFrames())
    captured += (captured.empty() ? "" : ",") + std::to_string(v);
  const u32 rate = s.audio.rate ? s.audio.rate : 32000;
  return fmt::format(
      "{{\n  \"schema\": \"phangrade.emu_export.v1\",\n  \"complete\": {},\n"
      "  \"console\": \"{}\",\n  \"helper_name\": \"DolphinHelpers\",\n"
      "  \"helper_git_sha\": {},\n  \"cpu_backend\": \"cpu_core_{}\",\n  \"gpu_backend\": {},\n"
      "  \"media\": {{\"path\": {}, \"game_id\": {}, \"vfs_redirects\": []}},\n"
      "{}  \"determinism\": {{\"rtc_seed\": {}, \"threaded_rendering\": false, "
      "\"guest_clocked_audio\": true, \"strict_single_thread_sched\": true}},\n"
      "  \"clocks\": {{\"cpu_hz\": {}, \"vblank_hz\": {:.8f}, \"audio_sample_rate_hz\": {}, "
      "\"nominal_samples_per_vblank\": {:.3f}}},\n"
      "  \"memory_regions\": [{}],\n  \"extra_memory_regions\": [{}],\n"
      "  \"exports_enabled\": [{}],\n  \"vblanks_simulated\": {},\n"
      "  \"vblanks_digested\": [{}, {}],\n  \"vblanks_captured\": [{}],\n"
      "  \"audio_total_frames\": {},\n  \"dropped_events\": {},\n"
      "  \"options\": {{\"max_vblanks\": {}, \"png_every\": {}, \"draws_every\": {}, "
      "\"pass_dump_frame\": {}, \"ram_deltas\": {}, \"audio\": {}}},\n"
      "  \"files\": {{\"draws\": \"draws.jsonl\", \"digests\": \"vblank_digests.jsonl\", "
      "\"geom\": \"bones_or_verts.bin\", "
      "\"ram_pages\": \"ram4k_pages.bin\", \"ram_deltas\": \"ram_deltas.jsonl\", "
      "\"audio_wav\": \"audio.wav\", \"audio_pcm\": \"audio.pcm\", \"audio_meta\": "
      "\"audio.json\", \"frames\": \"frames/frame_NNNNNN.png\", \"passes\": "
      "\"passes/frame_NNNNNN/passes.json\"}}\n}}\n",
      complete ? "true" : "false", s.wii ? "wii_ppc" : "gamecube_ppc",
      JsonString(Common::GetScmRevGitStr()), static_cast<int>(Config::Get(Config::MAIN_CPU_CORE)),
      JsonString(Config::Get(Config::MAIN_GFX_BACKEND)), JsonString(s.media_name),
      JsonString(s.game_id), snapshot, s.snapshot.rtc_seed, s.cpu_hz, s.vblank_hz, rate,
      s.vblank_hz > 0 ? rate / s.vblank_hz : 0.0, RamRegionsJson(false), RamRegionsJson(true),
      exports, s.vblank, s.first_digest, s.last_digest, captured,
      o.audio ? s.audio.frames : 0, s.dropped.load(), o.max_vblanks, o.png_every, o.draws_every,
      o.pass_frame, o.ram, o.audio);
}

void CaptureMediaInfo(Core::System& system)
{
  Session& s = S();
  s.game_id = s.snapshot.game_id.empty() ? SConfig::GetInstance().GetGameID() : s.snapshot.game_id;
  s.wii = system.IsWii();
  s.cpu_hz = system.GetSystemTimers().GetTicksPerSecond();
  s.mem1_size = system.GetMemory().GetRamSizeReal();
  s.mem2_size = s.wii ? system.GetMemory().GetExRamSizeReal() : 0;
}
}  // namespace
}  // namespace Detail

bool Begin(const std::string& media_path)
{
  Detail::Session& s = Detail::S();
  if (!Enabled() || s.begun)
    return Enabled();
  s.begun = true;
  // Only the file name goes into the bundle, never the host directory.
  s.media_name = PathToString(StringToPath(media_path).filename());
  if (!File::CreateFullPath(s.opt.dir + "/") && !File::IsDirectory(s.opt.dir))
  {
    std::fprintf(stderr, "qa-export: cannot create %s\n", s.opt.dir.c_str());
    return false;
  }
  for (const char* stale : {"frames", "passes"})
    File::DeleteDirRecursively(Detail::OutPath(stale));
  for (const char* stale : {"meta.json", "manifest.json", "draws.jsonl", "ram_deltas.jsonl",
                            "ram4k_pages.bin", "ram4k_pages_mem2.bin", "audio_stream.pcm",
                            "bones_or_verts.bin"})
  {
    File::Delete(Detail::OutPath(stale));
  }
  if (s.opt.png_every)
    File::CreateDir(Detail::OutPath("frames"));
  s.digests = Detail::OpenOut("vblank_digests.jsonl");
  if (s.opt.draws_every)
    s.draws = Detail::OpenOut("draws.jsonl");
  if (s.opt.geom)
    Detail::GeomOpen();
  if (s.opt.ram)
    s.ram_jsonl = Detail::OpenOut("ram_deltas.jsonl");
  if (s.opt.audio)
    Detail::AudioOpen();
  g_gx = s.opt.draws_every || s.opt.pass_frame;
  g_active = true;
  return s.digests != nullptr;
}

uint32_t CurrentVBlank()
{
  return Detail::S().vblank + 1;
}

namespace
{
void EndVBlank(Core::System& system)
{
  Detail::Session& s = Detail::S();
  if (!g_active)
    return;
  const u32 v = ++s.vblank;
  if (v == 1)
    Detail::CaptureMediaInfo(system);
  // Field rate from guest ticks over the latest even+odd field pair (the VI runs a boot
  // default mode until the game programs it).
  static u64 s_ticks[3] = {};
  const u64 tick = system.GetCoreTiming().GetTicks();
  s_ticks[0] = s_ticks[1], s_ticks[1] = s_ticks[2], s_ticks[2] = tick;
  if (Replaying())
    s.vblank_hz = system.GetVideoInterface().GetTargetRefreshRate();
  else if (v >= 3 && tick > s_ticks[0])
    s.vblank_hz = 2.0 * static_cast<double>(s.cpu_hz) / static_cast<double>(tick - s_ticks[0]);
  std::string line =
      fmt::format("{{\"vblank\":{},\"emu_tick\":{}", v, tick);
  line += Detail::CpuDigests(system);
  if (s.opt.ram)
    line += Detail::RamVBlank(system, v);
  if (s.opt.audio)
    line += Detail::AudioVBlank();
  line += "}\n";
  Detail::WriteText(s.digests.get(), line);
  if (!s.first_digest)
    s.first_digest = v;
  s.last_digest = v;
  Detail::GxVBlank(v);
  if (s.opt.max_vblanks && v >= s.opt.max_vblanks)
  {
    s.reached_stop = true;
    Detail::CloseStreams();
    Host_Message(HostMessageID::WMUserStop);
  }
}
}  // namespace

void OnVBlank(Core::System& system)
{
  if (!Replaying())
    EndVBlank(system);
}

bool OnReplayFrame(Core::System& system)
{
  if (!Replaying())
    return false;
  if (g_active)
  {
    Detail::DrawsFrameEnd();
    EndVBlank(system);
  }
  return !g_active;
}

bool WantFramePng()
{
  const Detail::Session& s = Detail::S();
  if (!g_active || !s.opt.png_every)
    return false;
  const u32 v = CurrentVBlank();
  return v % s.opt.png_every == 0 && v != s.last_png;
}

std::string TakeFramePngPath()
{
  if (!WantFramePng())
    return {};
  Detail::Session& s = Detail::S();
  s.last_png = CurrentVBlank();
  return Detail::OutPath(fmt::format("frames/frame_{:06}.png", s.last_png));
}

void NoteDropped()
{
  ++Detail::S().dropped;
}

bool Finish()
{
  Detail::Session& s = Detail::S();
  if (!s.begun)
    return true;
  Detail::CloseStreams();
  const bool complete = s.reached_stop || (s.opt.max_vblanks == 0 && s.vblank > 0);
  const std::string meta = Detail::MetaJson(complete);
  for (const char* name : {"meta.json", "manifest.json"})
    Detail::WriteText(Detail::OpenOut(name).get(), meta);
  std::fprintf(stderr, "qa-export: %s, %u vblanks, %llu dropped\n",
               complete ? "complete" : "INCOMPLETE", s.vblank,
               static_cast<unsigned long long>(s.dropped.load()));
  return complete && s.dropped.load() == 0;
}
}  // namespace QaExport
