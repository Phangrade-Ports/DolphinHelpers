// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <atomic>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

#include "Common/CommonTypes.h"
#include "Common/IOFile.h"
#include "Core/QaExport/QaExport.h"
#include "Core/QaExport/qa_export_common.h"

namespace QaExport::Detail
{
struct AudioState
{
  std::mutex lock;
  std::unique_ptr<File::IOFile> pcm, wav, stream;
  u32 rate = 0, current_rate = 0;
  u64 frames = 0, stream_frames = 0;
  std::vector<s16> vblank_pcm;
  std::string rate_changes;  // JSON objects, comma separated
};

struct SnapshotInfo
{
  u32 qa_base_vblank = 0;  // guest vblank T; exported vblank N is guest vblank T + N
  u32 frame_span = 0, fifo_frames = 0;
  u64 rtc_seed = 946684800;
  std::string game_id, sha256, temp_dff;
};

struct Session
{
  Options opt;
  bool begun = false, closed = false, reached_stop = false;
  u32 vblank = 0;  // completed vblanks
  u32 first_digest = 0, last_digest = 0, last_png = 0;
  std::unique_ptr<File::IOFile> digests, draws, ram_jsonl;
  std::string media_name, game_id;
  bool wii = false;
  u64 cpu_hz = 0;
  double vblank_hz = 0;
  u32 mem1_size = 0, mem2_size = 0;
  std::atomic<u64> dropped{0};
  AudioState audio;
  SnapshotInfo snapshot;
};

Session& S();
std::string Hex64(u64 value);  // quoted JSON string "0x%016x"
std::string Hex32(u32 value);  // quoted JSON string "0x%08x"
std::string JsonString(const std::string& text);
std::string OutPath(const std::string& name);
std::unique_ptr<File::IOFile> OpenOut(const std::string& name, const char* mode = "wb");
bool WriteText(File::IOFile* file, const std::string& text);

// QaRam.cpp
std::string CpuDigests(Core::System& system);
std::string RamVBlank(Core::System& system, u32 vblank);
void RamClose();
std::string RamRegionsJson(bool extra);

// QaAudio.cpp
void AudioOpen();
std::string AudioVBlank();
void AudioClose();

// VideoCommon/QaExport
void GxVBlank(u32 vblank);
void GxClose();
void PassEfbCopy(bool to_xfb, u32 dest, int left, int top, int right, int bottom, bool clear);
void PassBeforeDraw(u32 vblank, u32 blend_hex, bool blend_enable);
void PassAfterDraw();
void DrawsFrameEnd();  // replayed frames only
void DrawsClose();

// VideoCommon/QaExport/QaGeom.cpp
void ClipPosition(const float pos[3], u32 matrix_row, float out[4]);
void GeomOpen();
void GeomDrawBegin();
void GeomVertex(const float pos[3], const float clip[4], u32 matrix_row, const u8* vertex,
                const PortableVertexDeclaration& decl);
void GeomDrawEnd(u32 vblank, u32 draw_n, int primitive);
void GeomFrameEnd(bool keep);
void GeomClose();
}  // namespace QaExport::Detail
