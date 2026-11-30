#include <algorithm>
#include <memory>
#include <sstream>
#include <string>
#include <string_view>

#include "asm/kr32_assembler.h"
#include "backend/kr16_backend.h"
#include "backend/kr32_backend.h"
#include "doctest.h"
#include "ir/ir.h"
#include "ir/passes.h"
#include "irgen/c_irgen.h"
#include "krc/frontend/diagnostics.h"
#include "krc/frontend/parser.h"
#include "krc/frontend/preprocessor.h"
#include "krc/frontend/sema.h"
#include "krc/frontend/source_manager.h"
#include "krc/target/target.h"

using krc::frontend::DiagnosticEngine;
using krc::frontend::Parser;
using krc::frontend::Preprocessor;
using krc::frontend::Sema;
using krc::frontend::SourceManager;

namespace {

struct Generated {
    std::unique_ptr<krc::ir::Module> module;
    bool had_errors = false;
    std::string verifier_error;
};

// The language comes from the declaration site rather than a bool at each call,
// because the front end selects it from the input extension: `generate` is the C
// path, `generate_cxx` the C++ one.
Generated generate_for(std::string source, krc::target::TargetId target, bool cxx) {
    SourceManager sources;
    DiagnosticEngine diagnostics(sources);
    const auto file = sources.add_buffer(cxx ? "test.cpp" : "test.c", std::move(source));
    const auto& profile = krc::target::get_target(target);
    Preprocessor preprocessor(sources, diagnostics, profile);
    auto tokens = preprocessor.preprocess(file);
    Parser parser(std::move(tokens), diagnostics, sources, cxx);
    auto ast = parser.parse_translation_unit();
    if (!ast || parser.had_error()) {
        return Generated{nullptr, diagnostics.has_errors(), {}};
    }
    Sema sema(diagnostics, profile, cxx);
    sema.analyze(*ast);
    if (diagnostics.has_errors()) {
        return Generated{nullptr, true, {}};
    }
    krc::irgen::CIRGen irgen(sema, *ast, profile, diagnostics);
    auto module = irgen.generate();
    std::string verifier_error;
    if (module) {
        krc::ir::Verifier verifier;
        if (!verifier.verify(*module, verifier_error)) {
            return Generated{std::move(module), true, std::move(verifier_error)};
        }
    }
    return Generated{std::move(module), diagnostics.has_errors(), std::move(verifier_error)};
}

Generated generate_in(std::string source, bool cxx) {
    return generate_for(std::move(source), krc::target::TargetId::Kr32, cxx);
}

Generated generate(std::string source) {
    return generate_in(std::move(source), false);
}

Generated generate_cxx(std::string source) {
    return generate_in(std::move(source), true);
}

Generated generate_kr216(std::string source) {
    return generate_for(std::move(source), krc::target::TargetId::Kr216, false);
}

}  // namespace

TEST_CASE("KR216 IRGen types an unsuffixed integer literal by its value") {
    const auto generated = generate_kr216(R"SRC(
long f(void) {
    long x = 32768;
    return x;
}
)SRC");
    REQUIRE(generated.module);
    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto printed = out.str();
    CHECK(printed.find("store i32 32768") != std::string::npos);
    CHECK(printed.find("sext i16 32768") == std::string::npos);
}

TEST_CASE("C IRGen lowers a scalar function") {
    const auto generated = generate(R"SRC(
int add(int left, int right) {
    return left + right;
}
int main(void) {
    return add(1, 2);
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());
    CHECK(generated.module->functions().size() == 2);

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("define i32 @add(i32 %left, i32 %right)") != std::string::npos);
    CHECK(text.find("call i32 @add(i32 1, i32 2)") != std::string::npos);
}

TEST_CASE("C IRGen lowers the hello program to verified IR") {
    const auto generated = generate(R"SRC(
int putchar(int c);
void exit(int code);

int main(void) {
    char *message = "Hello, KR32!\n";
    while (*message) {
        putchar(*message);
        message = message + 1;
    }
    return 0;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());
    CHECK(generated.module->globals().size() == 1);

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("declare i32 @putchar(i32)") != std::string::npos);
    CHECK(text.find("@.str.0 = constant") != std::string::npos);
    CHECK(text.find("define i32 @main()") != std::string::npos);
    CHECK(text.find("while.cond") != std::string::npos);
    CHECK(text.find("call i32 @putchar") != std::string::npos);

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());
    CHECK(assembly->find("PUSH R7") != std::string::npos);
    CHECK(assembly->find("CALL putchar") != std::string::npos);
    CHECK(assembly->find(".global main") != std::string::npos);
    CHECK(assembly->find("HALT ; unsupported") == std::string::npos);

    krc::asmkr32::AssemblyResult assembled;
    std::string assemble_error;
    REQUIRE_MESSAGE(krc::asmkr32::assemble(*assembly, assembled, assemble_error),
                    assemble_error);
    CHECK_FALSE(assembled.text.empty());
    CHECK_FALSE(assembled.data.empty());
    CHECK(assembled.relocations.size() >= 9);
    const auto has_symbol = [&](std::string_view symbol) {
        return std::any_of(assembled.relocations.begin(), assembled.relocations.end(),
                           [&](const krc::asmkr32::AssembledRelocation& relocation) {
                               return relocation.symbol == symbol;
                           });
    };
    CHECK(has_symbol(".str.0"));
    CHECK(has_symbol("putchar"));
}

TEST_CASE("C IRGen lowers structs and recursive pointers") {
    const auto generated = generate(R"SRC(
struct Node {
    int value;
    struct Node *next;
};
int main(void) {
    struct Node node;
    node.value = 5;
    node.next = 0;
    return node.value;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());
    // `node.next` sits at byte offset 4, so the member offset is carried by the
    // ADD itself. The semantic property is that a constant offset needs no stride
    // arithmetic at all, which is what the absence of a multiply asserts; the old
    // check looked for `MOV R1, #4`, an incidental register assignment that any
    // unrelated change could move (docs/optimize.md §9 tier 2).
    CHECK(assembly->find("ADD R0, R0, #4") != std::string::npos);
    CHECK(assembly->find("MUL") == std::string::npos);
    CHECK(assembly->find("HALT ; unsupported") == std::string::npos);

    krc::asmkr32::AssemblyResult assembled;
    std::string assemble_error;
    REQUIRE_MESSAGE(krc::asmkr32::assemble(*assembly, assembled, assemble_error),
                    assemble_error);
    CHECK_FALSE(assembled.text.empty());
}

TEST_CASE("KR32 backend carries a constant operand in the instruction") {
    const auto generated = generate(R"SRC(
int add_seven(int value) { return 7 + value; }
int sub_five(int value) { return value - 5; }
int less_seven(int value) { return value < 7; }
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    CHECK(assembly->find("ADD R0, R0, #7") != std::string::npos);
    CHECK(assembly->find("SUB R0, R0, #5") != std::string::npos);
    CHECK(assembly->find("CMP R0, #7") != std::string::npos);
    // 7 + value puts the literal on the left; the op is commutative, so it
    // becomes the instruction's literal operand and never reaches a register.
    CHECK(assembly->find("MOV R0, #7") == std::string::npos);
    CHECK(assembly->find("MOV R1, #5") == std::string::npos);
}

TEST_CASE("KR32 backend keeps a register operand for a constant outside the inline field") {
    const auto generated = generate(R"SRC(
int at_limit(int value) { return value + 1023; }
int past_limit(int value) { return value + 1024; }
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    // 1023 is the largest value the eleven-bit inline field holds.
    CHECK(assembly->find("ADD R0, R0, #1023") != std::string::npos);
    CHECK(assembly->find("MOV R1, #1024") != std::string::npos);
}

TEST_CASE("KR32 backend folds a constant element index into the address") {
    const auto generated = generate(R"SRC(
int third(int *values) { return values[3]; }
int member(struct Pair { int first; int second; } *pair) { return pair->second; }
int walk(int *values, int index) { return values[index]; }
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    // values[3] is 3 * sizeof(int) bytes from the base, so the index never
    // reaches a register and no stride multiply is emitted for it.
    CHECK(assembly->find("ADD R0, R0, #12") != std::string::npos);
    CHECK(assembly->find("ADD R0, R0, #4") != std::string::npos);
    // A computed index still scales in a register; the fold is for literals.
    CHECK(assembly->find("MUL R1, R1, #4") != std::string::npos);
}

TEST_CASE("KR32 backend branches on a comparison without materialising a boolean") {
    const auto generated = generate(R"SRC(
int classify(int value) {
    if (value < 5) return 1;
    return 2;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    // The comparison reaches the branch directly, so no boolean is built in R2
    // and stored to a slot.
    CHECK(assembly->find("CMP R0, #5") != std::string::npos);
    CHECK(assembly->find(".icmp.") == std::string::npos);
}

TEST_CASE("KR32 backend materialises a comparison that another use reads") {
    const auto generated = generate(R"SRC(
int reuse(int left, int right) {
    int compared = left < right;
    return compared + compared;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    // Two uses: the value is needed beyond the branch, so the boolean survives.
    CHECK(assembly->find(".icmp.") != std::string::npos);
}

TEST_CASE("KR32 backend does not fold a 64-bit comparison into a branch") {
    const auto generated = generate(R"SRC(
int wide(long long left, long long right) {
    if (left < right) return 1;
    return 2;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    // A 64-bit comparison is a sequence over the register pair, so its flags are
    // not the ones a conditional branch tests: the materialised form stays.
    CHECK(assembly->find(".icmp64.") != std::string::npos);
}

TEST_CASE("KR32 backend addresses a local without a LEA") {
    const auto generated = generate(R"SRC(
int local(int value) {
    int stored = value + 1;
    return stored;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());

    // The local's slot is addressed by the load and the store themselves, so no
    // LEA computes its address and no instruction loads it indirectly.
    CHECK(assembly->find("LOAD R0, [R7 + ") != std::string::npos);
    CHECK(assembly->find("LEA R0, [R7 + 8]\n        LOAD R0, [R0]") == std::string::npos);
}

TEST_CASE("C IRGen initialises a record from an overloaded operator result") {
    const auto generated = generate_cxx(R"SRC(
struct Value {
    int amount;
    Value operator+(const Value& other) const {
        Value result;
        result.amount = amount + other.amount;
        return result;
    }
};
int total(void) {
    Value left;
    Value right;
    left.amount = 2;
    right.amount = 3;
    Value sum = left + right;
    return sum.amount;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    // An operator call is a binary expression, not a call expression; before the
    // temporary was materialised this reported "expression is not an lvalue" and
    // left the module failing the verifier.
    CHECK(generated.verifier_error.empty());
}

TEST_CASE("-O1 removes a branch to the label that follows it") {
    // The shape every function tail has: a jump to the epilogue label, which is
    // the next thing emitted. The jump is dead and the label stays.
    const std::string tail =
        "        JMP .Lmain.ret\n"
        ".Ldbg.main.7:\n"
        ".Lmain.ret:\n"
        "        RET\n";
    const auto optimized = krc::backend::remove_redundant_jumps(tail);
    CHECK(optimized.find("JMP") == std::string::npos);
    CHECK(optimized.find(".Lmain.ret:") != std::string::npos);
    CHECK(optimized.find("RET") != std::string::npos);

    // A jump to a label that is not next is live, and so is a conditional one.
    const std::string live =
        "        JMP .Lmain.ret\n"
        "        MOV R0, #1\n"
        ".Lmain.ret:\n"
        "        RET\n";
    CHECK(krc::backend::remove_redundant_jumps(live).find("JMP .Lmain.ret") !=
          std::string::npos);
    const std::string conditional =
        "        JNZ .Lcond\n"
        ".Lcond:\n"
        "        RET\n";
    CHECK(krc::backend::remove_redundant_jumps(conditional).find("JNZ") !=
          std::string::npos);

    // KR16's unconditional branch is `BRA`, and its register form has no label.
    const std::string kr16 =
        "    BRA .Lkr16.ret\n"
        ".Lkr16.ret:\n"
        "    RET\n";
    CHECK(krc::backend::remove_redundant_jumps(kr16).find("BRA") == std::string::npos);
    CHECK(krc::backend::remove_redundant_jumps("    JMP R3\n").find("JMP R3") !=
          std::string::npos);
}

namespace {

// A diamond whose join reads a `phi`. IRGen never builds one — it stages such
// values through an alloca — so this is hand-built to exercise the lowering the
// pass layer will depend on (docs/optimize.md E6).
void build_phi_diamond(krc::ir::Module& module) {
    const auto i32 = module.types().int_type(32);
    const auto i1 = module.types().int_type(1);
    const auto type = module.types().function_type(
        i32, std::vector<krc::ir::TypePtr>{i32, i32, i32});
    auto* function = module.add_function("pick", type, krc::ir::Linkage::External);
    auto* flag = function->add_parameter(i32, "flag");
    auto* left = function->add_parameter(i32, "left");
    auto* right = function->add_parameter(i32, "right");
    auto* entry = function->add_block("entry");
    auto* take_left = function->add_block("take.left");
    auto* take_right = function->add_block("take.right");
    auto* join = function->add_block("join");

    krc::ir::IRBuilder builder(module.types());
    builder.set_insert_point(entry);
    auto* condition =
        builder.create_icmp(krc::ir::ICmpPredicate::Ne, flag, module.constant_int(i32, 0), "cond");
    builder.create_cond_br(condition, take_left, take_right);

    builder.set_insert_point(take_left);
    builder.create_br(join);

    builder.set_insert_point(take_right);
    builder.create_br(join);

    builder.set_insert_point(join);
    auto* result = builder.create_phi(i32, "result");
    result->type = i32;
    result->incoming.push_back({left, take_left});
    result->incoming.push_back({right, take_right});
    builder.create_ret(result);
    static_cast<void>(i1);
}

}  // namespace

TEST_CASE("A phi's value is written on the incoming edges") {
    // A phi has no code of its own. Each predecessor must store its incoming
    // value before branching, and the join must read the slot the edges wrote.
    for (const auto target : {krc::target::TargetId::Kr32, krc::target::TargetId::Kr16}) {
        krc::ir::Module module(target);
        build_phi_diamond(module);
        const auto& profile = krc::target::get_target(target);

        std::string assembly_error;
        std::optional<std::string> assembly;
        if (target == krc::target::TargetId::Kr32) {
            krc::backend::Kr32Backend backend(module, profile);
            assembly = backend.emit(assembly_error);
        } else {
            krc::backend::Kr16Backend backend(module, profile);
            assembly = backend.emit(assembly_error);
        }
        REQUIRE_MESSAGE(assembly, assembly_error);
        CHECK(assembly_error.empty());
        CHECK(assembly->find("phi on a critical edge") == std::string::npos);
        CHECK(assembly->find("HALT") == std::string::npos);
        // Both arms carry a store into the phi's slot before their branch. The
        // two targets spell a store differently, so the check accepts either.
        for (const std::string arm : {".Lpick.take.left:", ".Lpick.take.right:"}) {
            const auto start = assembly->find(arm);
            REQUIRE(start != std::string::npos);
            const auto end = assembly->find("\n.L", start + arm.size());
            const auto body = assembly->substr(start, end - start);
            const bool stored = body.find("STORE R0, [") != std::string::npos ||
                                body.find("ST [SP+") != std::string::npos;
            CHECK(stored);
        }
    }
}

TEST_CASE("Empty-block elimination removes an empty arm and keeps an EH block") {
    const auto generated = generate(R"SRC(
int choose(int a, int b) {
    int result = 0;
    if (a > b) { result = 1; }
    return result;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto blocks_before = [&] {
        std::size_t total = 0;
        for (const auto& function : generated.module->functions()) {
            if (function) {
                total += function->blocks.size();
            }
        }
        return total;
    }();
    const auto change = krc::ir::empty_block_elimination(*generated.module);
    const auto blocks_after = [&] {
        std::size_t total = 0;
        for (const auto& function : generated.module->functions()) {
            if (function) {
                total += function->blocks.size();
            }
        }
        return total;
    }();
    // The empty else arm is a block whose only instruction is the branch.
    CHECK(blocks_after < blocks_before);
    CHECK(change.instructions_removed == blocks_before - blocks_after);

    krc::ir::Verifier verifier;
    std::string verify_error;
    CHECK(verifier.verify(*generated.module, verify_error));

    // A landing pad is never a jump to a jump. The count is unchanged by the
    // pass, and the module still verifies.
    const auto guarded = generate_cxx(R"SRC(
struct Error {
    int code;
};
int guarded(int value) {
    try {
        if (value < 0) {
            Error raised;
            raised.code = value;
            throw raised;
        }
        return value;
    } catch (Error& caught) {
        return caught.code;
    }
}
)SRC");
    CHECK_FALSE(guarded.had_errors);
    REQUIRE(guarded.module);
    const auto count_pads = [&] {
        std::size_t total = 0;
        for (const auto& function : guarded.module->functions()) {
            if (!function) {
                continue;
            }
            for (const auto& block : function->blocks) {
                if (!block) {
                    continue;
                }
                for (const auto& instruction : block->instructions) {
                    if (instruction && instruction->opcode == krc::ir::Opcode::LandingPad) {
                        ++total;
                    }
                }
            }
        }
        return total;
    }();
    static_cast<void>(krc::ir::empty_block_elimination(*guarded.module));
    std::size_t pads_after = 0;
    for (const auto& function : guarded.module->functions()) {
        if (!function) {
            continue;
        }
        for (const auto& block : function->blocks) {
            if (!block) {
                continue;
            }
            for (const auto& instruction : block->instructions) {
                if (instruction && instruction->opcode == krc::ir::Opcode::LandingPad) {
                    ++pads_after;
                }
            }
        }
    }
    CHECK(pads_after == count_pads);
    CHECK(verifier.verify(*guarded.module, verify_error));
}

TEST_CASE("A by-value catch copies through the copy constructor and destroys the copy") {
    const auto generated = generate_cxx(R"SRC(
struct Tracked {
    int value;
    Tracked() { value = 1; }
    Tracked(const Tracked& other) { value = other.value; }
    ~Tracked() { value = 0; }
};
static void raise() {
    Tracked tracked;
    throw tracked;
}
int main() {
    try {
        raise();
    } catch (Tracked caught) {
        return caught.value;
    }
    return 0;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // Callees reached from `main`, by symbol name. The copy constructor call is
    // the handler's copy-initialisation, and the destructor call is the same
    // copy's end-of-handler destruction. The copy runs as an invoke into the
    // handler's copy pad, so its call and the code after it live in the
    // invoke's continuation block rather than in `catch.handler` itself; the
    // thrown local's own destructor is in `raise`, which is why this counts
    // only main.
    const auto handler_calls = [&](std::string_view callee) {
        std::size_t count = 0;
        for (const auto& function : generated.module->functions()) {
            if (!function || function->name != "main") {
                continue;
            }
            for (const auto& block : function->blocks) {
                if (!block) {
                    continue;
                }
                for (const auto& instruction : block->instructions) {
                    if (!instruction ||
                        (instruction->opcode != krc::ir::Opcode::Call &&
                         instruction->opcode != krc::ir::Opcode::Invoke) ||
                        instruction->operands.empty() ||
                        !instruction->operands.front()) {
                        continue;
                    }
                    const auto* target = dynamic_cast<const krc::ir::Function*>(
                        instruction->operands.front());
                    if (target && target->name == callee) {
                        ++count;
                    }
                }
            }
        }
        return count;
    };
    CHECK(handler_calls("Tracked_ctor_1_lvalue") == 1);
    // The one copy is destroyed on the path the handler takes and again in the
    // cleanup pad that protects a throw out of the handler body; both are call
    // sites for the same object, so the test asks that destruction is emitted,
    // not how many blocks emit it. `exceptions.cpp` asserts the runtime count.
    CHECK(handler_calls("__krc_member_dtor_Tracked") >= 1);
}

TEST_CASE("An unnamed by-value catch copy-initialises its temporary") {
    const auto generated = generate_cxx(R"SRC(
struct Tracked {
    int value;
    Tracked() { value = 1; }
    Tracked(const Tracked& other) { value = other.value; }
    ~Tracked() { value = 0; }
};
static void raise() {
    Tracked tracked;
    throw tracked;
}
int main() {
    try {
        raise();
    } catch (Tracked) {
        return 0;
    }
    return 1;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // `catch (T)` is a by-value handler with no name to bind; the parameter
    // object still exists, so its copy constructor and destructor run. The copy
    // is an invoke into the handler's copy pad, so the destruction after it is
    // in the invoke's continuation block; main is counted so the thrown local's
    // destructor in `raise` is not.
    const auto handler_calls = [&](std::string_view callee) {
        std::size_t count = 0;
        for (const auto& function : generated.module->functions()) {
            if (!function || function->name != "main") {
                continue;
            }
            for (const auto& block : function->blocks) {
                if (!block) {
                    continue;
                }
                for (const auto& instruction : block->instructions) {
                    if (!instruction ||
                        (instruction->opcode != krc::ir::Opcode::Call &&
                         instruction->opcode != krc::ir::Opcode::Invoke) ||
                        instruction->operands.empty() ||
                        !instruction->operands.front()) {
                        continue;
                    }
                    const auto* target = dynamic_cast<const krc::ir::Function*>(
                        instruction->operands.front());
                    if (target && target->name == callee) {
                        ++count;
                    }
                }
            }
        }
        return count;
    };
    CHECK(handler_calls("Tracked_ctor_1_lvalue") == 1);
    // The one copy is destroyed on the path the handler takes and again in the
    // cleanup pad that protects a throw out of the handler body; both are call
    // sites for the same object, so the test asks that destruction is emitted,
    // not how many blocks emit it. `exceptions.cpp` asserts the runtime count.
    CHECK(handler_calls("__krc_member_dtor_Tracked") >= 1);
}

TEST_CASE("A by-value catch slices a polymorphic exception to the handler type") {
    const auto generated = generate_cxx(R"SRC(
struct Base {
    virtual int kind() const { return 1; }
    int code;
};
struct Derived : Base {
    int kind() const override { return 2; }
};
static void raise() {
    Derived derived;
    derived.code = 3;
    throw derived;
}
int main() {
    try {
        raise();
    } catch (Base base) {
        Base& reference = base;
        return reference.kind();
    }
    return 0;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // A field-wise copy of the thrown Derived would carry Derived's vptr across;
    // the handler's copy installs the handler's static type's table. The copy is
    // an invoke into the handler's copy pad, so the install follows it in the
    // invoke's continuation block; main is counted to exclude the thrown local's
    // own construction in `raise`.
    const auto handler_references = [&](std::string_view global_name) {
        std::size_t count = 0;
        for (const auto& function : generated.module->functions()) {
            if (!function || function->name != "main") {
                continue;
            }
            for (const auto& block : function->blocks) {
                if (!block) {
                    continue;
                }
                for (const auto& instruction : block->instructions) {
                    if (!instruction || instruction->opcode != krc::ir::Opcode::BitCast ||
                        instruction->operands.empty() ||
                        !instruction->operands.front()) {
                        continue;
                    }
                    const auto* global =
                        dynamic_cast<const krc::ir::GlobalVariable*>(
                            instruction->operands.front());
                    if (global && global->name == global_name) {
                        ++count;
                    }
                }
            }
        }
        return count;
    };
    CHECK(handler_references("_ZTVBase") == 1);
    CHECK(handler_references("_ZTVDerived") == 0);
}

TEST_CASE("A by-value catch copy runs a nested member's copy constructor") {
    const auto generated = generate_cxx(R"SRC(
struct Inner {
    int value;
    Inner() { value = 0; }
    Inner(const Inner& other) { value = other.value; }
};
struct Outer {
    Inner inner;
    int code;
};
static void raise(int code) {
    Outer outer;
    outer.inner.value = code;
    outer.code = code;
    throw outer;
}
int main() {
    try {
        raise(5);
    } catch (Outer caught) {
        return caught.inner.value + caught.code;
    }
    return 0;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // Outer declares no copy constructor, so the handler's implicit copy must
    // recurse: the nested `Inner` member's copy constructor is the one call.
    const krc::ir::Instruction* member_copy = nullptr;
    const auto calls = [&](std::string_view callee) {
        std::size_t count = 0;
        for (const auto& function : generated.module->functions()) {
            if (!function) {
                continue;
            }
            for (const auto& block : function->blocks) {
                if (!block) {
                    continue;
                }
                for (const auto& instruction : block->instructions) {
                    if (!instruction ||
                        (instruction->opcode != krc::ir::Opcode::Call &&
                         instruction->opcode != krc::ir::Opcode::Invoke) ||
                        instruction->operands.empty() ||
                        !instruction->operands.front()) {
                        continue;
                    }
                    const auto* target = dynamic_cast<const krc::ir::Function*>(
                        instruction->operands.front());
                    if (target && target->name == callee) {
                        ++count;
                        member_copy = instruction.get();
                    }
                }
            }
        }
        return count;
    };
    CHECK(calls("Inner_ctor_1_lvalue") == 1);
    // The nested copy is an invoke into the handler's copy pad as well, so a
    // throw from the member's copy constructor is what terminates the program.
    REQUIRE(member_copy != nullptr);
    CHECK(member_copy->opcode == krc::ir::Opcode::Invoke);
    CHECK(member_copy->successors.size() == 2);
    REQUIRE(member_copy->successors.size() == 2);
    REQUIRE(member_copy->successors[1] != nullptr);
    CHECK(member_copy->successors[1]->name.rfind("catch.copy.pad", 0) == 0);
}

TEST_CASE("A throwing handler-parameter copy constructor terminates the catch") {
    const auto generated = generate_cxx(R"SRC(
struct Error {
    int code;
};
struct Bomb {
    int value;
    Bomb() { value = 1; }
    Bomb(const Bomb& other) {
        Error error;
        error.code = other.value;
        throw error;
    }
};
static void raise() {
    Bomb bomb;
    throw bomb;
}
int main() {
    try {
        try {
            raise();
        } catch (Bomb caught) {
            return caught.value;
        }
    } catch (...) {
        return 99;
    }
    return 0;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // The copy construction is an invoke, and its landing pad ends the catch the
    // handler had begun (`__cxa_end_catch`) and then terminates through the
    // runtime's uncaught path instead of resuming the new exception outward.
    const krc::ir::Instruction* copy_invoke = nullptr;
    const krc::ir::BasicBlock* copy_pad = nullptr;
    for (const auto& function : generated.module->functions()) {
        if (!function) {
            continue;
        }
        for (const auto& block : function->blocks) {
            if (!block) {
                continue;
            }
            for (const auto& instruction : block->instructions) {
                if (!instruction ||
                    instruction->opcode != krc::ir::Opcode::Invoke ||
                    instruction->operands.empty() ||
                    !instruction->operands.front()) {
                    continue;
                }
                const auto* target = dynamic_cast<const krc::ir::Function*>(
                    instruction->operands.front());
                if (target && target->name == "Bomb_ctor_1_lvalue") {
                    copy_invoke = instruction.get();
                    for (const auto* successor : instruction->successors) {
                        if (successor) {
                            copy_pad = successor;
                        }
                    }
                }
            }
        }
    }
    REQUIRE(copy_invoke != nullptr);
    REQUIRE(copy_pad != nullptr);
    CHECK(copy_pad->name.rfind("catch.copy.pad", 0) == 0);
    CHECK(copy_invoke->successors.size() == 2);

    // Walk the pad's chain (an invoke's normal edge adds one block per call) and
    // record what it reaches. The chain is linear and ends in `unreachable`.
    std::vector<std::string> callees;
    std::size_t resumes = 0;
    const krc::ir::BasicBlock* block = copy_pad;
    for (std::size_t step = 0; block && step < 16; ++step) {
        for (const auto& instruction : block->instructions) {
            if (!instruction) {
                continue;
            }
            if (instruction->opcode == krc::ir::Opcode::Resume) {
                ++resumes;
            }
            if ((instruction->opcode == krc::ir::Opcode::Call ||
                 instruction->opcode == krc::ir::Opcode::Invoke) &&
                !instruction->operands.empty() && instruction->operands.front()) {
                const auto* target = dynamic_cast<const krc::ir::Function*>(
                    instruction->operands.front());
                if (target) {
                    callees.push_back(target->name);
                }
            }
        }
        const auto* terminator = block->terminator();
        if (!terminator || terminator->opcode == krc::ir::Opcode::Unreachable ||
            terminator->successors.empty()) {
            break;
        }
        block = terminator->successors.front();
    }
    CHECK(std::find(callees.begin(), callees.end(), "__cxa_end_catch") !=
          callees.end());
    CHECK(std::find(callees.begin(), callees.end(), "__krc_eh_terminate") !=
          callees.end());
    CHECK(std::find(callees.begin(), callees.end(), "_Unwind_Resume") ==
          callees.end());
    CHECK(resumes == 0);
}

TEST_CASE("An ordinary implicit copy runs a nested member's and a base's copy constructor") {
    const auto generated = generate_cxx(R"SRC(
struct Base {
    int base_value;
    Base() { base_value = 1; }
    Base(const Base& other) { base_value = other.base_value; }
};
struct Inner {
    int value;
    Inner() { value = 0; }
    Inner(const Inner& other) { value = other.value; }
};
struct Outer : Base {
    Inner inner;
    int code;
};
int main() {
    Outer original;
    original.base_value = 3;
    original.inner.value = 7;
    original.code = 8;
    Outer copy = original;
    return copy.base_value + copy.inner.value + copy.code;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // `Outer copy = original;` has no copy constructor of its own, so the
    // implicit copy must recurse into `Inner` and copy the `Base` subobject
    // through Base's copy constructor, exactly as the catch copy does.
    const auto calls = [&](std::string_view callee) {
        std::size_t count = 0;
        for (const auto& function : generated.module->functions()) {
            if (!function) {
                continue;
            }
            for (const auto& block : function->blocks) {
                if (!block) {
                    continue;
                }
                for (const auto& instruction : block->instructions) {
                    if (!instruction ||
                        (instruction->opcode != krc::ir::Opcode::Call &&
                         instruction->opcode != krc::ir::Opcode::Invoke) ||
                        instruction->operands.empty() ||
                        !instruction->operands.front()) {
                        continue;
                    }
                    const auto* target = dynamic_cast<const krc::ir::Function*>(
                        instruction->operands.front());
                    if (target && target->name == callee) {
                        ++count;
                    }
                }
            }
        }
        return count;
    };
    CHECK(calls("Inner_ctor_1_lvalue") == 1);
    CHECK(calls("Base_ctor_1_lvalue") == 1);
}

namespace {

// How many calls to `callee` one function emits. Call and invoke count alike: an
// argument built inside a try is an invoke, and the question is whether the call
// exists, not which terminator carries it.
std::size_t calls_in(const krc::ir::Module& module, std::string_view function_name,
                     std::string_view callee) {
    std::size_t count = 0;
    for (const auto& function : module.functions()) {
        if (!function || function->name != function_name) {
            continue;
        }
        for (const auto& block : function->blocks) {
            if (!block) {
                continue;
            }
            for (const auto& instruction : block->instructions) {
                if (!instruction ||
                    (instruction->opcode != krc::ir::Opcode::Call &&
                     instruction->opcode != krc::ir::Opcode::Invoke) ||
                    instruction->operands.empty() || !instruction->operands.front()) {
                    continue;
                }
                const auto* target =
                    dynamic_cast<const krc::ir::Function*>(instruction->operands.front());
                if (target && target->name == callee) {
                    ++count;
                }
            }
        }
    }
    return count;
}

}  // namespace

TEST_CASE("A by-value aggregate argument copy-constructs the parameter exactly once") {
    const auto generated = generate_cxx(R"SRC(
struct Inner {
    int value;
    Inner() { value = 1; }
    Inner(const Inner& other) { value = other.value; }
    ~Inner() { value = 0; }
};
struct Outer {
    Inner inner;
    int tail;
};
static int take(Outer value) {
    value.tail = 7;
    return value.tail;
}
int main() {
    Outer original;
    return take(original);
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // `Outer` declares neither a copy constructor nor a destructor, but its
    // `Inner` member does, so the record is non-trivial for a call: the parameter
    // is a hidden pointer to the caller-built object rather than a value.
    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("@take(ptr<%Outer>") != std::string::npos);
    // Exactly one copy construction of the parameter object, in the caller, and
    // none in the callee: the callee works on the object it was handed.
    CHECK(calls_in(*generated.module, "main", "Inner_ctor_1_lvalue") == 1);
    CHECK(calls_in(*generated.module, "take", "Inner_ctor_1_lvalue") == 0);
    // The callee owns the parameter object, so it is the one that destroys it.
    CHECK(calls_in(*generated.module, "main", "__krc_member_dtor_Outer") >= 1);
    CHECK(calls_in(*generated.module, "take", "__krc_member_dtor_Outer") >= 1);
}

TEST_CASE("A constructor and a method taking a record by value copy-construct it once each") {
    const auto generated = generate_cxx(R"SRC(
struct Tracker {
    int value;
    Tracker() { value = 1; }
    Tracker(const Tracker& other) { value = other.value; }
    ~Tracker() { value = 0; }
};
struct Consumer {
    int total;
    Consumer(Tracker value) { total = value.value; }
    int add(Tracker value) const { return total + value.value; }
};
int main() {
    Tracker source;
    Consumer consumer(source);
    return consumer.add(source);
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // Both the constructor call and the method call take the record by value, so
    // each builds one parameter object at the call site in `main`; the callee
    // bodies only use and destroy the object they were handed.
    CHECK(calls_in(*generated.module, "main", "Tracker_ctor_1_lvalue") == 2);
    CHECK(calls_in(*generated.module, "Consumer_ctor_1_value",
                   "Tracker_ctor_1_lvalue") == 0);
    CHECK(calls_in(*generated.module, "Consumer_add", "Tracker_ctor_1_lvalue") == 0);
    CHECK(calls_in(*generated.module, "Consumer_ctor_1_value",
                   "__krc_member_dtor_Tracker") >= 1);
    CHECK(calls_in(*generated.module, "Consumer_add", "__krc_member_dtor_Tracker") >= 1);
}

TEST_CASE("A prvalue aggregate argument is materialised into the parameter object") {
    const auto generated = generate_cxx(R"SRC(
struct Inner {
    int value;
    Inner() { value = 1; }
    Inner(const Inner& other) { value = other.value; }
    ~Inner() { value = 0; }
};
struct Outer {
    Inner inner;
    int tail;
};
static Outer make() {
    Outer result;
    result.tail = 2;
    return result;
}
static int take(Outer value) {
    return value.tail;
}
int main() {
    return take(make());
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // C++17 requires a parameter initialised from a prvalue to be elided, so the
    // object `make` returns is the parameter object: its copy constructor must
    // not run anywhere in the module.
    for (const auto& function : generated.module->functions()) {
        if (!function) {
            continue;
        }
        CHECK(calls_in(*generated.module, function->name, "Inner_ctor_1_lvalue") == 0);
    }
    // It is still the callee's object, destroyed when `take` returns.
    CHECK(calls_in(*generated.module, "take", "__krc_member_dtor_Outer") >= 1);
}

TEST_CASE("A small non-trivial record is passed by hidden pointer on KR32") {
    const auto generated = generate_cxx(R"SRC(
struct Small {
    int value;
    Small() { value = 1; }
    Small(const Small& other) { value = other.value; }
    ~Small() { value = 0; }
};
static int take(Small value) {
    value.value = 7;
    return value.value;
}
int main() {
    Small original;
    return take(original);
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    // Four bytes would be the KR32 integer register class for a trivial record;
    // a copy constructor and a destructor make it memory class instead, so the
    // constructor and destructor can run (ADR 0066).
    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("@take(ptr<%Small>") != std::string::npos);
    CHECK(calls_in(*generated.module, "main", "Small_ctor_1_lvalue") == 1);
    CHECK(calls_in(*generated.module, "take", "__krc_member_dtor_Small") >= 1);
}

TEST_CASE("A catch parameter that is not a class is diagnosed") {
    const auto generated = generate_cxx(R"SRC(
struct Error {
    int code;
};
int main() {
    try {
        Error error;
        error.code = 1;
        throw error;
    } catch (int value) {
        return value;
    }
    return 0;
}
)SRC");
    CHECK(generated.had_errors);
    CHECK(generated.verifier_error.empty());
}

TEST_CASE("Alloca promotion refuses a named variable and an escaping temporary") {
    // `named` is a source variable: its alloca is `<name>.addr` and carries a V
    // record, so promoting it would leave the debugger pointing at a dead slot.
    // `&named` also makes the address escape, which is refused independently —
    // this asserts the count is zero rather than which of the two rules fired.
    const auto generated = generate(R"SRC(
int named_local(int a) {
    int named = a + 1;
    int *taken = &named;
    return *taken;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto change = krc::ir::alloca_promotion(*generated.module);
    CHECK(change.instructions_removed == 0);

    krc::ir::Verifier verifier;
    std::string verify_error;
    CHECK(verifier.verify(*generated.module, verify_error));
}

TEST_CASE("Copy propagation never merges two loads of one address") {
    // `*p + *p` reads the same address twice. Two loads are two reads — a store
    // could sit between them — so this pass must leave both, and the adds that
    // consume them are not shareable either because their operands differ.
    const auto generated = generate(R"SRC(
int twice(int *pointer) { return *pointer + *pointer; }
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto change = krc::ir::copy_propagation(*generated.module);
    CHECK(change.instructions_removed == 0);

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    // Both reads survive: count the i32 loads rather than a generated name.
    std::size_t loads = 0;
    for (std::size_t at = text.find("= load i32"); at != std::string::npos;
         at = text.find("= load i32", at + 1)) {
        ++loads;
    }
    CHECK(loads == 2);

    krc::ir::Verifier verifier;
    std::string verify_error;
    CHECK(verifier.verify(*generated.module, verify_error));
}

TEST_CASE("Dead code elimination removes an unused pure value and keeps effects") {
    const auto generated = generate(R"SRC(
int unused_then_used(int value) {
    value + 1;
    value * 2;
    return value;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto before = [&] {
        std::size_t total = 0;
        for (const auto& function : generated.module->functions()) {
            for (const auto& block : function->blocks) {
                total += block->instructions.size();
            }
        }
        return total;
    }();
    const auto change = krc::ir::dead_code_elimination(*generated.module);
    // Two discarded expressions, and whatever fed them.
    CHECK(change.instructions_removed >= 2);
    std::size_t after = 0;
    for (const auto& function : generated.module->functions()) {
        for (const auto& block : function->blocks) {
            after += block->instructions.size();
        }
    }
    CHECK(after == before - change.instructions_removed);
    // The store of the parameter and the return are effects, not dead values.
    std::ostringstream printed;
    krc::ir::print_module(*generated.module, printed);
    CHECK(printed.str().find("ret i32") != std::string::npos);

    krc::ir::Verifier verifier;
    std::string verify_error;
    CHECK(verifier.verify(*generated.module, verify_error));
}

TEST_CASE("A dereference through a volatile pointer is a volatile access") {
    // The qualifier is on the declared pointee type, and the IR type carries none,
    // so IRGen has to read it from the binding. The negative control in the same
    // test is what makes the assertion mean something: an ordinary pointer's
    // dereference must stay ordinary.
    const auto volatile_case = generate(R"SRC(
int through_volatile(volatile int *counter) {
    int observed = *counter;
    *counter = observed + 1;
    return observed;
}
)SRC");
    CHECK_FALSE(volatile_case.had_errors);
    REQUIRE(volatile_case.module);
    CHECK(volatile_case.verifier_error.empty());
    std::ostringstream volatile_ir;
    krc::ir::print_module(*volatile_case.module, volatile_ir);
    const auto text = volatile_ir.str();
    CHECK(text.find(", volatile") != std::string::npos);

    const auto plain_case = generate(R"SRC(
int through_plain(int *counter) {
    int observed = *counter;
    *counter = observed + 1;
    return observed;
}
)SRC");
    CHECK_FALSE(plain_case.had_errors);
    REQUIRE(plain_case.module);
    CHECK(plain_case.verifier_error.empty());
    std::ostringstream plain_ir;
    krc::ir::print_module(*plain_case.module, plain_ir);
    CHECK(plain_ir.str().find(", volatile") == std::string::npos);
}

TEST_CASE("Dead code elimination keeps a volatile access") {
    // The negative test docs/optimize.md §9 tier 1 names: a `volatile` access is
    // an observable effect, so DCE must not remove it even when nothing reads the
    // result. It is built by hand rather than from a source string: IRGen does set
    // the flag for a declared volatile object, a volatile global and a member
    // reached through a volatile-qualified struct pointer, but **not** for a plain
    // `*p` through a volatile-qualified pointer, which is the case a source
    // string would most naturally exercise. That gap is recorded in
    // implementation.md (2026-11-19T00:55); this test covers the pass's rule.
    krc::ir::Module module(krc::target::TargetId::Kr32);
    const auto i32 = module.types().int_type(32);
    const auto pointer = module.types().pointer_type(i32);
    const auto type = module.types().function_type(i32, std::vector<krc::ir::TypePtr>{pointer});
    auto* function = module.add_function("touched", type, krc::ir::Linkage::External);
    auto* counter = function->add_parameter(pointer, "counter");
    auto* entry = function->add_block("entry");

    krc::ir::IRBuilder builder(module.types());
    builder.set_insert_point(entry);
    auto* loaded = builder.create_load(i32, counter, true, 0, "observed");
    auto* incremented = builder.create_add(loaded, module.constant_int(i32, 1), "incremented");
    builder.create_store(incremented, counter, true);
    builder.create_ret(module.constant_int(i32, 0));

    krc::ir::Verifier verifier;
    std::string verify_error;
    REQUIRE(verifier.verify(module, verify_error));

    const auto change = krc::ir::dead_code_elimination(module);
    // Nothing to remove: both accesses are volatile and the add feeds a store.
    CHECK(change.instructions_removed == 0);
    CHECK(verifier.verify(module, verify_error));

    std::ostringstream printed;
    krc::ir::print_module(module, printed);
    CHECK(printed.str().find("volatile") != std::string::npos);
}

TEST_CASE("Constant folding folds truncated true and false constants") {
    const auto generated = generate(R"SRC(
_Bool take(_Bool);
_Bool yes(void) { return take(1); }
_Bool no(void) { return take(0); }
 )SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto change = krc::ir::constant_folding(*generated.module);
    CHECK(change.instructions_folded >= 2);

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("trunc i32 1 to i1") == std::string::npos);
    CHECK(text.find("trunc i32 0 to i1") == std::string::npos);
}

TEST_CASE("Constant folding replaces a folded operation with its value") {
    const auto generated = generate(R"SRC(
int folded(int *values) { return (2 + 3) * 4 + values[-1]; }
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    const auto change = krc::ir::constant_folding(*generated.module);
    CHECK(change.instructions_folded >= 2);
    CHECK(change.instructions_removed >= 2);

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    // The folded add is gone, and the un-folded `sub i32 0, 1` that used to feed
    // the index became the literal the backend carries in the GEP.
    CHECK(text.find("add i32 2, 3") == std::string::npos);
    CHECK(text.find("getelementptr i32, %values.load, -1") != std::string::npos);

    // Rewriting operands is what makes a fold dangerous, so the pass's output is
    // verified rather than assumed.
    krc::ir::Verifier verifier;
    std::string verify_error;
    CHECK(verifier.verify(*generated.module, verify_error));
}

TEST_CASE("C IRGen lowers mainentry arguments and a for loop") {
    const auto generated = generate(R"SRC(
int printf(const char *format, ...);

int main(int argc, char *argv[]) {
    printf("argc = %d\n", argc);
    for (int index = 0; index < argc; ++index) {
        printf("argv[%d] = %s\n", index, argv[index]);
    }
    return 0;
}
)SRC");
    CHECK_FALSE(generated.had_errors);
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("declare i32 @printf(ptr<i8>, ...)") != std::string::npos);
    CHECK(text.find("define i32 @main(i32 %argc, ptr<ptr<i8>> %argv)") != std::string::npos);
    CHECK(text.find("for.cond") != std::string::npos);
    CHECK(text.find("getelementptr ptr<i8>") != std::string::npos);

    const auto& profile = krc::target::get_target(krc::target::TargetId::Kr32);
    krc::backend::Kr32Backend backend(*generated.module, profile);
    std::string assembly_error;
    const auto assembly = backend.emit(assembly_error);
    REQUIRE(assembly);
    CHECK(assembly_error.empty());
    krc::asmkr32::AssemblyResult assembled;
    std::string assemble_error;
    REQUIRE_MESSAGE(krc::asmkr32::assemble(*assembly, assembled, assemble_error),
                    assemble_error);
    CHECK_FALSE(assembled.text.empty());
    CHECK(assembled.relocations.size() >= 12);
    const auto has_symbol = [&](std::string_view symbol) {
        return std::any_of(assembled.relocations.begin(), assembled.relocations.end(),
                           [&](const krc::asmkr32::AssembledRelocation& relocation) {
                               return relocation.symbol == symbol;
                           });
    };
    CHECK(has_symbol("printf"));
}

TEST_CASE("A constructor does not address every scalar member") {
    const auto generated = generate_cxx(R"SRC(
class S {
public:
    int a;
    int b;
    int c;
    int d;
    int e;
    int f;
    int g;
    int h;
    S() { a = 1; }
};
int main() { S s; return s.a; }
)SRC");
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    const auto begin = text.find("define weak void @S_ctor_0_value");
    REQUIRE(begin != std::string::npos);
    const auto end = text.find("\n}", begin);
    REQUIRE(end != std::string::npos);
    const auto body = text.substr(begin, end - begin);
    std::size_t geps = 0;
    for (auto at = body.find("getelementptr i8"); at != std::string::npos;
         at = body.find("getelementptr i8", at + 1)) {
        ++geps;
    }
    // One address for `a = 1`; the other seven scalar members need none.
    CHECK(geps <= 2);
}

TEST_CASE("A method loads this once for all member assignments") {
    const auto generated = generate_cxx(R"SRC(
class S {
public:
    int a;
    int b;
    int c;
    int d;
    void clear() { a = 0; b = 0; c = 0; d = 0; }
};
int main() { S s; s.clear(); return s.a; }
)SRC");
    REQUIRE(generated.module);
    CHECK(generated.verifier_error.empty());

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    const auto begin = text.find("define weak void @S_clear");
    REQUIRE(begin != std::string::npos);
    const auto end = text.find("\n}", begin);
    REQUIRE(end != std::string::npos);
    const auto body = text.substr(begin, end - begin);
    std::size_t loads = 0;
    for (auto at = body.find("load ptr<%S>, %this.addr"); at != std::string::npos;
         at = body.find("load ptr<%S>, %this.addr", at + 1)) {
        ++loads;
    }
    CHECK(loads == 1);
    std::size_t bitcasts = 0;
    for (auto at = body.find("bitcast ptr<%S>"); at != std::string::npos;
         at = body.find("bitcast ptr<%S>", at + 1)) {
        ++bitcasts;
    }
    CHECK(bitcasts == 1);
}

TEST_CASE("alloca load forwarding removes the this slot round trip") {
    const auto generated = generate_cxx(R"SRC(
class S {
public:
    int a;
    void clear() { a = 0; }
};
int main() { S s; s.clear(); return s.a; }
)SRC");
    REQUIRE(generated.module);
    const auto forwarded = krc::ir::forward_alloca_loads(*generated.module);
    CHECK(forwarded.instructions_removed > 0);

    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    const auto begin = text.find("define weak void @S_clear");
    REQUIRE(begin != std::string::npos);
    const auto end = text.find("\n}", begin);
    REQUIRE(end != std::string::npos);
    const auto body = text.substr(begin, end - begin);
    CHECK(body.find("load ptr<%S>, %this.addr") == std::string::npos);
    CHECK(body.find("store ptr<%S> %this, %this.addr") != std::string::npos);
}

TEST_CASE("a static const char pointer holds the literal's address") {
    // The address used to be written by a run-time store in this translation
    // unit's __krc_init_globals, which only runs for the file that defines main;
    // a pointer in any other file stayed null and the first strcpy faulted.
    const auto generated = generate_for(
        "static const char* kEnt = \"<*>\";\n"
        "const char* entity(void) { return kEnt; }\n",
        krc::target::TargetId::Kr32, false);
    REQUIRE(generated.module);
    const krc::ir::GlobalVariable* pointer = nullptr;
    for (const auto& global : generated.module->globals()) {
        if (global->name == "kEnt") {
            pointer = global.get();
        }
    }
    REQUIRE(pointer != nullptr);
    REQUIRE(pointer->initializer != nullptr);
    CHECK(pointer->initializer->kind == krc::ir::ValueKind::ConstantAddressArray);
    const auto* addresses =
        static_cast<const krc::ir::ConstantAddressArray*>(pointer->initializer);
    REQUIRE(addresses->elements.size() == 1);
    REQUIRE(addresses->elements.front() != nullptr);
    CHECK(addresses->elements.front()->kind == krc::ir::ValueKind::Global);
}

TEST_CASE("A class-template body placement-constructs its bound element type") {
    // `new (storage) T` in a member body is analysed while the instance's `T` is
    // bound. Lowering the body re-resolves the type-name node, so the type must
    // come from that analysis: the pattern's `int` stub made the placement new a
    // pointer bitcast with no constructor call, and a container then destroyed
    // elements that were never constructed (cpp_vector_objects' `live` counter).
    const auto generated = generate_cxx(R"SRC(
struct Item {
    int value;
    Item() : value(7) {}
};
template <typename T>
struct Box {
    void set(void* storage) { new (storage) T; }
};
int main() {
    char storage[16];
    Box<Item> box;
    box.set(storage);
    return 0;
}
)SRC");
    REQUIRE(generated.module);
    std::ostringstream out;
    krc::ir::print_module(*generated.module, out);
    const auto text = out.str();
    CHECK(text.find("call void @Item_ctor_0_value") != std::string::npos);
    CHECK(text.find("to ptr<i16>") == std::string::npos);
}
