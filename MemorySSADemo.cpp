#include "llvm/IR/Function.h"
#include "llvm/IR/Instructions.h"
#include "llvm/IR/PassManager.h"
#include "llvm/Analysis/MemorySSA.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Passes/PassPlugin.h"
#include "llvm/Support/FileSystem.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/ADT/DenseMap.h"

using namespace llvm;

//===----------------------------------------------------------------------===//
// Helper: dump MemorySSA as a DOT graph
//   Output filename per function: <funcname>.mssa.dot
//   Example: for function `demo`, we write `demo.mssa.dot`
//===----------------------------------------------------------------------===//

static void dumpMemorySSADot(Function &F, MemorySSA &MSSA) {
  std::error_code EC;
  std::string Filename = (F.getName() + ".mssa.dot").str();

  raw_fd_ostream File(Filename, EC, sys::fs::OF_Text);
  if (EC) {
    errs() << "Could not open " << Filename << " for writing: " << EC.message()
           << "\n";
    return;
  }

  File << "digraph \"MSSA_" << F.getName() << "\" {\n";
  File << "  node [shape=box,fontname=\"Courier\"];\n";

  SmallVector<MemoryAccess *, 32> AllAccesses;

  for (auto &BB : F) {
    if (auto *MA = MSSA.getMemoryAccess(&BB))
      AllAccesses.push_back(MA);

    for (auto &I : BB) {
      if (auto *MA = MSSA.getMemoryAccess(&I))
        AllAccesses.push_back(MA);
    }
  }

  // Emit nodes
  for (MemoryAccess *MA : AllAccesses) {
    File << "  \"" << (const void *)MA << "\" [label=\"";
    std::string Tmp;
    raw_string_ostream TmpOS(Tmp);
    MA->print(TmpOS);
    TmpOS.flush();

    for (char C : Tmp) {
      if (C == '\"')
        File << "\\\"";
      else if (C == '\n')
        File << "\\l";
      else
        File << C;
    }
    File << "\"];\n";
  }

  // Emit edges (def-use)
  for (MemoryAccess *MA : AllAccesses) {
    if (auto *MD = dyn_cast<MemoryDef>(MA)) {
      MemoryAccess *Def = MD->getDefiningAccess();
      File << "  \"" << (const void *)Def << "\" -> \"" << (const void *)MD
           << "\";\n";
    } else if (auto *MU = dyn_cast<MemoryUse>(MA)) {
      MemoryAccess *Def = MU->getDefiningAccess();
      File << "  \"" << (const void *)Def << "\" -> \"" << (const void *)MU
           << "\" [style=dashed];\n";
    } else if (auto *MPhi = dyn_cast<MemoryPhi>(MA)) {
      for (unsigned i = 0; i < MPhi->getNumIncomingValues(); ++i) {
        MemoryAccess *Incoming = MPhi->getIncomingValue(i);
        File << "  \"" << (const void *)Incoming << "\" -> \""
             << (const void *)MPhi << "\" [color=blue];\n";
      }
    }
  }

  File << "}\n";
}

//===----------------------------------------------------------------------===//
// MemorySSA demo pass: prints MemorySSA and dumps DOT graph
//   opt -load-pass-plugin=./libMemorySSADemo.dylib \
//       -passes=memssa-demo file.ll -disable-output
//===----------------------------------------------------------------------===//

struct MemorySSADemoPass : PassInfoMixin<MemorySSADemoPass> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM) {
    auto &MSSAResult = AM.getResult<MemorySSAAnalysis>(F);
    auto &MSSA = MSSAResult.getMSSA();

    errs() << "Analyzing function: " << F.getName() << "\n";

    for (auto &BB : F) {
      errs() << "BasicBlock: " << BB.getName() << "\n";

      if (auto *Phi = MSSA.getMemoryAccess(&BB)) {
        if (auto *MPhi = dyn_cast<MemoryPhi>(Phi)) {
          errs() << "  MemoryPhi for block " << BB.getName() << ":\n";
          for (unsigned i = 0; i < MPhi->getNumIncomingValues(); ++i) {
            auto *IncomingAcc = MPhi->getIncomingValue(i);
            auto *Pred = MPhi->getIncomingBlock(i);
            errs() << "    from " << Pred->getName() << ": ";
            IncomingAcc->print(errs());
            errs() << "\n";
          }
        }
      }

      for (auto &I : BB) {
        if (auto *MA = MSSA.getMemoryAccess(&I)) {
          errs() << "  ";
          MA->print(errs());
          errs() << "\n";
        }
      }
    }

    // NEW: also dump DOT file
    dumpMemorySSADot(F, MSSA);

    return PreservedAnalyses::all();
  }
};

//===----------------------------------------------------------------------===//
// Intraprocedural Dead Store Elimination (simple, per basic-block)
//   Backward scan in each basic block:
//   - Track, for each pointer Value*, if there is a later live store.
//   - If we see an earlier store to the same pointer and no intervening load,
//     that earlier store is dead.
//===----------------------------------------------------------------------===//

struct DeadStoreElimPass : PassInfoMixin<DeadStoreElimPass> {
  PreservedAnalyses run(Function &F, FunctionAnalysisManager &AM) {
    bool Changed = false;

    for (BasicBlock &BB : F) {
      DenseMap<Value *, bool> HasLaterStoreForPtr;
      SmallVector<Instruction *, 8> ToErase;

      for (auto I = BB.rbegin(), E = BB.rend(); I != E; ++I) {
        Instruction &Inst = *I;

        if (auto *SI = dyn_cast<StoreInst>(&Inst)) {
          if (SI->isVolatile())
            continue;

          Value *Ptr = SI->getPointerOperand();
          if (HasLaterStoreForPtr.lookup(Ptr)) {
            ToErase.push_back(SI);
          } else {
            HasLaterStoreForPtr[Ptr] = true;
          }
          continue;
        }

        if (auto *LI = dyn_cast<LoadInst>(&Inst)) {
          Value *Ptr = LI->getPointerOperand();
          HasLaterStoreForPtr.erase(Ptr);
          continue;
        }

        if (Inst.mayWriteToMemory() || Inst.mayReadFromMemory()) {
          HasLaterStoreForPtr.clear();
        }
      }

      if (!ToErase.empty()) {
        Changed = true;
        for (Instruction *Dead : ToErase) {
          errs() << "DSE: removing dead store: ";
          Dead->print(errs());
          errs() << "\n";
          Dead->eraseFromParent();
        }
      }
    }

    return Changed ? PreservedAnalyses::none() : PreservedAnalyses::all();
  }
};

//===----------------------------------------------------------------------===//
// Pass plugin registration
//   - "memssa-demo"  -> MemorySSADemoPass
//   - "dead-store"   -> DeadStoreElimPass
//===----------------------------------------------------------------------===//

extern "C" LLVM_ATTRIBUTE_WEAK ::llvm::PassPluginLibraryInfo
llvmGetPassPluginInfo() {
  return {LLVM_PLUGIN_API_VERSION, "MemorySSADemoPass", "v1.0",
          [](PassBuilder &PB) {
            PB.registerAnalysisRegistrationCallback(
                [](FunctionAnalysisManager &FAM) {
                  FAM.registerPass([] { return MemorySSAAnalysis(); });
                });

            PB.registerPipelineParsingCallback(
                [](StringRef Name, FunctionPassManager &FPM,
                   ArrayRef<PassBuilder::PipelineElement>) {
                  if (Name == "memssa-demo") {
                    FPM.addPass(MemorySSADemoPass());
                    return true;
                  }
                  if (Name == "dead-store") {
                    FPM.addPass(DeadStoreElimPass());
                    return true;
                  }
                  return false;
                });
          }};
}

