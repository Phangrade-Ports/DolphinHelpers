// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <thread>

#include "Common/Config/Config.h"
#include "Common/FileUtil.h"
#include "Common/MsgHandler.h"
#include "Core/Config/GraphicsSettings.h"
#include "Core/Config/MainSettings.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/QaExport/QaSnapshot.h"
#include "Core/QaExport/QaState.h"
#include "VideoCommon/VideoConfig.h"

namespace QaExport
{
bool g_active = false;
bool g_gx = false;

namespace
{
bool s_enabled = false;

bool ParseU32(const std::string& text, uint32_t* out)
{
  // Accept "N" or a "1-N" range, whose end is the stop vblank.
  const std::string tail = text.substr(text.find('-') == std::string::npos ? 0 : text.find('-') + 1);
  if (tail.empty() || tail.find_first_not_of("0123456789") != std::string::npos ||
      tail.size() > 9)
  {
    return false;
  }
  *out = static_cast<uint32_t>(std::stoul(tail));
  return true;
}
}  // namespace

bool ParseArgs(int* argc, char** argv)
{
  Options& o = Detail::S().opt;
  bool draws_flag = false, any_qa = false;
  int write = 1;
  for (int i = 1; i < *argc; ++i)
  {
    const std::string arg = argv[i];
    if (arg.rfind("--qa-", 0) != 0)
    {
      argv[write++] = argv[i];
      continue;
    }
    any_qa = true;
    std::string key = arg, value;
    bool has_value = false;
    if (const size_t eq = arg.find('='); eq != std::string::npos)
    {
      key = arg.substr(0, eq);
      value = arg.substr(eq + 1);
      has_value = true;
    }
    const auto need = [&] {
      if (!has_value && i + 1 < *argc)
      {
        value = argv[++i];
        has_value = true;
      }
      return has_value && !value.empty();
    };
    bool ok = true;
    if (key == "--qa-export" || key == "--qa-export-dir")
      ok = need() && (o.dir = value, true);
    else if (key == "--qa-vblanks" || key == "--qa-max-frames" || key == "--qa-stop-vblank")
      ok = need() && ParseU32(value, &o.max_vblanks);
    else if (key == "--qa-png-every")
      ok = need() && ParseU32(value, &o.png_every);
    else if (key == "--qa-draws-every")
      ok = need() && ParseU32(value, &o.draws_every);
    else if (key == "--qa-pass-dump-frame")
      ok = need() && ParseU32(value, &o.pass_frame) && o.pass_frame > 0;
    else if (key == "--qa-timeout")
      ok = need() && ParseU32(value, &o.timeout_s);
    else if (key == "--qa-draws")
      draws_flag = true;
    else if (key == "--qa-ram-deltas")
      o.ram = true;
    else if (key == "--qa-audio")
      o.audio = true;
    else if (key == "--qa-geom")
      o.geom = true;
    else if (key == "--qa-load-snapshot")
      ok = need() && (o.snapshot = value, true);
    else if (key == "--qa-step-frames")
      ok = need() && ParseU32(value, &o.step_frames) && o.step_frames > 0;
    else if (key == "--qa-headless")
      ;  // Always headless when exporting; accepted for the shared CLI contract.
    else
    {
      std::fprintf(stderr, "Unknown QA option: %s\n", arg.c_str());
      return false;
    }
    if (!ok)
    {
      std::fprintf(stderr, "Missing or invalid value for %s\n", key.c_str());
      return false;
    }
  }
  argv[write] = nullptr;
  *argc = write;
  if (o.step_frames && o.snapshot.empty())
  {
    std::fprintf(stderr, "--qa-step-frames needs --qa-load-snapshot <file.qasnap>\n");
    return false;
  }
  if (!o.snapshot.empty())
  {
    // A snapshot replay is short, so every frame is exported in full by default.
    o.geom = true;
    o.png_every = o.png_every ? o.png_every : 1;
    draws_flag = true;
  }
  if ((draws_flag || o.geom) && o.draws_every == 0)
    o.draws_every = 1;
  s_enabled = !o.dir.empty();
  if (any_qa && !s_enabled)
  {
    std::fprintf(stderr, "--qa-* options need --qa-export <dir>\n");
    return false;
  }
  return true;
}

bool Enabled()
{
  return s_enabled;
}

bool Replaying()
{
  return !Detail::S().opt.snapshot.empty();
}

const Options& GetOptions()
{
  return Detail::S().opt;
}

void ApplyConfig()
{
  // One emulation thread runs CPU, GPU FIFO, DSP and VI, so every export is in guest order.
  Config::SetCurrent(Config::MAIN_CPU_THREAD, false);
  Config::SetCurrent(Config::MAIN_DSP_THREAD, false);
  Config::SetCurrent(Config::MAIN_AUDIO_BACKEND, std::string(BACKEND_NULLSOUND));
  Config::SetCurrent(Config::MAIN_EMULATION_SPEED, 0.0f);
  Config::SetCurrent(Config::MAIN_USE_PANIC_HANDLERS, false);
  Config::SetCurrent(Config::MAIN_CUSTOM_RTC_ENABLE, true);
  Config::SetCurrent(Config::MAIN_CUSTOM_RTC_VALUE,
                     static_cast<u32>(Detail::S().snapshot.rtc_seed));
  Config::SetCurrent(Config::GFX_EFB_SCALE, 1);
  // Maximum accuracy, no speed shortcuts. The oracle trades speed for the real hardware's result:
  // interpreter CPU with the accurate cache, MMU, FPRF and NaN handling, DSP LLE interpreter,
  // no idle-skip, no fastmem, and every EFB/XFB copy reaches RAM at the time the game made it.
  Config::SetCurrent(Config::MAIN_CPU_CORE, PowerPC::CPUCore::Interpreter);
  Config::SetCurrent(Config::MAIN_ACCURATE_CPU_CACHE, true);
  Config::SetCurrent(Config::MAIN_MMU, true);
  Config::SetCurrent(Config::MAIN_FPRF, true);
  Config::SetCurrent(Config::MAIN_ACCURATE_NANS, true);
  Config::SetCurrent(Config::MAIN_FASTMEM, false);
  Config::SetCurrent(Config::MAIN_SYNC_ON_SKIP_IDLE, false);
  // DSP LLE needs the DSP ROM and coefficient dumps in Sys/GC beside the executable.
  if (File::Exists(File::GetSysDirectory() + "GC/dsp_rom.bin") &&
      File::Exists(File::GetSysDirectory() + "GC/dsp_coef.bin"))
  {
    Config::SetCurrent(Config::MAIN_DSP_HLE, false);
    Config::SetCurrent(Config::MAIN_DSP_JIT, false);
  }
  else
  {
    Config::SetCurrent(Config::MAIN_DSP_HLE, true);
    std::fprintf(stderr, "qa: Sys/GC/dsp_rom.bin or dsp_coef.bin missing, using DSP HLE\n");
  }
  Config::SetCurrent(Config::MAIN_FAST_DISC_SPEED, false);
  Config::SetCurrent(Config::MAIN_LOW_DCBZ_HACK, false);
  Config::SetCurrent(Config::GFX_HACK_EFB_ACCESS_ENABLE, true);
  Config::SetCurrent(Config::GFX_HACK_BBOX_ENABLE, true);
  Config::SetCurrent(Config::GFX_HACK_SKIP_EFB_COPY_TO_RAM, false);
  Config::SetCurrent(Config::GFX_HACK_SKIP_XFB_COPY_TO_RAM, false);
  Config::SetCurrent(Config::GFX_HACK_DEFER_EFB_COPIES, false);
  Config::SetCurrent(Config::GFX_HACK_EFB_EMULATE_FORMAT_CHANGES, true);
  Config::SetCurrent(Config::GFX_HACK_FAST_TEXTURE_SAMPLING, false);
  Config::SetCurrent(Config::GFX_HACK_VERTEX_ROUNDING, false);
  Config::SetCurrent(Config::GFX_HACK_EARLY_XFB_OUTPUT, false);
  // Present every field so frame PNGs exist for every requested vblank.
  Config::SetCurrent(Config::GFX_HACK_SKIP_DUPLICATE_XFBS, false);
  Config::SetCurrent(Config::GFX_FRAME_DUMPS_RESOLUTION_TYPE,
                     FrameDumpResolutionType::XFBRawResolution);
  Common::SetEnableAlert(false);
  if (Replaying())
  {
    Config::SetCurrent(Config::MAIN_FIFOPLAYER_LOOP_REPLAY, false);
    Config::SetCurrent(Config::MAIN_FIFOPLAYER_EARLY_MEMORY_UPDATES, false);
    // Present at each XFB copy, so a frame's PNG belongs to the FIFO frame that drew it
    // instead of to whichever VI field happens to scan it out.
    Config::SetCurrent(Config::GFX_HACK_IMMEDIATE_XFB, true);
    Config::SetCurrent(Config::GFX_HACK_CAP_IMMEDIATE_XFB, false);
  }

  if (const uint32_t seconds = Detail::S().opt.timeout_s)
  {
    std::thread([seconds] {
      std::this_thread::sleep_for(std::chrono::seconds(seconds));
      std::fprintf(stderr, "qa-timeout: %u s elapsed, exiting with 124\n", seconds);
      std::fflush(stderr);
      RemoveSnapshotTemp();
      std::_Exit(124);
    }).detach();
  }
}
}  // namespace QaExport
