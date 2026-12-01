#include <array>
#include <cstdint>
#include <fstream>
#include <iterator>
#include <span>
#include <string>
#include <string_view>

#include "doctest.h"
#include "krc/vmcli/help.h"
#include "krc/vmcli/parse.h"
#include "krc/vmcli/schema.h"
#include "krc/vmcli/spec.h"
#include "krc/vmcli/version.h"

namespace {

using krc::vmcli::AliasSpec;
using krc::vmcli::OptionClass;
using krc::vmcli::OptionSpec;
using krc::vmcli::ParseCode;
using krc::vmcli::ParseResult;
using krc::vmcli::VmId;
using krc::vmcli::VmSpec;

[[nodiscard]] const VmSpec& vm_by_id(std::string_view id) {
    for (const VmSpec& vm : krc::vmcli::kVms) {
        if (vm.id == id) {
            return vm;
        }
    }
    return krc::vmcli::kVms[0];
}

[[nodiscard]] std::string read_fixture(const char* relative) {
    const std::string path = std::string(KRC_SOURCE_DIR) + "/" + relative;
    std::ifstream file(path, std::ios::binary);
    REQUIRE_MESSAGE(file.good(), "cannot open fixture: " << path);
    return std::string(std::istreambuf_iterator<char>(file),
                       std::istreambuf_iterator<char>());
}

// A two-row extension table for the synthetic spec, so the help golden covers a
// flag and a valued extension without depending on any real VM's table.
constexpr std::array<OptionSpec, 2> kSyntheticExtensions{{
    krc::vmcli::option("--synth.alpha", OptionClass::Extension,
                       krc::vmcli::kFlagValue, krc::vmcli::kVmKr32, "enable alpha"),
    krc::vmcli::option("--synth.beta", OptionClass::Extension,
                       krc::vmcli::kCountValue, krc::vmcli::kVmKr32, "beta count",
                       krc::vmcli::defaults("7")),
}};

constexpr VmSpec kSyntheticVm = krc::vmcli::make_vm(
    "synth", "SYNTH", "a .synth image", VmId::Kr32, "ticks", kSyntheticExtensions,
    krc::vmcli::legacy_exit_codes(9, 9, 2, 9, "synthetic"));

// The generated help for kSyntheticVm with no aliases. The golden is the whole
// text: a column change or an added option is a visible, reviewed diff.
constexpr std::string_view kSyntheticHelpGolden = R"(usage: synth vm <image> [options] [-- guest args]

Run a SYNTH image (a .synth image).

Common options:
  -h, --help                    print the generated help and exit
  --version                     print the version tuple and exit
  --dump-schema                 print the surface-1 schema document and exit
  --base <addr>                 load a flat image at this address (default: 0x10000)
  --max-steps <n>               stop after this many units; 0 means no limit (unit: ticks; default: 1000000)
  --console                     use stdin and stdout as the guest console and stop at end of input
  --symbols <path>              label a trap report from a `krc --dump-symbols` listing
  --trace                       print an instruction trace
  --stats                       print the execution totals when the run stops
  --watch <addr>                report every write to a word at this address
  --break <addr>                dump state when the PC reaches this address
  --break-max <n>               stop after this many --break hits (default: 1)
  --watch-page <addr>           report every write inside the page containing this address
  --watch-fp                    report every frame-pointer change
  --console-input <text>        queue text on the console input device
  --console-inputfile <path>    queue a file's bytes on the console input device
  --exit-policy <legacy|family> choose the exit-status policy; legacy is the default (default: legacy)

synth options:
  --synth.alpha                 enable alpha
  --synth.beta <n>              beta count (default: 7)

Aliases (deprecated; removed at next major release):
  (none)

surface: krvm surface 1
)";

}  // namespace

TEST_CASE("vmcli: the surface token is the frozen contract") {
    CHECK(krc::vmcli::kSurface == "krvm surface 1");
    CHECK(krc::vmcli::kSurfaceVersion == 1);
    CHECK(krc::vmcli::kSchemaDocument == "krvm-surface-1");
    CHECK(krc::vmcli::kSchemaVersion == 1);
    CHECK(krc::vmcli::kAliasRemoval == "next major release");
    CHECK(krc::vmcli::versionText() == "krvm surface 1 (schema 1)");
    CHECK(krc::vmcli::kVms.size() == 4);
}

TEST_CASE("vmcli: the 49 spellings each resolve to exactly one surface-1 name") {
    using krc::vmcli::find_option;
    using krc::vmcli::kSpellings;

    CHECK(kSpellings.size() == 49);

    std::size_t deprecated = 0;
    for (const AliasSpec& row : kSpellings) {
        CAPTURE(row.spelling);
        CHECK_FALSE(row.spelling.empty());
        CHECK_FALSE(row.canonical.empty());
        if (row.deprecated()) {
            ++deprecated;
        }
        std::size_t targets = 0;
        for (const VmSpec& vm : krc::vmcli::kVms) {
            const std::string_view target = row.target_for(vm.id_value);
            if ((row.vms & krc::vmcli::vm_bit(vm.id_value)) == 0) {
                CHECK(target.empty());
                continue;
            }
            // The row maps to exactly one declared name on every VM it covers.
            REQUIRE_FALSE(target.empty());
            CHECK(find_option(vm, target) != nullptr);
            ++targets;
            if (target.rfind("--", 0) == 0 && target.find('.') != std::string_view::npos) {
                const std::string own_prefix = "--" + std::string(vm.id) + ".";
                CAPTURE(target);
                CHECK(target.rfind(own_prefix, 0) == 0);
            }
            const krc::vmcli::ResolvedOption resolved =
                krc::vmcli::resolve(vm, row.spelling);
            CHECK(resolved.found());
            CHECK(resolved.canonical == target);
            CHECK(resolved.deprecated == row.deprecated());
        }
        CHECK(targets >= 1);
    }
    CHECK(deprecated == 33);
}

TEST_CASE("vmcli: strict numeric validation accepts and rejects") {
    using krc::vmcli::NumberStatus;
    using krc::vmcli::parse_unsigned;
    using krc::vmcli::parse_value;

    CHECK(parse_unsigned("0", 100).status == NumberStatus::Ok);
    CHECK(parse_unsigned("0", 100).value == 0);
    CHECK(parse_unsigned("100", 100).status == NumberStatus::Ok);
    CHECK(parse_unsigned("100", 100).value == 100);
    CHECK(parse_unsigned("0x10", 255).value == 16);
    CHECK(parse_unsigned("18446744073709551615", 0xFFFF'FFFF'FFFF'FFFFull).status ==
          NumberStatus::Ok);

    // The rejection table: empty, sign, hexadecimal without digits, trailing
    // junk, whitespace, and an out-of-range value.
    CHECK(parse_unsigned("", 100).status == NumberStatus::Empty);
    CHECK(parse_unsigned("+1", 100).status == NumberStatus::Sign);
    CHECK(parse_unsigned("-1", 100).status == NumberStatus::Sign);
    CHECK(parse_unsigned("0x", 100).status == NumberStatus::MissingDigits);
    CHECK(parse_unsigned("0xG", 100).status == NumberStatus::TrailingJunk);
    CHECK(parse_unsigned("0xG", 100).position == 2);
    CHECK(parse_unsigned("12z", 100).status == NumberStatus::TrailingJunk);
    CHECK(parse_unsigned("12z", 100).position == 2);
    CHECK(parse_unsigned(" 1", 100).status == NumberStatus::Whitespace);
    CHECK(parse_unsigned("1 ", 100).status == NumberStatus::Whitespace);
    CHECK(parse_unsigned("101", 100).status == NumberStatus::OutOfRange);
    CHECK(parse_unsigned("0x100", 255).status == NumberStatus::OutOfRange);
    CHECK(parse_unsigned("18446744073709551616", 0xFFFF'FFFF'FFFF'FFFFull).status ==
          NumberStatus::OutOfRange);

    // The value specs apply the same rules and their own maximum.
    CHECK(parse_value(krc::vmcli::kAddressValue, "0x10000").status == NumberStatus::Ok);
    CHECK(parse_value(krc::vmcli::kAddressValue, "").status == NumberStatus::Empty);
    CHECK(parse_value(krc::vmcli::kAddressValue, "0x100000000").status ==
          NumberStatus::OutOfRange);
    CHECK(parse_value(krc::vmcli::kSuffixedSizeValue, "0").value == 0);
    CHECK(parse_value(krc::vmcli::kSuffixedSizeValue, "5M").value == 5u * 1024u * 1024u);
    CHECK(parse_value(krc::vmcli::kSuffixedSizeValue, "1G").value == 1024ull * 1024ull * 1024ull);
    CHECK(parse_value(krc::vmcli::kSuffixedSizeValue, "1T").status ==
          NumberStatus::TrailingJunk);
    CHECK(parse_value(krc::vmcli::kTextValue, "").status == NumberStatus::Empty);
    CHECK(parse_value(krc::vmcli::kTextValue, "x").status == NumberStatus::Ok);
}

TEST_CASE("vmcli: the suggestion threshold is two edits") {
    using krc::vmcli::edit_distance;
    using krc::vmcli::kSuggestionThreshold;
    using krc::vmcli::suggest;

    constexpr std::array<std::string_view, 3> candidates{
        "--max-steps", "--base", "--console"};

    CHECK(kSuggestionThreshold == 2);
    CHECK(edit_distance("--max-step", "--max-steps") == 1);
    CHECK(edit_distance("", "--base") == 6);
    CHECK(edit_distance("--mix-steXs", "--max-steps") == 2);
    CHECK(edit_distance("--mix-stXXs", "--max-steps") == 3);
    CHECK(suggest("--max-step", candidates) == "--max-steps");
    CHECK(suggest("--mix-steXs", candidates) == "--max-steps");   // two edits: accepted
    CHECK(suggest("--mix-stXXs", candidates).empty());            // three edits: silent
    CHECK(suggest("--zzzzzzz", candidates).empty());
    CHECK(suggest("--base", candidates).empty());  // an exact match is not a typo
    CHECK(suggest("--x", candidates).empty());     // shorter than the threshold
    CHECK(suggest("--max-step", std::span<const std::string_view>{}).empty());
}

TEST_CASE("vmcli: a foreign namespace is a named error") {
    using krc::vmcli::format_error;
    using krc::vmcli::parse;

    const VmSpec& kr32 = vm_by_id("kr32");
    constexpr std::array<std::string_view, 2> foreign{"image.kr32", "--kr16.raw"};
    const ParseResult result = parse(kr32, foreign);
    CHECK(result.code == ParseCode::ForeignNamespace);
    CHECK(result.error.foreign_vm == "kr16");
    CHECK(format_error(kr32, result.error) ==
          "kr32: '--kr16.raw' is a kr16 option, not valid for kr32");

    // The namespace is foreign even when the other VM does not declare the name.
    constexpr std::array<std::string_view, 2> fake{"image.kr32", "--kr16.bogus"};
    CHECK(parse(kr32, fake).code == ParseCode::ForeignNamespace);

    // An unknown name inside the VM's own namespace stays an unknown option.
    constexpr std::array<std::string_view, 2> own{"image.kr32", "--kr32.raw"};
    const ParseResult own_result = parse(kr32, own);
    CHECK(own_result.code == ParseCode::UnknownOption);

    // A namespace that does not exist is an unknown option, not a foreign one.
    constexpr std::array<std::string_view, 2> invented{"image.kr32", "--kr99.raw"};
    CHECK(parse(kr32, invented).code == ParseCode::UnknownOption);
}

TEST_CASE("vmcli: the parser resolves aliases, values and guest arguments") {
    using krc::vmcli::format_error;
    using krc::vmcli::parse;
    using krc::vmcli::deprecation_warning;

    const VmSpec& kr32 = vm_by_id("kr32");
    const VmSpec& kr216 = vm_by_id("kr216");
    const VmSpec& kr16 = vm_by_id("kr16");

    constexpr std::array<std::string_view, 8> full{
        "image.kr32", "--max-steps", "5", "--kr32.arg", "x", "--", "--help", "tail"};
    const ParseResult parsed = parse(kr32, full);
    REQUIRE(parsed.code == ParseCode::Ok);
    CHECK(parsed.image == "image.kr32");
    REQUIRE(parsed.find("--max-steps") != nullptr);
    CHECK(parsed.find("--max-steps")->value == "5");
    REQUIRE(parsed.find("--kr32.arg") != nullptr);
    CHECK(parsed.find("--kr32.arg")->value == "x");
    REQUIRE(parsed.guest_args.size() == 2);
    CHECK(parsed.guest_args[0] == "--help");
    CHECK(parsed.guest_args[1] == "tail");
    CHECK(parsed.warnings.empty());

    // A deprecated spelling maps to the canonical name and warns once.
    constexpr std::array<std::string_view, 3> old_budget{
        "image.kr216", "--max-instructions", "5"};
    const ParseResult deprecated = parse(kr216, old_budget);
    REQUIRE(deprecated.code == ParseCode::Ok);
    REQUIRE(deprecated.find("--max-steps") != nullptr);
    CHECK(deprecated.find("--max-steps")->value == "5");
    CHECK(deprecated.find("--max-steps")->deprecated);
    REQUIRE(deprecated.warnings.size() == 1);
    const std::string expected_warning =
        "kr216: '--max-instructions' is deprecated; use '--max-steps' (removed at next major release)";
    CHECK(deprecated.warnings[0] == expected_warning);
    CHECK(deprecation_warning(kr216, *deprecated.find("--max-steps")) == expected_warning);

    // The three --input meanings are resolved per VM.
    constexpr std::array<std::string_view, 3> kr32_input{"image.kr32", "--input", "hi"};
    REQUIRE(parse(kr32, kr32_input).find("--console-input") != nullptr);
    constexpr std::array<std::string_view, 3> kr232_input{"image.kr232", "--input", "hi"};
    REQUIRE(parse(vm_by_id("kr232"), kr232_input).find("--display-input") != nullptr);
    constexpr std::array<std::string_view, 3> kr16_input{"image.kr16", "--input", "keys.txt"};
    REQUIRE(parse(kr16, kr16_input).find("--keyboard-inputfile") != nullptr);

    // The budget unit stays per-VM while the spelling is common.
    CHECK(kr16.budget_unit == "cycles");
    CHECK(kr32.budget_unit == "instructions");
}

TEST_CASE("vmcli: parser diagnostics name the fault") {
    using krc::vmcli::format_error;
    using krc::vmcli::parse;

    const VmSpec& kr32 = vm_by_id("kr32");

    constexpr std::array<std::string_view, 0> no_image{};
    const ParseResult missing = parse(kr32, no_image);
    CHECK(missing.code == ParseCode::MissingImage);
    CHECK(format_error(kr32, missing.error) == "kr32: vm needs an image path");

    constexpr std::array<std::string_view, 2> missing_value{"image.kr32", "--max-steps"};
    const ParseResult missing_option = parse(kr32, missing_value);
    CHECK(missing_option.code == ParseCode::MissingValue);
    CHECK(format_error(kr32, missing_option.error) ==
          "kr32: option '--max-steps' needs a value (<n>)");

    constexpr std::array<std::string_view, 3> bad_number{
        "image.kr32", "--max-steps", "x2"};
    const ParseResult invalid = parse(kr32, bad_number);
    CHECK(invalid.code == ParseCode::InvalidValue);
    CHECK(format_error(kr32, invalid.error) ==
          "kr32: invalid value for '--max-steps': 'x2' (unexpected character 'x')");

    constexpr std::array<std::string_view, 3> out_of_range{
        "image.kr32", "--base", "0x100000000"};
    const ParseResult range = parse(kr32, out_of_range);
    CHECK(range.code == ParseCode::InvalidValue);
    CHECK(format_error(kr32, range.error) ==
          "kr32: invalid value for '--base': '0x100000000' (out of range: at most 4294967295)");

    constexpr std::array<std::string_view, 2> empty_path{"image.kr32", "--symbols"};
    CHECK(parse(kr32, empty_path).code == ParseCode::MissingValue);

    constexpr std::array<std::string_view, 2> two_images{"one.kr32", "two.kr32"};
    const ParseResult positional = parse(kr32, two_images);
    CHECK(positional.code == ParseCode::UnexpectedPositional);
    CHECK(format_error(kr32, positional.error) ==
          "kr32: unexpected argument 'two.kr32'; the image is the only positional argument");

    constexpr std::array<std::string_view, 3> bad_enum{
        "image.kr32", "--exit-policy", "strict"};
    const ParseResult enumeration = parse(kr32, bad_enum);
    CHECK(enumeration.code == ParseCode::InvalidValue);
    CHECK(format_error(kr32, enumeration.error) ==
          "kr32: invalid value for '--exit-policy': 'strict' (expected one of legacy|family)");

    constexpr std::array<std::string_view, 2> typo{"image.kr32", "--max-step"};
    const ParseResult suggestion = parse(kr32, typo);
    CHECK(suggestion.code == ParseCode::UnknownOption);
    CHECK(suggestion.error.suggestion == "--max-steps");
    CHECK(format_error(kr32, suggestion.error) ==
          "kr32: unknown option '--max-step'; did you mean '--max-steps'?");
}

TEST_CASE("vmcli: informational options stop parsing") {
    using krc::vmcli::parse;

    const VmSpec& kr32 = vm_by_id("kr32");
    constexpr std::array<std::string_view, 2> help{"image.kr32", "--help"};
    CHECK(parse(kr32, help).code == ParseCode::Help);
    constexpr std::array<std::string_view, 2> short_help{"image.kr32", "-h"};
    CHECK(parse(kr32, short_help).code == ParseCode::Help);
    constexpr std::array<std::string_view, 2> version{"image.kr32", "--version"};
    CHECK(parse(kr32, version).code == ParseCode::Version);
    constexpr std::array<std::string_view, 2> dump{"image.kr32", "--dump-schema"};
    CHECK(parse(kr32, dump).code == ParseCode::DumpSchema);

    // Everything after `--` is a guest argument, so it cannot be help.
    constexpr std::array<std::string_view, 3> guest{"image.kr32", "--", "--help"};
    CHECK(parse(kr32, guest).code == ParseCode::Ok);
}

TEST_CASE("vmcli: help is generated from a synthetic VmSpec and matches its golden") {
    const std::string actual =
        krc::vmcli::help_text(kSyntheticVm, std::span<const AliasSpec>{});
    CHECK(actual == kSyntheticHelpGolden);
    CHECK(actual.find("usage: synth vm <image> [options] [-- guest args]") == 0);
    CHECK(actual.find("krvm surface 1") != std::string::npos);
    CHECK(actual.find("--synth.alpha") != std::string::npos);
    CHECK(actual.find("(unit: ticks; default: 1000000)") != std::string::npos);
}

TEST_CASE("vmcli: the schema document matches the checked-in byte golden") {
    const std::string expected = read_fixture("tests/fixtures/vmcli/surface1.json");
    const std::string actual = krc::vmcli::schema_json();
    CHECK(actual == expected);
    CHECK(actual.back() == '\n');
    CHECK(actual.find("\"surface\": \"krvm surface 1\"") != std::string::npos);
}

TEST_CASE("vmcli: the generated output is deterministic") {
    CHECK(krc::vmcli::schema_json() == krc::vmcli::schema_json());
    CHECK(krc::vmcli::help_text(krc::vmcli::kVms[0]) ==
          krc::vmcli::help_text(krc::vmcli::kVms[0]));
    // A second render must not depend on the first: render a different VM in
    // between and compare again.
    const std::string first = krc::vmcli::schema_json();
    (void)krc::vmcli::help_text(krc::vmcli::kVms[3]);
    const std::string second = krc::vmcli::schema_json();
    CHECK(first == second);
    // Every output line ends with a bare newline: no platform line endings leak in.
    CHECK(first.find('\r') == std::string::npos);
    CHECK(krc::vmcli::help_text(krc::vmcli::kVms[0]).find('\r') == std::string::npos);
}
