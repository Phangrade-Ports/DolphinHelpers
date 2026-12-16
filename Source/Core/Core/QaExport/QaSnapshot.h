// Copyright 2026 Phangrade contributors
// SPDX-License-Identifier: GPL-2.0-or-later

// qa_snapshot_v1 (.qasnap) loading for GameCube TIER_GPUPACK snapshots: a sealed container
// whose FIFO chunk is a Dolphin .dff, replayed by FifoPlayer. One .dff frame is one QA vblank,
// numbered 1..K, where K covers guest vblanks base_vblank+1 .. base_vblank+K.

#pragma once

#include <string>

namespace QaExport
{
// Verifies the snapshot given by --qa-load-snapshot and unpacks its .dff into the export
// directory. Sets the frame count to step. Prints the reason and returns false on any fault.
bool LoadSnapshot(std::string* dff_path);
// Deletes the unpacked .dff. Safe to call at any time.
void RemoveSnapshotTemp();
}  // namespace QaExport
