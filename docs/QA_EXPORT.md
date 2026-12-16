# QA reference-data export (`phangrade.emu_export.v1`)

`DolphinNoGUI` can write a deterministic reference bundle for parity checks against a native
port. Without `--qa-export` none of this runs; every hook is a single false-flag check.

```
DolphinNoGUI -u <clean user dir> -e <disc> --qa-export <dir> --qa-vblanks 1800 \
  --qa-png-every 120 --qa-ram-deltas --qa-audio --qa-draws --qa-draws-every 300 \
  --qa-pass-dump-frame 1500 --qa-timeout 540
```

| Flag | Meaning |
|---|---|
| `--qa-export <dir>` (`--qa-export-dir`) | Turns export on. Forces the headless platform, one emulation thread (CPU, GPU FIFO, DSP), no audio device, unthrottled speed, native EFB scale, a fixed RTC (2000-01-01) clocked by guest time, and Dolphin's determinism mode. |
| `--qa-vblanks <N>` (`--qa-max-frames`, `--qa-stop-vblank`) | Stops cleanly at the end of guest vblank N (one VI field) and exits 0. |
| `--qa-png-every <N>` | `frames/frame_NNNNNN.png`: the displayed XFB at native resolution every N vblanks. |
| `--qa-draws` [`--qa-draws-every <N>`] | `draws.jsonl`: every GX primitive command of one whole rendered frame (XFB copy to XFB copy) starting on or after every N vblanks. |
| `--qa-pass-dump-frame <N>` | `passes/frame_NNNNNN/`: EFB snapshots of the first whole frame after vblank N. |
| `--qa-ram-deltas` | `ram4k_pages.bin` + `ram_deltas.jsonl`: FNV-1a hashes of 4 KB MEM1 pages per vblank (MEM2 in `ram4k_pages_mem2.bin` on Wii). |
| `--qa-audio` | `audio.wav`, `audio.pcm`, `audio.json`: AI DMA samples as the DSP pushes them, before resampling. DVD streaming audio goes to `audio_stream.pcm`. |
| `--qa-timeout <S>` | Watchdog: exits 124 after S seconds. |
| `--qa-headless` | Accepted for the shared CLI; export runs are always headless. |

Use a fresh `-u` user directory for every run: a memory card left by an earlier run changes
what the game does.

## Bundle

- `meta.json` (also written as `manifest.json`): schema, console, clocks, memory regions, enabled
  streams, captured vblanks, `audio_total_frames`, `dropped_events`. Only the disc's file name is
  recorded. `complete` is true only when the stop vblank was reached or the run ended normally.
- `vblank_digests.jsonl`: per vblank `emu_tick`, `pc`, `cpu_digest` (GPRs, PC, MSR, CR, XER, LR,
  CTR), `fpu_simd_digest` (paired singles as raw bits, FPSCR, GQR0-7), plus `ram4k` and `audio`
  records indexing the binary streams.
- `draws.jsonl`: per draw the primitive, vertex count, VAT, TEV / pixel shader / vertex shader
  hashes, blend, depth and alpha-test state, bound texture maps (address, size, format, mode),
  viewport and projection, model-space and EFB-pixel bounding boxes from a CPU XF pass, and
  NaN/Inf and behind-eye vertex counts. `owner_pc` is null: the FIFO is decoded after the CPU
  wrote it, so `ext.cpu_pc_at_decode` is only where the CPU was at decode time.
- `passes/frame_NNNNNN/passes.json` + `pass_XX.png`: snapshots at frame start, every EFB copy,
  every blend-mode change with draws since the last snapshot, and the XFB copy (at most 96), each
  with draws in the pass and pixels changed since the previous snapshot.

Hashes use `qa_export_common.h` (FNV-1a over little-endian 64-bit words). RAM bytes stay in guest
(big-endian) order. Compare two bundles with PortPipeline's `tools/qa/emu_parity_diff.py`.
