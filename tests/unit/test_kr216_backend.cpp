#include <doctest.h>

#include <string>

#include "backend/kr216_backend.h"
#include "ir/ir.h"
#include "krc/target/target.h"

using namespace krc::ir;

// Frame-slot assignment and value-kind handling for kr216 floating point.
//
// A floating-point SSA value is stored in a frame slot like any other scalar,
// but a ConstantFloat is not: it has no defining instruction, so the layout
// gives it no slot and each consumer materialises it where it is used. The
// optimiser forwards a float local's initialiser to its first use, so a
// conversion can reach the backend as `fpext f32 2.5 to f64`; a conversion that
// loads its operand by address instead of through the FP path then diagnoses
// "has no frame slot". These cases pin both halves: the result owns a slot of
// the target's width, and a constant operand is materialised rather than
// looked up.

namespace {

const krc::target::TargetProfile& kr216() {
    return krc::target::get_target(krc::target::TargetId::Kr216);
}

// Emits the module's assembly and returns it; a rejected module fails the test
// with the backend's own sentence, which names the value and the function.
std::string emit_assembly(const Module& module) {
    const krc::backend::Kr216Backend backend(module, kr216());
    std::string error;
    const auto assembly = backend.emit(error);
    REQUIRE_MESSAGE(assembly.has_value(), error);
    return *assembly;
}

}  // namespace

TEST_CASE("kr216 gives a 32-bit float value a four-byte frame slot") {
    Module module(krc::target::TargetId::Kr216);
    const auto f32 = module.types().float_type(32);
    auto* function = module.add_function(
        "scaled", module.types().function_type(f32, {f32}), Linkage::External);
    auto* parameter = function->add_parameter(f32, "value");
    auto* entry = function->add_block("entry");
    IRBuilder builder(module.types());
    builder.set_insert_point(entry);
    auto* sum = builder.create(Opcode::FAdd, f32, {parameter, parameter}, "sum");
    builder.create_ret(sum);

    const krc::backend::Kr216Backend backend(module, kr216());
    // The parameter occupies bytes [0, 4) and the f32 result [4, 8): a float is
    // a four-byte value in a two-byte-slot frame, not a two-byte one.
    CHECK(backend.frame_bytes(*function) == 8u);
}

TEST_CASE("kr216 gives a 64-bit float value an eight-byte frame slot") {
    Module module(krc::target::TargetId::Kr216);
    const auto f64 = module.types().float_type(64);
    auto* function = module.add_function(
        "widened", module.types().function_type(f64, {}), Linkage::External);
    auto* entry = function->add_block("entry");
    IRBuilder builder(module.types());
    builder.set_insert_point(entry);
    auto* sum = builder.create(Opcode::FAdd, f64,
                               {module.constant_float(f64, 1.5),
                                module.constant_float(f64, 2.5)},
                               "sum");
    builder.create_ret(sum);

    const krc::backend::Kr216Backend backend(module, kr216());
    // Only the fadd result owns a slot; the two constants own none, so the frame
    // is the f64 result's eight bytes.
    CHECK(backend.frame_bytes(*function) == 8u);
}

TEST_CASE("kr216 materialises a float constant operand of a conversion") {
    Module module(krc::target::TargetId::Kr216);
    const auto f32 = module.types().float_type(32);
    const auto f64 = module.types().float_type(64);
    const auto i16 = module.types().int_type(16);

    auto* extended = module.add_function(
        "extended", module.types().function_type(f64, {}), Linkage::External);
    auto* extended_entry = extended->add_block("entry");
    auto* narrowed = module.add_function(
        "narrowed", module.types().function_type(f32, {}), Linkage::External);
    auto* narrowed_entry = narrowed->add_block("entry");
    auto* truncated = module.add_function(
        "truncated", module.types().function_type(i16, {}), Linkage::External);
    auto* truncated_entry = truncated->add_block("entry");

    IRBuilder builder(module.types());
    builder.set_insert_point(extended_entry);
    auto* ext = builder.create(
        Opcode::FPExt, f64, {module.constant_float(f32, 2.5)}, "fpcast");
    builder.create_ret(ext);
    builder.set_insert_point(narrowed_entry);
    auto* narrow = builder.create(
        Opcode::FPTrunc, f32, {module.constant_float(f64, 3.25)}, "narrow");
    builder.create_ret(narrow);
    builder.set_insert_point(truncated_entry);
    auto* trunc = builder.create(
        Opcode::FPToSI, i16, {module.constant_float(f32, 2.5)}, "cast");
    builder.create_ret(trunc);

    const auto assembly = emit_assembly(module);
    // Each conversion pushes the constant's words and loads the value through
    // the FP register; the address-taking path this replaced is what diagnosed
    // the constant as having no slot.
    CHECK(assembly.find("FLDS F0, [R2]") != std::string::npos);
    CHECK(assembly.find("FLD F0, [R2]") != std::string::npos);
    CHECK(assembly.find("F2I R2, F0") != std::string::npos);

    // The constants consume no frame bytes: each conversion's own result is the
    // only slot its function has.
    const krc::backend::Kr216Backend backend(module, kr216());
    CHECK(backend.frame_bytes(*extended) == 8u);
    CHECK(backend.frame_bytes(*narrowed) == 4u);
    CHECK(backend.frame_bytes(*truncated) == 2u);
}
