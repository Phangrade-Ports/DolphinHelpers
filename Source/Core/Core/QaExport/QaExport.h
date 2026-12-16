// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// Reference-data export (phangrade.emu_export.v1) for headless QA runs.
// Every hook is guarded by g_active or g_gx, which stay false unless --qa-export is given.

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace Core
{
class System;
}
struct PortableVertexDeclaration;

namespace QaExport
{
struct Options
{
  std::string dir;
  uint32_t max_vblanks = 0;  // --qa-vblanks / --qa-max-frames: stop after this vblank
  uint32_t png_every = 0;    // --qa-png-every: frames/frame_NNNNNN.png every N vblanks
  uint32_t draws_every = 0;  // --qa-draws [--qa-draws-every N]: one whole rendered frame
                             // (XFB copy to XFB copy) starting on or after every N vblanks
  uint32_t pass_frame = 0;   // --qa-pass-dump-frame: first rendered frame finishing after vblank N
  uint32_t timeout_s = 0;    // --qa-timeout: hard watchdog, exit code 124
  bool ram = false;          // --qa-ram-deltas
  bool audio = false;        // --qa-audio
  bool geom = false;         // --qa-geom: bones_or_verts.bin for the recorded draws
  std::string snapshot;      // --qa-load-snapshot: replay a .qasnap (QaSnapshot.h)
  uint32_t step_frames = 0;  // --qa-step-frames: snapshot frames to replay
};

extern bool g_active;  // session open, stop vblank not reached
extern bool g_gx;      // draw or pass instrumentation requested

// Removes --qa-* arguments from argv. Prints the problem and returns false on a bad option.
bool ParseArgs(int* argc, char** argv);
bool Enabled();
bool Replaying();  // a snapshot's FIFO frames are the vblank clock, not the VI
const Options& GetOptions();
// Forces single-thread deterministic settings. Call after UICommon::Init, before boot.
void ApplyConfig();
bool Begin(const std::string& media_path);
// Writes meta.json / manifest.json. Call after Core::Shutdown. Returns true if complete.
bool Finish();

uint32_t CurrentVBlank();  // 1-based vblank currently being emulated
void OnVBlank(Core::System& system);
// FifoPlayer, after each replayed frame. True when the last requested frame is done.
bool OnReplayFrame(Core::System& system);

// GX hooks, emulation thread.
bool DrawBegin(int primitive, int count, int vat);
void DrawVertices(const uint8_t* data, int count, const PortableVertexDeclaration& decl);
void DrawEnd();
void OnEfbCopy(bool to_xfb, uint32_t dest, int left, int top, int right, int bottom, bool clear);

// Frame PNGs through the frame dumper.
bool WantFramePng();
std::string TakeFramePngPath();
void NoteDropped();
}  // namespace QaExport
