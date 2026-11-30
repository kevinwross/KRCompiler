#include <filesystem>
#include <stdexcept>
#include <string>

#include "doctest.h"
#include "krc/frontend/source_manager.h"

using krc::frontend::LineColumn;
using krc::frontend::RecordedPathMap;
using krc::frontend::rewrite_recorded_path;
using krc::frontend::SourceLocation;
using krc::frontend::SourceManager;
using krc::frontend::validate_recorded_path_map;

TEST_CASE("source manager maps offsets to lines and columns") {
    SourceManager sources;
    const auto file = sources.add_buffer("test.c", "one\ntwo\nthree");

    CHECK(sources.file_count() == 1);
    CHECK(sources.file_name(file) == "test.c");

    const auto first = sources.line_column(sources.location(file, 0));
    CHECK(first.line == 1);
    CHECK(first.column == 1);

    const auto second = sources.line_column(sources.location(file, 4));
    CHECK(second.line == 2);
    CHECK(second.column == 1);

    const auto third = sources.line_column(sources.location(file, 8));
    CHECK(third.line == 3);
    CHECK(third.column == 1);

    CHECK(std::string(sources.line_text(sources.location(file, 4))) == "two");
    CHECK(std::string(sources.spelling(sources.location(file, 4), 3)) == "two");
}

TEST_CASE("source manager applies #line remapping") {
    SourceManager sources;
    const auto file = sources.add_buffer("test.c", "line one\nline two\nline three\n");
    sources.add_line_directive(file, 9, 2, 100);

    CHECK(sources.line_column(sources.location(file, 0)).line == 1);
    CHECK(sources.line_column(sources.location(file, 9)).line == 100);
    CHECK(sources.line_column(sources.location(file, 18)).line == 101);
}

TEST_CASE("source manager handles empty input and end of file") {
    SourceManager sources;
    const auto file = sources.add_buffer("empty.c", "");

    const auto location = sources.location(file, 0);
    CHECK(location.valid());
    CHECK(sources.line_column(location).line == 1);
    CHECK(sources.line_column(location).column == 1);
    CHECK(sources.line_text(location).empty());

    const auto beyond = sources.location(file, 100);
    CHECK(beyond.offset == 0);
}

TEST_CASE("source manager rejects invalid file ids") {
    SourceManager sources;
    const auto access = [&sources]() -> const auto& { return sources.file(0); };
    CHECK_THROWS_AS(access(), std::out_of_range);

    const auto invalid = sources.location(99, 0);
    CHECK_FALSE(invalid.valid());
    CHECK(sources.file_name(99).empty());
}

TEST_CASE("source manager tracks the include stack") {
    SourceManager sources;
    const auto main_file = sources.add_buffer("main.c", "int main(void) { return 0; }\n");
    const auto header = sources.add_buffer("header.h", "int value;\n");

    CHECK(sources.current_file() == SourceLocation::kInvalidFile);
    sources.push_include(main_file);
    sources.push_include(header);
    CHECK(sources.include_stack().size() == 2);
    CHECK(sources.current_file() == header);
    sources.pop_include();
    CHECK(sources.current_file() == main_file);
    sources.pop_include();
    CHECK(sources.current_file() == SourceLocation::kInvalidFile);
}

TEST_CASE("source manager reports a missing file") {
    SourceManager sources;
    std::string error;
    const auto file = sources.load_file("this-file-does-not-exist-krc-test.c", error);
    CHECK_FALSE(file.has_value());
    CHECK_FALSE(error.empty());
}

TEST_CASE("recorded path rewrite strips only an exact absolute root") {
    const auto base = std::filesystem::current_path();
    const auto root = base / "remap-root";
    const auto source = root / "src" / "prog.c";

    CHECK(rewrite_recorded_path(root.string(), source.string()) == "src/prog.c");
    // A trailing separator on the root names the same directory.
    CHECK(rewrite_recorded_path(
              root.string() + std::string(1, std::filesystem::path::preferred_separator),
              source.string()) == "src/prog.c");
    // A root that is a string prefix but not a path prefix does not match.
    CHECK(rewrite_recorded_path((base / "remap").string(), source.string()) ==
          source.string());
    // A path outside the root, an already-relative path, and a relative root all
    // pass through byte for byte.
    CHECK(rewrite_recorded_path(root.string(), (base / "other" / "prog.c").string()) ==
          (base / "other" / "prog.c").string());
    CHECK(rewrite_recorded_path(root.string(), "src/prog.c") == "src/prog.c");
    CHECK(rewrite_recorded_path("remap-root", source.string()) == source.string());
    CHECK(rewrite_recorded_path(root.string(), root.string()) == root.string());
    // `.` and `..` are removed lexically before the comparison; no directory has
    // to exist for the mapping to answer.
    CHECK(rewrite_recorded_path((base / "remap-root" / ".." / "remap-root").string(),
                                source.string()) == "src/prog.c");
}

TEST_CASE("source manager records a rewritten debug path and keeps the physical one") {
    const auto root = std::filesystem::current_path() / "recorded-root";
    const auto name = (root / "src" / "prog.c").string();

    SourceManager rooted;
    rooted.set_recorded_source_root(root.string());
    const auto file = rooted.add_buffer(name, "int main(void) { return 0; }\n");
    const auto location = rooted.location(file, 0);
    CHECK(std::string(rooted.file_name(location)) == name);
    CHECK(rooted.recorded_file_name(location) == "src/prog.c");

    SourceManager plain;
    const auto plain_file = plain.add_buffer(name, "int main(void) { return 0; }\n");
    CHECK(plain.recorded_file_name(plain.location(plain_file, 0)) == name);
}

TEST_CASE("recorded path rewrite maps an external root to a stable token") {
    const auto base = std::filesystem::current_path();
    const auto repo = base / "checkout";
    const auto sysroot = repo / "build" / "host-preset" / "stage" / "sysroot";
    const std::vector<RecordedPathMap> maps{{sysroot.string(), "sysroot"}};

    // A header under the mapped root records the token and the root-relative
    // remainder, with `/` separators whatever the host's preferred separator is.
    CHECK(rewrite_recorded_path(std::string{}, maps,
                                (sysroot / "include" / "stdarg.h").string()) ==
          "sysroot/include/stdarg.h");
    // A token may be a relative path, not only a single component.
    const std::vector<RecordedPathMap> nested_token{{sysroot.string(), "external/libc"}};
    CHECK(rewrite_recorded_path(std::string{}, nested_token,
                                (sysroot / "include" / "stdlib.h").string()) ==
          "external/libc/include/stdlib.h");
    // Relative paths are never rewritten, so the compile-time and link-time
    // stages compose.
    CHECK(rewrite_recorded_path(std::string{}, maps, "sysroot/include/stdarg.h") ==
          "sysroot/include/stdarg.h");
    // A path outside every mapped root is copied unchanged.
    CHECK(rewrite_recorded_path(std::string{}, maps, (base / "other" / "prog.c").string()) ==
          (base / "other" / "prog.c").string());
    // A root that is a string prefix but not a path prefix does not match.
    CHECK(rewrite_recorded_path(std::string{}, maps,
                                (base / "checkout" / "build" / "host-preset" / "stage" /
                                 "sysrootless" / "prog.c")
                                    .string()) ==
          (base / "checkout" / "build" / "host-preset" / "stage" / "sysrootless" /
           "prog.c")
              .string());
}

TEST_CASE("recorded path maps are tried in order and compose with the source root") {
    const auto base = std::filesystem::current_path();
    const auto repo = base / "checkout";
    const auto sysroot = repo / "build" / "stage" / "sysroot";

    // A nested root passed first wins over the enclosing source root, which is
    // what keeps a staged sysroot from becoming `build/<preset>/stage/sysroot/...`.
    const std::vector<RecordedPathMap> maps{{sysroot.string(), "sysroot"}};
    CHECK(rewrite_recorded_path(repo.string(), maps,
                                (sysroot / "include" / "stdio.h").string()) ==
          "sysroot/include/stdio.h");
    // A non-mapped path under the source root takes the root rewrite instead.
    CHECK(rewrite_recorded_path(repo.string(), maps,
                                (repo / "src" / "prog.c").string()) == "src/prog.c");
    // A non-mapped external root stays absolute even with a source root.
    CHECK(rewrite_recorded_path(repo.string(), maps, (base / "elsewhere" / "x.h").string()) ==
          (base / "elsewhere" / "x.h").string());

    // Two maps: the first matching entry wins, in the order they were given.
    const std::vector<RecordedPathMap> ordered{{sysroot.string(), "sysroot"},
                                               {repo.string(), "repo"}};
    CHECK(rewrite_recorded_path(std::string{}, ordered,
                                (sysroot / "include" / "stdio.h").string()) ==
          "sysroot/include/stdio.h");
    CHECK(rewrite_recorded_path(std::string{}, ordered,
                                (repo / "src" / "prog.c").string()) == "repo/src/prog.c");
}

TEST_CASE("root-map validation requires an absolute source and a portable token") {
    const auto base = std::filesystem::current_path();
    const auto from = (base / "stage" / "sysroot").string();
    std::string error;

    CHECK(validate_recorded_path_map({from, "sysroot"}, error));
    CHECK(error.empty());

    CHECK_FALSE(validate_recorded_path_map({"relative/dir", "sysroot"}, error));
    CHECK(error.find("must be an absolute path") != std::string::npos);

    CHECK_FALSE(validate_recorded_path_map({from, ""}, error));
    CHECK(error.find("must not be empty") != std::string::npos);

    CHECK_FALSE(validate_recorded_path_map({from, (base / "token").string()}, error));
    CHECK(error.find("must be relative") != std::string::npos);

    // A `..` that lexical normalisation cannot cancel is refused; `.` components
    // are removed by the normalisation, so `a/./b` is a valid relative token.
    CHECK_FALSE(validate_recorded_path_map({from, "../escape"}, error));
    CHECK(error.find("'.' or '..'") != std::string::npos);
    CHECK(validate_recorded_path_map({from, "a/./b"}, error));
}

TEST_CASE("source manager records a token-mapped header path") {
    const auto base = std::filesystem::current_path();
    const auto sysroot = base / "recorded-sysroot";
    const auto header = (sysroot / "include" / "array").string();
    const auto source = (base / "checkout" / "src" / "prog.cpp").string();

    SourceManager sources;
    sources.set_recorded_source_root((base / "checkout").string());
    sources.set_recorded_path_maps({{sysroot.string(), "sysroot"}});
    const auto header_file = sources.add_buffer(header, "// std::array\n");
    const auto source_file = sources.add_buffer(source, "int main() { return 0; }\n");

    const auto header_location = sources.location(header_file, 0);
    const auto source_location = sources.location(source_file, 0);
    // Diagnostics and __FILE__ keep the physical path; only the debug record is
    // mapped.
    CHECK(std::string(sources.file_name(header_location)) == header);
    CHECK(sources.recorded_file_name(header_location) == "sysroot/include/array");
    CHECK(sources.recorded_file_name(source_location) == "src/prog.cpp");
}
