#ifndef TRYPILLIA_IR_OPTIMIZER_H
#define TRYPILLIA_IR_OPTIMIZER_H

#include "IR.h"

namespace trypillia::aot
{

// =============================================================
// IROptimizer — architecture-independent IR optimization pass
//
// Runs between IRLowering and the target backend (x64 / arm64):
//   1. Local constant propagation and folding (arithmetic, bitwise,
//      unary, and numeric comparisons within basic blocks).
//   2. Redundant self-move and jump-to-next elimination.
//   3. Nop compaction with label target remapping.
// =============================================================

class IROptimizer
{
  public:
    static void optimize(IRFunction &ir);
};

} // namespace trypillia::aot

#endif // TRYPILLIA_IR_OPTIMIZER_H
