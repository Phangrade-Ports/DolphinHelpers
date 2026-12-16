// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include "Core/QaExport/QaSnapshot.h"

#include <array>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include <fmt/format.h>
#include <lz4.h>
#include <mbedtls/sha256.h>
#include <picojson.h>

#ifdef _WIN32
#include <windows.h>
#include <compressapi.h>
#include <process.h>
#pragma comment(lib, "Cabinet.lib")
#else
#include <unistd.h>
#endif

#include "Common/FileUtil.h"
#include "Common/IOFile.h"
#include "Core/QaExport/QaState.h"

namespace QaExport
{
namespace
{
constexpr u64 MAX_BYTES = 1ull << 30;
constexpr u16 CONSOLE_GC = 2;
constexpr u16 TIER_GPUPACK = 2;
constexpr u32 DFF_MAGIC = 0x0d01f1f0;
constexpr size_t DFF_HEADER_BYTES = 128;

#pragma pack(push, 1)
struct SnapHeader
{
  char magic[8];
  u32 version;
  u16 console_id, tier;
  u32 base_vblank, frame_span;
  u64 rtc_unix_sec;
  u32 chunk_count, flags;
  u64 total_bytes, reserved[2];
};
struct SnapChunk
{
  char tag[8];
  u32 sub_version;
  u16 compression, region_id;
  u64 file_offset;
  u32 stored_bytes, raw_bytes;
};
#pragma pack(pop)
static_assert(sizeof(SnapHeader) == 64 && sizeof(SnapChunk) == 32);

bool Fail(const std::string& why)
{
  std::fprintf(stderr, "qa-snapshot: rejected: %s\n", why.c_str());
  return false;
}

bool Decompress(const SnapChunk& chunk, const u8* src, std::vector<u8>* out)
{
  out->resize(chunk.raw_bytes);
  switch (chunk.compression)
  {
  case 0:
    if (chunk.stored_bytes != chunk.raw_bytes)
      return false;
    std::memcpy(out->data(), src, chunk.raw_bytes);
    return true;
  case 1:  // Raw LZ4 block.
    return LZ4_decompress_safe(reinterpret_cast<const char*>(src),
                               reinterpret_cast<char*>(out->data()),
                               static_cast<int>(chunk.stored_bytes),
                               static_cast<int>(chunk.raw_bytes)) ==
           static_cast<int>(chunk.raw_bytes);
#ifdef _WIN32
  case 2:
  {
    DECOMPRESSOR_HANDLE decoder;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS, nullptr, &decoder))
      return false;
    SIZE_T written = 0;
    const bool ok = ::Decompress(decoder, src, chunk.stored_bytes, out->data(), out->size(),
                                 &written) != FALSE;
    CloseDecompressor(decoder);
    return ok && written == chunk.raw_bytes;
  }
#endif
  default:
    return false;
  }
}

// Verifies the header, the SHA-256 seal and the directory, then returns META and FIFO.
bool ReadContainer(const std::string& path, SnapHeader* header, std::vector<u8>* meta,
                   std::vector<u8>* fifo)
{
  File::IOFile file(path, "rb");
  if (!file.IsOpen())
    return Fail("cannot open " + path);
  const u64 size = file.GetSize();
  if (size < sizeof(SnapHeader) + sizeof(SnapChunk) + 32 || size > MAX_BYTES)
    return Fail(fmt::format("file size {} is out of range", size));
  std::vector<u8> data(static_cast<size_t>(size));
  if (!file.ReadBytes(data.data(), data.size()))
    return Fail("short read");

  SnapHeader& h = *header;
  std::memcpy(&h, data.data(), sizeof(h));
  if (std::memcmp(h.magic, "QASNAP01", 8) != 0)
    return Fail("bad magic, expected QASNAP01");
  const size_t body = data.size() - 32;
  std::array<u8, 32> digest{};
  if (mbedtls_sha256_ret(data.data(), body, digest.data(), 0) != 0 ||
      std::memcmp(digest.data(), data.data() + body, 32) != 0)
  {
    return Fail("SHA-256 mismatch: the file is damaged or was changed");
  }
  std::string hex;
  for (const u8 b : digest)
    hex += fmt::format("{:02x}", b);
  Detail::S().snapshot.sha256 = hex;

  if (h.version != 1)
    return Fail(fmt::format("version {}, expected 1", u32(h.version)));
  if (h.console_id != CONSOLE_GC)
    return Fail(fmt::format("console_id {}, expected 2 (GameCube)", u16(h.console_id)));
  if (h.tier != TIER_GPUPACK)
    return Fail(fmt::format("tier {}, expected 2 (GPUPACK)", u16(h.tier)));
  if (h.total_bytes != size)
    return Fail("total_bytes does not match the file size");
  const u64 directory_end = sizeof(SnapHeader) + u64(h.chunk_count) * sizeof(SnapChunk);
  if (h.chunk_count == 0 || h.chunk_count > 4096 || directory_end > body)
    return Fail("bad chunk_count");

  for (u32 i = 0; i < h.chunk_count; ++i)
  {
    SnapChunk c;
    std::memcpy(&c, data.data() + sizeof(SnapHeader) + i * sizeof(SnapChunk), sizeof(c));
    const std::string tag(c.tag, strnlen(c.tag, sizeof(c.tag)));
    if (c.file_offset % 16 != 0 || c.file_offset < directory_end || c.file_offset > body ||
        c.stored_bytes > body - c.file_offset || c.raw_bytes > MAX_BYTES)
    {
      return Fail("chunk " + tag + " lies outside the file");
    }
    std::vector<u8>* out = tag == "META" ? meta : tag == "FIFO" ? fifo : nullptr;
    if (!out)
      continue;
    if (c.sub_version != 1 || !out->empty() || c.raw_bytes == 0)
      return Fail("chunk " + tag + " is repeated, empty or of an unknown version");
    if (!Decompress(c, data.data() + c.file_offset, out))
      return Fail("chunk " + tag + " does not decompress");
  }
  if (meta->empty() || fifo->empty())
    return Fail("missing META or FIFO chunk");
  return true;
}

// Reads an optional non-negative integer member.
bool Number(const picojson::object& meta, const char* key, u64* out)
{
  const auto it = meta.find(key);
  if (it == meta.end() || !it->second.is<double>() || it->second.get<double>() < 0)
    return false;
  *out = static_cast<u64>(it->second.get<double>());
  return true;
}

bool ParseMeta(const SnapHeader& h, const std::vector<u8>& bytes)
{
  picojson::value root;
  const std::string text(bytes.begin(), bytes.end());
  const std::string error = picojson::parse(root, text);
  if (!error.empty() || !root.is<picojson::object>())
    return Fail("META is not a JSON object");
  const auto& meta = root.get<picojson::object>();
  const auto text_of = [&](const char* key) {
    const auto it = meta.find(key);
    return it != meta.end() && it->second.is<std::string>() ? it->second.get<std::string>() :
                                                              std::string();
  };
  if (text_of("schema") != "phangrade.qa_snapshot.v1")
    return Fail("META schema is not phangrade.qa_snapshot.v1");

  Detail::SnapshotInfo& snap = Detail::S().snapshot;
  u64 value = 0;
  if (!Number(meta, "base_vblank", &value) || value != h.base_vblank)
    return Fail("META base_vblank is missing or differs from the header");
  snap.qa_base_vblank = h.base_vblank;
  if (Number(meta, "frame_span", &value) && value != h.frame_span)
    return Fail("META frame_span differs from the header");
  snap.frame_span = h.frame_span;
  snap.rtc_seed = Number(meta, "rtc_seed", &value) ? value : u64(h.rtc_unix_sec);
  snap.game_id = text_of("game_id");
  return true;
}

// Frame count of a .dff, or 0 after printing why FifoPlayer could not replay it.
u32 DffFrames(const std::vector<u8>& dff)
{
  const auto u32_at = [&](size_t offset) {
    u32 v = 0;
    std::memcpy(&v, dff.data() + offset, sizeof(v));
    return v;
  };
  if (dff.size() < DFF_HEADER_BYTES || u32_at(0) != DFF_MAGIC)
  {
    Fail("FIFO chunk is not a Dolphin .dff");
    return 0;
  }
  constexpr size_t VERSION = 4, FRAME_COUNT = 68, FLAGS = 72, MEM1_SIZE = 88;
  const u32 frames = u32_at(FRAME_COUNT);
  if (frames == 0 || frames > 3600 || (u32_at(FLAGS) & 1) ||
      (u32_at(VERSION) >= 5 && u32_at(MEM1_SIZE) == 0))
  {
    Fail("the .dff has no frames, is a Wii log, or has no MEM1 size");
    return 0;
  }
  return frames;
}
}  // namespace

bool LoadSnapshot(std::string* dff_path)
{
  Detail::Session& s = Detail::S();
  SnapHeader header{};
  std::vector<u8> meta, fifo;
  if (!ReadContainer(s.opt.snapshot, &header, &meta, &fifo) || !ParseMeta(header, meta))
    return false;
  const u32 frames = DffFrames(fifo);
  if (!frames)
    return false;

  u32 step = s.opt.step_frames;
  if (!step)
    step = s.opt.max_vblanks ? s.opt.max_vblanks : header.frame_span ? header.frame_span : frames;
  if (step > frames)
    return Fail(fmt::format("cannot step {} frames, the .dff holds {}", step, frames));
  if (s.opt.pass_frame > step)
    return Fail(fmt::format("--qa-pass-dump-frame {} is past the {} stepped frames",
                            s.opt.pass_frame, step));
  s.opt.max_vblanks = step;
  s.snapshot.fifo_frames = frames;

  if (!File::CreateFullPath(s.opt.dir + "/") && !File::IsDirectory(s.opt.dir))
    return Fail("cannot create " + s.opt.dir);
#ifdef _WIN32
  const int pid = _getpid();
#else
  const int pid = getpid();
#endif
  s.snapshot.temp_dff = fmt::format("{}/qasnap_fifo_{}.dff", s.opt.dir, pid);
  File::IOFile out(s.snapshot.temp_dff, "wb");
  if (!out.IsOpen() || !out.WriteBytes(fifo.data(), fifo.size()) || !out.Close())
    return Fail("cannot write " + s.snapshot.temp_dff);
  *dff_path = s.snapshot.temp_dff;
  std::fprintf(stderr, "qa-snapshot: base vblank %u, stepping %u of %u frames\n",
               s.snapshot.qa_base_vblank, step, frames);
  return true;
}

void RemoveSnapshotTemp()
{
  std::string& path = Detail::S().snapshot.temp_dff;
  if (!path.empty())
    File::Delete(path, File::IfAbsentBehavior::NoConsoleWarning);
  path.clear();
}
}  // namespace QaExport
