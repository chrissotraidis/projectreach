/*
 * port/halo2/pass/h2_host_bias.cpp: dynamic-base LLVM pass for HaloPad's
 * Apple (Mac Catalyst + iOS) Halo 2 host C code.
 *
 * Adapted from upstream port/macos/pass/host_bias.cpp with three upgrades for
 * single-process Catalyst & iOS execution (zero JIT, zero mirror(), zero execv):
 *   1. Replaces the hardcoded GUEST_BIAS (0x10000000000) with a dynamic
 *      4 GiB-aligned base loaded from `extern uint64_t h2_guest_base;`.
 *   2. Resolves shared globals (shared.h) and game image variables (?g_*)
 *      dynamically against `h2_guest_base` instead of fixed constants.
 *   3. Routes indirect calls targeting guest addresses (< 4 GiB) through
 *      `_h2_dispatch_lookup` with callee-saved x28 switched to `h2_guest_base`,
 *      while keeping direct/host calls (MoltenVK, CoreAudio, FFmpeg) untouched.
 */
#include "llvm/ADT/DenseMap.h"
#include "llvm/ADT/DenseSet.h"
#include "llvm/ADT/SmallPtrSet.h"
#include "llvm/IR/IRBuilder.h"
#include "llvm/IR/InlineAsm.h"
#include "llvm/IR/IntrinsicInst.h"
#include "llvm/IR/MDBuilder.h"
#include "llvm/IR/NoFolder.h"
#include "llvm/IR/Verifier.h"
#include "llvm/Passes/PassBuilder.h"
#include "llvm/Plugins/PassPlugin.h"
#include "llvm/Support/raw_ostream.h"
#include "llvm/Transforms/Utils/ModuleUtils.h"
#include <algorithm>
#include <fstream>
#include <map>
#include <string>

using namespace llvm;

namespace {
constexpr uint64_t least_address = 0x10000;
constexpr uint64_t shared_slot_bytes = 0x1000;

struct H2HostBiasPass : PassInfoMixin<H2HostBiasPass> {
    static GlobalVariable *get_guest_base_global(Module &m) {
        if (GlobalVariable *g = m.getNamedGlobal("h2_guest_base"))
            return g;
        return new GlobalVariable(m, Type::getInt64Ty(m.getContext()), false,
                                  GlobalValue::ExternalLinkage, nullptr, "h2_guest_base");
    }

    static FunctionCallee get_dispatch_lookup(Module &m) {
        LLVMContext &ctx = m.getContext();
        return m.getOrInsertFunction("h2_dispatch_lookup",
                                     PointerType::getUnqual(ctx), Type::getInt32Ty(ctx));
    }

    static void reserve_x27_x28(Function &f) {
        if (f.isDeclaration())
            return;
        std::string features;
        if (f.hasFnAttribute("target-features"))
            features = f.getFnAttribute("target-features").getValueAsString().str();
        for (const char *feat : {"+reserve-x27", "+reserve-x28"}) {
            if (features.find(feat) == std::string::npos) {
                if (!features.empty())
                    features += ",";
                features += feat;
            }
        }
        f.addFnAttr("target-features", features);
    }

    /* Replace every use of a global symbol G with dynamic (h2_guest_base | guest_addr)
       inside each function that references G, reusing one h2_guest_base load per function
       and recording the created pointer in known_biased so Moved::of() never double-checks it. */
    static Value *get_fn_base(Function *fn, GlobalVariable *base_global, DenseMap<Function *, Value *> &fn_base) {
        Value *&base = fn_base[fn];
        if (!base) {
            IRBuilder<NoFolder> b(&fn->getEntryBlock(), fn->getEntryBlock().getFirstNonPHIOrDbgOrAlloca());
            base = b.CreateLoad(b.getInt64Ty(), base_global);
        }
        return base;
    }

    static void redirect_global_to_guest(Module &m, GlobalValue &g, uint64_t guest_addr,
                                         GlobalVariable *base_global,
                                         DenseMap<Function *, Value *> &fn_base,
                                         SmallPtrSetImpl<const Value *> &known_biased) {
        SmallVector<Use *, 16> uses;
        for (Use &u : g.uses())
            uses.push_back(&u);

        DenseMap<Function *, Value *> per_fn;
        for (Use *u : uses) {
            User *usr = u->getUser();
            if (auto *inst = dyn_cast<Instruction>(usr)) {
                Function *fn = inst->getFunction();
                Value *&cached = per_fn[fn];
                if (!cached) {
                    Value *base = get_fn_base(fn, base_global, fn_base);
                    IRBuilder<NoFolder> b(fn->getContext());
                    b.SetInsertPoint(*cast<Instruction>(base)->getInsertionPointAfterDef());
                    Value *addr = b.CreateOr(base, b.getInt64(guest_addr));
                    cached = b.CreateIntToPtr(addr, g.getType());
                    known_biased.insert(cached);
                }
                u->set(cached);
            } else if (auto *ce = dyn_cast<ConstantExpr>(usr)) {
                /* Unwrap constant expressions (e.g. GEP / bitcast of the global) into instructions. */
                SmallVector<Use *, 8> ce_uses;
                for (Use &cu : ce->uses())
                    ce_uses.push_back(&cu);
                for (Use *cu : ce_uses) {
                    if (auto *inst = dyn_cast<Instruction>(cu->getUser())) {
                        Function *fn = inst->getFunction();
                        Value *&cached = per_fn[fn];
                        if (!cached) {
                            Value *base = get_fn_base(fn, base_global, fn_base);
                            IRBuilder<NoFolder> b(fn->getContext());
                            b.SetInsertPoint(*cast<Instruction>(base)->getInsertionPointAfterDef());
                            Value *addr = b.CreateOr(base, b.getInt64(guest_addr));
                            cached = b.CreateIntToPtr(addr, g.getType());
                            known_biased.insert(cached);
                        }
                        Instruction *materialized = ce->getAsInstruction();
                        for (unsigned op = 0; op < materialized->getNumOperands(); ++op)
                            if (materialized->getOperand(op) == &g)
                                materialized->setOperand(op, cached);
                        materialized->insertBefore(inst->getIterator());
                        cu->set(materialized);
                    }
                }
            } else if (auto *ca = dyn_cast<Constant>(usr)) {
                /* GlobalVariable initializer / ConstantAggregate (e.g. port/library/startup.c fields[]):
                   store the 32-bit guest address directly; h2_host_bias adds h2_guest_base on every
                   access/memcpy at runtime. */
                (void)ca;
                Constant *raw_guest = ConstantExpr::getIntToPtr(
                    ConstantInt::get(Type::getInt64Ty(m.getContext()), guest_addr), g.getType());
                g.replaceAllUsesWith(raw_guest);
                break;
            }
        }
    }

    struct Moved {
        Function &f;
        GlobalVariable *base_global;
        const SmallPtrSetImpl<const Value *> &known_biased;
        const DenseSet<const GlobalVariable *> &host_globals;
        Value *base = nullptr;
        DenseMap<Value *, Value *> done{};

        Value *get_base() {
            if (!base) {
                IRBuilder<NoFolder> entry(&f.getEntryBlock(), f.getEntryBlock().getFirstInsertionPt());
                base = entry.CreateLoad(entry.getInt64Ty(), base_global);
            }
            return base;
        }

        static bool is_biased_allocator_call(const Value *v) {
            auto *call = dyn_cast<CallBase>(v);
            if (!call)
                return false;
            const Function *callee = dyn_cast<Function>(call->getCalledOperand()->stripPointerCasts());
            if (!callee)
                return false;
            StringRef n = callee->getName();
            return n == "port_mac_malloc" || n == "port_mac_calloc" || n == "port_mac_realloc" ||
                   n == "port_mac_strdup" || n == "window_alloc" || n == "window_pages" ||
                   n == "malloc" || n == "calloc" || n == "realloc" || n == "strdup" ||
                   n == "aligned_alloc" || n == "mmap";
        }

        static bool is_host_or_null_rec(const Value *v,
                                        const DenseSet<const GlobalVariable *> &host_globals,
                                        const SmallPtrSetImpl<const Value *> &known_biased,
                                        SmallPtrSetImpl<const Value *> &vis, unsigned depth) {
            if (!v || depth > 12)
                return false;
            if (!vis.insert(v).second)
                return true;
            if (isa<ConstantPointerNull>(v) || isa<UndefValue>(v) || isa<AllocaInst>(v) ||
                isa<GlobalValue>(v) || known_biased.count(v) || is_biased_allocator_call(v))
                return true;
            if (auto *ld = dyn_cast<LoadInst>(v)) {
                if (auto *gv = dyn_cast<GlobalVariable>(ld->getPointerOperand()))
                    return host_globals.count(gv) != 0;
                return false;
            }
            if (auto *op = dyn_cast<Operator>(v)) {
                if (op->getOpcode() == Instruction::GetElementPtr ||
                    op->getOpcode() == Instruction::BitCast)
                    return is_host_or_null_rec(op->getOperand(0), host_globals, known_biased, vis, depth + 1);
            }
            if (auto *sel = dyn_cast<SelectInst>(v))
                return is_host_or_null_rec(sel->getTrueValue(), host_globals, known_biased, vis, depth + 1) &&
                       is_host_or_null_rec(sel->getFalseValue(), host_globals, known_biased, vis, depth + 1);
            if (auto *phi = dyn_cast<PHINode>(v)) {
                if (phi->getNumIncomingValues() == 0)
                    return false;
                for (const Value *inc : phi->incoming_values())
                    if (!is_host_or_null_rec(inc, host_globals, known_biased, vis, depth + 1))
                        return false;
                return true;
            }
            return false;
        }

        bool is_known_host_root(const Value *pointer) const {
            const Value *root = pointer->stripInBoundsOffsets();
            if (isa<AllocaInst>(root) || isa<GlobalValue>(root) || known_biased.count(root) ||
                is_biased_allocator_call(root))
                return true;
            SmallPtrSet<const Value *, 16> vis;
            return is_host_or_null_rec(pointer, host_globals, known_biased, vis, 0);
        }

        static Value *translate_if_in_range(IRBuilder<NoFolder> &b, Value *base, Value *pointer, uint64_t least) {
            Value *value = b.CreatePtrToInt(pointer, b.getInt64Ty());
            Value *low = b.CreateICmpULT(b.CreateSub(value, b.getInt64(least)), b.getInt64(0x100000000ULL - least));
            Value *moved = b.CreateIntToPtr(b.CreateOr(value, base), pointer->getType());
            return b.CreateSelect(low, moved, pointer);
        }

        Value *of(Value *pointer) {
            auto found = done.find(pointer);
            if (found != done.end())
                return found->second;
            if (is_known_host_root(pointer))
                return done[pointer] = pointer;
            if (auto *gep = dyn_cast<GetElementPtrInst>(pointer)) {
                Value *orig_base = gep->getPointerOperand();
                Value *new_base = of(orig_base);
                if (new_base == orig_base)
                    return done[pointer] = pointer;
                auto *copy = cast<GetElementPtrInst>(gep->clone());
                copy->setNoWrapFlags(GEPNoWrapFlags::none());
                copy->insertAfter(gep->getIterator());
                copy->setOperand(0, new_base);
                return done[pointer] = copy;
            }
            if (auto *phi = dyn_cast<PHINode>(pointer)) {
                PHINode *copy = PHINode::Create(phi->getType(), phi->getNumIncomingValues(), "", phi->getIterator());
                done[pointer] = copy;
                for (unsigned i = 0; i < phi->getNumIncomingValues(); ++i)
                    copy->addIncoming(of(phi->getIncomingValue(i)), phi->getIncomingBlock(i));
                return copy;
            }
            if (auto *select = dyn_cast<SelectInst>(pointer)) {
                Value *yes = of(select->getTrueValue()), *no = of(select->getFalseValue());
                if (yes == select->getTrueValue() && no == select->getFalseValue())
                    return done[pointer] = pointer;
                IRBuilder<NoFolder> b(select);
                return done[pointer] = b.CreateSelect(select->getCondition(), yes, no);
            }
            Value *bval = get_base();
            IRBuilder<NoFolder> b(f.getContext());
            if (auto *at = dyn_cast<Instruction>(pointer)) {
                auto place = at->getInsertionPointAfterDef();
                if (!place)
                    report_fatal_error("h2-host-bias: a pointer with no one place after it");
                b.SetInsertPoint(*place);
                b.SetCurrentDebugLocation(at->getDebugLoc());
            } else {
                auto after_base = cast<Instruction>(bval)->getInsertionPointAfterDef();
                b.SetInsertPoint(*after_base);
            }
            return done[pointer] = translate_if_in_range(b, bval, pointer, 0);
        }
    };

    static bool is_default_pointer(Value *value) {
        Type *type = value->getType();
        return type->isPointerTy() && type->getPointerAddressSpace() == 0;
    }

    static void access(Moved &moved, Use &use) {
        Value *pointer = use.get();
        if (!is_default_pointer(pointer))
            return;
        use.set(moved.of(pointer));
    }

    static void operand(Moved &moved, Instruction &at, Use &use, uint64_t least) {
        Value *pointer = use.get();
        if (!is_default_pointer(pointer))
            return;
        if (least > 0 && isa<ConstantPointerNull>(pointer))
            return;
        if (moved.is_known_host_root(pointer))
            return;
        IRBuilder<NoFolder> b(&at);
        use.set(Moved::translate_if_in_range(b, moved.get_base(), pointer, least));
    }

    /* shared.h globals placed at SHARED_AT inside the dynamic 4 GiB guest window. */
    static void share(Module &m, GlobalVariable *base_global,
                      DenseMap<Function *, Value *> &fn_base,
                      SmallPtrSetImpl<const Value *> &known_biased) {
        static const char *const names[] = {
            "D3D__pDevice",
            "D3D__RenderState",
            "D3D__TextureState",
            "D3D__DirtyFlags",
            "D3DSIMPLERENDERSTATEENCODE",
            "?m_PushSegmentSize@CDevice@D3D@@2KA",
            "g_sound_processor_restart_count",
            "port_xdevice_gamepad",
            "port_xdevice_memory_unit",
            "port_xdevice_voice_headphone",
            "port_xdevice_voice_microphone",
        };
        constexpr uint64_t shared_at = 0x1f000000ULL;
        uint64_t at = shared_at;
        for (const char *name : names) {
            GlobalVariable *g = m.getNamedGlobal(name);
            if (!g)
                g = m.getNamedGlobal(std::string("\1") + name);
            if (g) {
                if (g->hasInitializer() && !g->getInitializer()->isNullValue()) {
                    Type *type = g->getValueType();
                    auto *start = new GlobalVariable(m, type, true, GlobalValue::PrivateLinkage, g->getInitializer());
                    Function *copy = Function::Create(FunctionType::get(Type::getVoidTy(m.getContext()), false),
                                                      GlobalValue::InternalLinkage, "h2_mac_share", m);
                    IRBuilder<> b(BasicBlock::Create(m.getContext(), "", copy));
                    Value *base = b.CreateLoad(b.getInt64Ty(), base_global);
                    Value *there = b.CreateIntToPtr(b.CreateOr(base, b.getInt64(at)), g->getType());
                    b.CreateMemCpy(there, MaybeAlign(16), start, MaybeAlign(),
                                   m.getDataLayout().getTypeAllocSize(type));
                    b.CreateRetVoid();
                    appendToGlobalCtors(m, copy, 200);
                }
                redirect_global_to_guest(m, *g, at, base_global, fn_base, known_biased);
                g->removeDeadConstantUsers();
                if (g->use_empty())
                    g->eraseFromParent();
            }
            at += shared_slot_bytes;
        }
    }

    static void reach(Module &m, GlobalVariable *base_global,
                      DenseMap<Function *, Value *> &fn_base,
                      SmallPtrSetImpl<const Value *> &known_biased) {
        const char *list = getenv("HALO2_HOST_IMAGE_VARIABLES");
        if (!list)
            return;
        std::ifstream file(list);
        std::map<std::string, uint64_t> at;
        std::string name;
        uint64_t address;
        while (file >> name >> address)
            at[name] = address;
        auto lookup = [&](GlobalValue &g, uint64_t &out) -> bool {
            std::string plain = g.getName().str();
            plain.erase(0, plain.find_first_not_of('\1'));
            std::replace(plain.begin(), plain.end(), '@', '~');
            auto found = at.find(plain);
            if (found == at.end())
                return false;
            out = found->second;
            return true;
        };
        for (GlobalVariable &g : make_early_inc_range(m.globals())) {
            bool use_image = g.isDeclaration() ? g.getName().contains("?g_") : g.hasWeakLinkage();
            if (!use_image)
                continue;
            uint64_t guest_addr = 0;
            if (lookup(g, guest_addr)) {
                redirect_global_to_guest(m, g, guest_addr, base_global, fn_base, known_biased);
                g.removeDeadConstantUsers();
                if (g.use_empty())
                    g.eraseFromParent();
            }
        }
        for (Function &fn : make_early_inc_range(m)) {
            if (fn.isDeclaration() || !fn.hasWeakLinkage())
                continue;
            uint64_t guest_addr = 0;
            if (lookup(fn, guest_addr)) {
                redirect_global_to_guest(m, fn, guest_addr, base_global, fn_base, known_biased);
                fn.removeDeadConstantUsers();
                if (fn.use_empty())
                    fn.eraseFromParent();
            }
        }
    }

    /* Defer constructors into __DATA,h2_first and __DATA,h2_ctors so they run only
       when Halo 2 is chosen (not at app launch when CE or PC is chosen!). */
    static void later(Module &m) {
        GlobalVariable *list = m.getNamedGlobal("llvm.global_ctors");
        if (!list || !list->hasInitializer())
            return;
        SmallVector<GlobalValue *, 8> kept;
        if (auto *entries = dyn_cast<ConstantArray>(list->getInitializer())) {
            for (Use &entry : entries->operands()) {
                auto *fields = cast<ConstantStruct>(entry.get());
                auto *call = dyn_cast<Function>(fields->getOperand(1)->stripPointerCasts());
                if (!call)
                    continue;
                auto *pointer = new GlobalVariable(m, call->getType(), false, GlobalValue::PrivateLinkage, call);
                pointer->setSection(call->getName().starts_with("h2_mac_share") ? "__DATA,h2_first"
                                                                                : "__DATA,h2_ctors");
                kept.push_back(pointer);
            }
        }
        list->eraseFromParent();
        appendToUsed(m, kept);
    }

    static void widths(Function &f) {
        if (f.isDeclaration() || f.hasLocalLinkage())
            return;
        for (Argument &a : f.args()) {
            a.removeAttr(Attribute::ZExt);
            a.removeAttr(Attribute::SExt);
        }
    }

    /* Rewrite an indirect call so that if its target pointer lies in either
       [least_address, 4 GiB) or [h2_guest_base + least_address, h2_guest_base + 4 GiB),
       we resolve the translated guest function via h2_dispatch_lookup and run it with x28 = h2_guest_base.
       Fast path (host function pointers like Vulkan vkCmd*, FFmpeg, CoreAudio): single range check +
       direct call with zero _h2_dispatch_lookup call and zero x28 save/restore overhead. */
    static void rewrite_indirect_call(Module &m, CallBase &call, Value *base) {
        auto *ci = dyn_cast<CallInst>(&call);
        if (!ci)
            return;
        IRBuilder<NoFolder> b(ci);
        Value *orig = ci->getCalledOperand();
        Value *as_int = b.CreatePtrToInt(orig, b.getInt64Ty());
        Value *hi = b.CreateAnd(as_int, b.getInt64(~0xFFFFFFFFULL));
        Value *hi_is_guest = b.CreateOr(b.CreateICmpEQ(hi, b.getInt64(0)), b.CreateICmpEQ(hi, base));
        Value *low32 = b.CreateAnd(as_int, b.getInt64(0xFFFFFFFFULL));
        Value *is_guest = b.CreateAnd(hi_is_guest, b.CreateICmpUGE(low32, b.getInt64(least_address)));

        /* Split block: cold guest branch resolves via _h2_dispatch_lookup + switches x28;
           hot host branch executes the original CallInst directly without touching x28. */
        BasicBlock *orig_bb = ci->getParent();
        BasicBlock *cont_bb = orig_bb->splitBasicBlock(ci->getIterator(), "icall.cont");
        /* Move ci out of cont_bb so host_bb and guest_bb each hold their own call. */
        BasicBlock *host_bb = BasicBlock::Create(m.getContext(), "icall.host", orig_bb->getParent(), cont_bb);
        BasicBlock *guest_bb = BasicBlock::Create(m.getContext(), "icall.guest", orig_bb->getParent(), cont_bb);

        /* Replace unconditional terminator at end of orig_bb with conditional branch. */
        orig_bb->getTerminator()->eraseFromParent();
        IRBuilder<NoFolder> br_b(orig_bb);
        BranchInst *br = br_b.CreateCondBr(is_guest, guest_bb, host_bb);
        /* Hint LLVM that host calls (Vulkan/FFmpeg/CoreAudio) are overwhelmingly hot. */
        MDBuilder mdb(m.getContext());
        br->setMetadata(LLVMContext::MD_prof, mdb.createBranchWeights(1, 1000));

        /* Clone call for cold guest branch before moving original into host_bb. */
        auto *guest_call = cast<CallInst>(ci->clone());
        ci->moveBefore(*host_bb, host_bb->end());
        IRBuilder<NoFolder> host_b(host_bb);
        host_b.CreateBr(cont_bb);

        /* Cold guest path: lookup translated target, switch x28 to h2_guest_base, call, restore x28. */
        IRBuilder<NoFolder> gb(guest_bb);
        Value *guest32 = gb.CreateTrunc(as_int, gb.getInt32Ty());
        Value *translated = gb.CreateCall(get_dispatch_lookup(m), {guest32});
        guest_call->setCalledOperand(translated);
        FunctionType *read_x28_ty = FunctionType::get(gb.getInt64Ty(), false);
        FunctionType *write_x28_ty = FunctionType::get(gb.getVoidTy(), {gb.getInt64Ty()}, false);
        Value *saved_x28 = gb.CreateCall(read_x28_ty, InlineAsm::get(read_x28_ty, "mov $0, x28", "=r", true));
        gb.CreateCall(write_x28_ty, InlineAsm::get(write_x28_ty, "mov x28, $0", "r", true), {base});
        gb.Insert(guest_call);
        gb.CreateCall(write_x28_ty, InlineAsm::get(write_x28_ty, "mov x28, $0", "r", true), {saved_x28});
        gb.CreateBr(cont_bb);

        /* Merge return value with a PHI node if the call returns a non-void value. */
        if (!ci->getType()->isVoidTy()) {
            IRBuilder<NoFolder> phi_b(cont_bb, cont_bb->begin());
            PHINode *phi = phi_b.CreatePHI(ci->getType(), 2, "icall.res");
            ci->replaceAllUsesWith(phi);
            phi->addIncoming(ci, host_bb);
            phi->addIncoming(guest_call, guest_bb);
        }
    }

    /* Identify file-local (static) pointer globals whose address never escapes and
       whose only stored values are NULL, host globals/allocas, or already-biased
       host allocator results (port_mac_malloc/realloc, libc malloc/realloc, etc.).
       Every LoadInst from such a global is guaranteed not to hold a 32-bit guest
       address, eliminating hundreds of redundant inner-loop lsr/cmp/csel checks. */
    static DenseSet<const GlobalVariable *> find_host_only_globals(
        Module &m, const SmallPtrSetImpl<const Value *> &known_biased) {
        DenseSet<const GlobalVariable *> host_globals;
        for (const GlobalVariable &g : m.globals()) {
            if (!g.hasLocalLinkage() || g.isDeclaration() || !g.getValueType()->isPointerTy())
                continue;
            if (g.hasInitializer()) {
                const Constant *init = g.getInitializer();
                if (!isa<ConstantPointerNull>(init) && !isa<UndefValue>(init) && !isa<GlobalValue>(init))
                    continue;
            }
            bool only_load_store = true;
            for (const User *u : g.users()) {
                if (isa<LoadInst>(u))
                    continue;
                if (auto *st = dyn_cast<StoreInst>(u)) {
                    if (st->getPointerOperand() == &g && st->getValueOperand() != &g)
                        continue;
                }
                only_load_store = false;
                break;
            }
            if (only_load_store)
                host_globals.insert(&g);
        }
        bool changed = true;
        while (changed) {
            changed = false;
            SmallVector<const GlobalVariable *, 16> drop;
            for (const GlobalVariable *gv : host_globals) {
                for (const User *u : gv->users()) {
                    if (auto *st = dyn_cast<StoreInst>(u)) {
                        SmallPtrSet<const Value *, 16> vis;
                        if (!Moved::is_host_or_null_rec(st->getValueOperand(), host_globals, known_biased, vis, 0)) {
                            drop.push_back(gv);
                            break;
                        }
                    }
                }
            }
            for (const GlobalVariable *gv : drop) {
                host_globals.erase(gv);
                changed = true;
            }
        }
        return host_globals;
    }

    PreservedAnalyses run(Module &m, ModuleAnalysisManager &) {
        GlobalVariable *base_global = get_guest_base_global(m);
        DenseMap<Function *, Value *> fn_base;
        SmallPtrSet<const Value *, 32> known_biased;
        share(m, base_global, fn_base, known_biased);
        reach(m, base_global, fn_base, known_biased);
        later(m);
        DenseSet<const GlobalVariable *> host_globals = find_host_only_globals(m, known_biased);
        for (Function &f : m) {
            widths(f);
            reserve_x27_x28(f);
        }
        for (Function &f : m) {
            if (f.isDeclaration() || f.getName().starts_with("h2_mac_share"))
                continue;
            SmallVector<Instruction *, 64> all;
            for (BasicBlock &block : f)
                for (Instruction &at : block)
                    all.push_back(&at);
            Moved moved{f, base_global, known_biased, host_globals, fn_base.lookup(&f)};
            /* Replace any leftover upstream hardcoded 1 TiB GUEST_BIAS constant (e.g. operators.h)
               with the dynamic h2_guest_base loaded lazily at function entry. */
            constexpr uint64_t legacy_bias = 0x10000000000ULL;
            for (Instruction *one : all) {
                for (unsigned i = 0; i < one->getNumOperands(); ++i) {
                    if (auto *ci = dyn_cast<ConstantInt>(one->getOperand(i))) {
                        if (ci->getBitWidth() == 64 && ci->getZExtValue() == legacy_bias)
                            one->setOperand(i, moved.get_base());
                    }
                }
            }
            for (Instruction *one : all) {
                Instruction &at = *one;
                if (isa<LoadInst>(at))
                    access(moved, at.getOperandUse(LoadInst::getPointerOperandIndex()));
                else if (isa<StoreInst>(at))
                    access(moved, at.getOperandUse(StoreInst::getPointerOperandIndex()));
                else if (isa<AtomicRMWInst>(at))
                    access(moved, at.getOperandUse(AtomicRMWInst::getPointerOperandIndex()));
                else if (isa<AtomicCmpXchgInst>(at))
                    access(moved, at.getOperandUse(AtomicCmpXchgInst::getPointerOperandIndex()));
                else if (auto *mem = dyn_cast<MemIntrinsic>(&at)) {
                    access(moved, mem->getArgOperandUse(0));
                    if (isa<MemTransferInst>(mem))
                        access(moved, mem->getArgOperandUse(1));
                } else if (auto *icmp = dyn_cast<ICmpInst>(&at)) {
                    if (icmp->isEquality() && is_default_pointer(icmp->getOperand(0)) &&
                        !isa<ConstantPointerNull>(icmp->getOperand(0)) &&
                        !isa<ConstantPointerNull>(icmp->getOperand(1))) {
                        operand(moved, at, icmp->getOperandUse(0), least_address);
                        operand(moved, at, icmp->getOperandUse(1), least_address);
                    }
                } else if (auto *call = dyn_cast<CallBase>(&at)) {
                    if (call->isInlineAsm() || isa<IntrinsicInst>(call))
                        continue;
                    Function *direct = dyn_cast<Function>(call->getCalledOperand()->stripPointerCasts());
                    bool handle = direct && (direct->getName() == "dlsym" || direct->getName() == "dlclose");
                    if (!direct || (direct->isDeclaration() && !direct->getName().starts_with("port_") &&
                                    !direct->getName().starts_with("h2_")))
                        for (unsigned i = handle ? 1 : 0; i < call->arg_size(); ++i)
                            operand(moved, at, call->getArgOperandUse(i), least_address);
                    if (!direct) {
                        call->removeRetAttr(Attribute::ZExt);
                        call->removeRetAttr(Attribute::SExt);
                        rewrite_indirect_call(m, *call, moved.get_base());
                    }
                }
            }
        }
        for (Function &f : m)
            if (!f.isDeclaration() && verifyFunction(f, &errs()))
                report_fatal_error("h2-host-bias: the pass left a function that is not right");
        return PreservedAnalyses::none();
    }

    static bool isRequired() { return true; }
};
} // namespace

extern "C" LLVM_ATTRIBUTE_WEAK PassPluginLibraryInfo llvmGetPassPluginInfo() {
    return {LLVM_PLUGIN_API_VERSION, "h2-host-bias", "1", [](PassBuilder &pb) {
        pb.registerOptimizerLastEPCallback(
            [](ModulePassManager &passes, OptimizationLevel, ThinOrFullLTOPhase) {
                passes.addPass(H2HostBiasPass());
            });
    }};
}
