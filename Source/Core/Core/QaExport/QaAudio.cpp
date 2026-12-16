// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <string>
#include <vector>

#include <fmt/format.h>

#include "AudioCommon/Mixer.h"
#include "Common/Swap.h"
#include "Core/QaExport/QaState.h"

namespace QaExport::Detail
{
namespace
{
// Called by Mixer::PushSamples / PushStreamingSamples on the emulation thread, before any
// resampling, volume fade or host audio device: guest-clocked big-endian R/L stereo.
void Tap(bool streaming, const s16* samples, std::size_t count, u32 rate_divisor)
{
  AudioState& a = S().audio;
  if (!g_active || count == 0)
    return;
  std::vector<s16> le(count * 2);
  for (std::size_t i = 0; i < count; ++i)
  {
    le[i * 2] = static_cast<s16>(Common::swap16(static_cast<u16>(samples[i * 2 + 1])));
    le[i * 2 + 1] = static_cast<s16>(Common::swap16(static_cast<u16>(samples[i * 2])));
  }
  const std::size_t bytes = le.size() * sizeof(s16);
  std::lock_guard lock(a.lock);
  if (streaming)
  {
    if (!a.stream)
      a.stream = OpenOut("audio_stream.pcm");
    if (!a.stream || !a.stream->WriteBytes(le.data(), bytes))
      ++S().dropped;
    a.stream_frames += count;
    return;
  }
  const u32 rate = rate_divisor ? static_cast<u32>(Mixer::FIXED_SAMPLE_RATE_DIVIDEND / rate_divisor) : 0;
  if (!a.rate)
    a.rate = rate;
  if (rate != a.current_rate)
  {
    a.rate_changes += fmt::format("{}{{\"frame\": {}, \"rate_hz\": {}}}",
                                  a.rate_changes.empty() ? "" : ", ", a.frames, rate);
    a.current_rate = rate;
  }
  if (!a.pcm || !a.wav || !a.pcm->WriteBytes(le.data(), bytes) || !a.wav->WriteBytes(le.data(), bytes))
    ++S().dropped;
  a.frames += count;
  a.vblank_pcm.insert(a.vblank_pcm.end(), le.begin(), le.end());
}
}  // namespace

void AudioOpen()
{
  AudioState& a = S().audio;
  a.pcm = OpenOut("audio.pcm");
  a.wav = OpenOut("audio.wav");
  if (a.wav)
    qa_wav_header(a.wav->GetHandle(), 32000, 0);
  Mixer::s_qa_tap = &Tap;
}

std::string AudioVBlank()
{
  AudioState& a = S().audio;
  std::lock_guard lock(a.lock);
  const std::string out = fmt::format(
      ",\"audio\":{{\"samples_this_vblank\":{},\"samples_total\":{},\"pcm_vblank_digest\":{},"
      "\"rate_hz\":{},\"stream_samples_total\":{}}}",
      a.vblank_pcm.size() / 2, a.frames,
      Hex64(qa_fnv1a64(a.vblank_pcm.data(), a.vblank_pcm.size() * sizeof(s16))), a.current_rate,
      a.stream_frames);
  a.vblank_pcm.clear();
  return out;
}

void AudioClose()
{
  AudioState& a = S().audio;
  if (!S().opt.audio)
    return;
  Mixer::s_qa_tap = nullptr;
  std::lock_guard lock(a.lock);
  const u32 rate = a.rate ? a.rate : 32000;
  if (a.wav && !qa_wav_header(a.wav->GetHandle(), rate, a.frames))
    ++S().dropped;
  a.wav.reset();
  a.pcm.reset();
  a.stream.reset();
  const std::string json = fmt::format(
      "{{\n  \"format\": \"s16le\",\n  \"channels\": 2,\n  \"channel_order\": [\"left\", "
      "\"right\"],\n  \"sample_rate_hz\": {},\n  \"frames\": {},\n  \"source\": \"AI DMA "
      "samples as pushed to the mixer by the DSP, before resampling or host output\",\n"
      "  \"pcm_file\": \"audio.pcm\",\n  \"wav_file\": \"audio.wav\",\n  \"rate_changes\": [{}],\n"
      "  \"stream_file\": {},\n  \"stream_frames\": {},\n  \"stream_sample_rate_hz\": 48000\n}}\n",
      rate, a.frames, a.rate_changes,
      a.stream_frames ? "\"audio_stream.pcm\"" : "null", a.stream_frames);
  WriteText(OpenOut("audio.json").get(), json);
}
}  // namespace QaExport::Detail
