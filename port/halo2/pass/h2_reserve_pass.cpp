/*
 * port/halo2/pass/h2_reserve_pass.cpp: LLVM module pass for HaloPad's AOT
 * Halo 2 arm64-32 guest build (Mac Catalyst + iOS, zero JIT).
 *
 * Unlike upstream port/macos/pass/guest_bias.cpp (which hardcodes GUEST_BIAS
 * 0x10000000000 and loads game.elf PROT_EXEC at runtime), this pass keeps the
 * arm64-32 guest unbiased and prepares it for scripts/halo2/translate.py:
 *   - reserves x27 (scratch) and x28 (dynamic 4 GiB-aligned guest base)
 *   - disables jump tables so every indirect branch targets a function entry
 *   - lowers memcpy/memmove/memset intrinsics to NoBuiltin calls to h2_memory.s
 *   - strips prefetch hints and empty optimizer barriers
 */
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/NoFolder.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h"
#include <string>

using namespace llvm;

namespace {
struct H2ReservePass : PassInfoMixin<H2ReservePass> {
    static void reserve_registers(Function &f) {
        if (f.isDeclaration())
            return;
        std::string features;
        if (f.hasFnAttribute("target-features"))
            features = f.getFnAttribute("target-features").getValueAsString().str();
        for (const char *feat : {"+reserve-x18", "+reserve-x27", "+reserve-x28"}) {
            if (features.find(feat) == std::string::npos) {
                if (!features.empty())
                    features += ",";
                features += feat;
            }
        }
        f.addFnAttr("target-features", features);
        f.addFnAttr("no-jump-tables", "true");
    }

    static void lower_mem_intrinsic(MemIntrinsic &at) {
        Module &m = *at.getModule();
        IRBuilder<NoFolder> b(&at);
        Type *pointer = b.getPtrTy(), *word = b.getInt32Ty();
        Value *size = b.CreateZExtOrTrunc(at.getLength(), word);
        const char *name = isa<MemSetInst>(at) ? "memset" : isa<MemMoveInst>(at) ? "memmove" : "memcpy";
        Value *second = isa<MemSetInst>(at) ? b.CreateZExt(cast<MemSetInst>(at).getValue(), word)
                                            : cast<MemTransferInst>(at).getRawSource();
        FunctionCallee fn = m.getOrInsertFunction(name, pointer, pointer, second->getType(), word);
        b.CreateCall(fn, {at.getRawDest(), second, size})->addFnAttr(Attribute::NoBuiltin);
        at.eraseFromParent();
    }

    static bool is_empty_barrier(const CallBase &call) {
        if (!cast<InlineAsm>(call.getCalledOperand())->getAsmString().empty() || !call.getType()->isVoidTy() ||
            call.arg_size() == 0)
            return false;
        for (const Value *a : call.args())
            if (!a->getType()->isPointerTy() || a != call.getArgOperand(0))
                return false;
        return true;
    }

    PreservedAnalyses run(Module &m, ModuleAnalysisManager &) {
        for (Function &f : m) {
            reserve_registers(f);
            for (BasicBlock &block : f) {
                for (Instruction &at : make_early_inc_range(block)) {
                    if (auto *mem = dyn_cast<MemIntrinsic>(&at)) {
                        lower_mem_intrinsic(*mem);
                    } else if (auto *call = dyn_cast<CallBase>(&at)) {
                        if (call->isInlineAsm()) {
                            if (is_empty_barrier(*call))
                                at.eraseFromParent();
                            continue;
                        }
                        if (auto *intrinsic = dyn_cast<IntrinsicInst>(call)) {
                            if (intrinsic->getIntrinsicID() == Intrinsic::prefetch)
                                at.eraseFromParent();
                            continue;
                        }
                        call->addFnAttr(Attribute::NoBuiltin);
                    }
                }
            }
        }
        return PreservedAnalyses::none();
    }

    static bool isRequired() { return true; }
};
} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {LLVM_PLUGIN_API_VERSION, "guest-bias", "1", [](PassBuilder &pb) {
        pb.registerPipelineParsingCallback(
            [](StringRef name, ModulePassManager &passes, ArrayRef<PassBuilder::PipelineElement>) {
                if (name != "guest-bias")
                    return false;
                passes.addPass(H2ReservePass());
                return true;
            });
    }};
}
