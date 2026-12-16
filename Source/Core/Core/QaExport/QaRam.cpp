// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

#include <array>
#include <cstring>
#include <string>
#include <vector>

#include <fmt/format.h>

#include "Core/HW/Memmap.h"
#include "Core/PowerPC/PowerPC.h"
#include "Core/QaExport/QaState.h"
#include "Core/System.h"

namespace QaExport::Detail
{
namespace
{
// Full baselines are repeated so a reader can resynchronise without the whole stream.
constexpr u32 BASELINE_INTERVAL = 600;

struct Region
{
  u32 id = 0;
  const char* name = "";
  const char* file = "";
  u32 phys = 0, virt = 0, size = 0, baseline_vblank = 0;
  bool init = false;
  std::vector<u8> shadow;
  std::vector<u64> hash;
  u64 fold = 0, offset = 0;
  std::unique_ptr<File::IOFile> bin;
};

std::array<Region, 2>& Regions()
{
  static std::array<Region, 2> regions;
  return regions;
}

void AppendWords(std::vector<u8>* out, const void* data, size_t bytes)
{
  const u8* p = static_cast<const u8*>(data);
  out->insert(out->end(), p, p + bytes);
}

std::string ScanRegion(Region& r, const u8* ram, u32 size, u32 vblank)
{
  if (!r.init)
  {
    r.size = size;
    r.shadow.assign(size, 0);
    r.hash.assign(size / QA_PAGE_BYTES, 0);
    r.bin = OpenOut(r.file);
    if (r.bin)
    {
      qa_ram_begin(r.bin->GetHandle(), 1);
      r.offset = sizeof(QaRamHeader);
    }
  }
  const u32 pages = r.size / QA_PAGE_BYTES;
  std::vector<QaRamDelta> deltas;
  for (u32 p = 0; p < pages; ++p)
  {
    const u8* src = ram + static_cast<size_t>(p) * QA_PAGE_BYTES;
    u8* shadow = r.shadow.data() + static_cast<size_t>(p) * QA_PAGE_BYTES;
    if (r.init && std::memcmp(src, shadow, QA_PAGE_BYTES) == 0)
      continue;
    std::memcpy(shadow, src, QA_PAGE_BYTES);
    const u64 h = qa_fnv1a64(shadow, QA_PAGE_BYTES);
    if (r.init && h == r.hash[p])
      continue;
    r.fold ^= qa_page_fold(r.hash[p], p) ^ qa_page_fold(h, p);
    r.hash[p] = h;
    deltas.push_back(QaRamDelta{p, h});
  }
  const bool baseline = !r.init || vblank - r.baseline_vblank >= BASELINE_INTERVAL;
  if (baseline)
    r.baseline_vblank = vblank;
  r.init = true;
  QaRamPacket packet{vblank, static_cast<u16>(r.id), static_cast<u16>(baseline ? 0 : 1),
                     baseline ? pages : static_cast<u32>(deltas.size()), 0};
  const u64 offset = r.offset;
  const u64 bytes = sizeof(QaRamPacket) + static_cast<u64>(packet.entry_count) *
                                              (baseline ? sizeof(u64) : sizeof(QaRamDelta));
  if (!r.bin ||
      !qa_ram_write(r.bin->GetHandle(), packet, baseline ? (const void*)r.hash.data() :
                                                           (const void*)deltas.data()))
  {
    ++S().dropped;
  }
  r.offset += bytes;

  std::string list;
  for (const QaRamDelta& d : deltas)
  {
    list += fmt::format("{}[{},\"0x{:08x}\",\"0x{:016x}\"]", list.empty() ? "" : ",",
                        d.page_index, r.virt + d.page_index * QA_PAGE_BYTES, d.page_fnv1a64);
  }
  WriteText(S().ram_jsonl.get(),
            fmt::format("{{\"vblank\":{},\"region\":\"{}\",\"mode\":\"{}\",\"dirty_pages\":{},"
                        "\"xor_fold_digest\":{},\"pages\":[{}]}}\n",
                        vblank, r.name, baseline ? "baseline" : "delta", deltas.size(),
                        Hex64(r.fold), list));
  return fmt::format("{{\"region_id\":{},\"dirty_pages\":{},\"xor_fold_digest\":{},"
                     "\"bin_offset\":{},\"bin_bytes\":{}}}",
                     r.id, deltas.size(), Hex64(r.fold), offset, bytes);
}
}  // namespace

std::string CpuDigests(Core::System& system)
{
  const PowerPC::PowerPCState& st = system.GetPPCState();
  std::vector<u8> cpu, fpu;
  AppendWords(&cpu, st.gpr, sizeof(st.gpr));
  const u32 ctl[6] = {st.pc, st.msr.Hex, st.cr.Get(), st.GetXER().Hex, st.spr[SPR_LR],
                      st.spr[SPR_CTR]};
  AppendWords(&cpu, ctl, sizeof(ctl));
  for (const PowerPC::PairedSingle& ps : st.ps)
  {
    const u64 lanes[2] = {ps.PS0AsU64(), ps.PS1AsU64()};
    AppendWords(&fpu, lanes, sizeof(lanes));
  }
  u32 fctl[9] = {st.fpscr.Hex};
  for (u32 i = 0; i < 8; ++i)
    fctl[i + 1] = st.spr[SPR_GQR0 + i];
  AppendWords(&fpu, fctl, sizeof(fctl));
  return fmt::format(",\"pc\":{},\"cpu_digest\":{},\"fpu_simd_digest\":{}", Hex32(st.pc),
                     Hex64(qa_fnv1a64(cpu.data(), cpu.size())),
                     Hex64(qa_fnv1a64(fpu.data(), fpu.size())));
}

std::string RamVBlank(Core::System& system, u32 vblank)
{
  auto& memory = system.GetMemory();
  auto& regions = Regions();
  regions[0].id = 0, regions[0].name = "mem1", regions[0].file = "ram4k_pages.bin";
  regions[0].virt = 0x80000000;
  std::string out =
      ",\"ram4k\":" + ScanRegion(regions[0], memory.GetRAM(), memory.GetRamSizeReal(), vblank);
  if (system.IsWii() && memory.GetEXRAM())
  {
    // MEM2 has its own stream so ram4k_pages.bin keeps one packet per vblank.
    regions[1].id = 1, regions[1].name = "mem2", regions[1].file = "ram4k_pages_mem2.bin";
    regions[1].phys = 0x10000000, regions[1].virt = 0x90000000;
    out += ",\"ram4k_mem2\":" +
           ScanRegion(regions[1], memory.GetEXRAM(), memory.GetExRamSizeReal(), vblank);
  }
  return out;
}

void RamClose()
{
  for (Region& r : Regions())
  {
    r.bin.reset();
    r.shadow.clear();
    r.shadow.shrink_to_fit();
  }
  S().ram_jsonl.reset();
}

std::string RamRegionsJson(bool extra)
{
  const Session& s = S();
  const u32 size = extra ? s.mem2_size : s.mem1_size;
  if (!size || (extra && !s.opt.ram))
    return "";
  return fmt::format("{{\"region_id\": {}, \"name\": \"{}\", \"guest_phys_base\": \"0x{:08X}\", "
                     "\"guest_virt_base\": \"0x{:08X}\", \"size_bytes\": {}, "
                     "\"page_size_bytes\": 4096, \"page_count\": {}, \"ram_byte_order\": \"big\""
                     "{}}}",
                     extra ? 1 : 0, extra ? "mem2" : "mem1", extra ? 0x10000000 : 0,
                     extra ? 0x90000000 : 0x80000000, size, size / QA_PAGE_BYTES,
                     extra ? ", \"pages_file\": \"ram4k_pages_mem2.bin\"" : "");
}
}  // namespace QaExport::Detail
