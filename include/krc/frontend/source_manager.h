#pragma once

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace krc::frontend {

struct SourceLocation {
    static constexpr std::uint32_t kInvalidFile = std::numeric_limits<std::uint32_t>::max();

    std::uint32_t file_id = kInvalidFile;
    std::uint32_t offset = 0;

    [[nodiscard]] bool valid() const noexcept { return file_id != kInvalidFile; }
    friend bool operator==(const SourceLocation&, const SourceLocation&) = default;
};

struct LineColumn {
    std::uint32_t line = 1;
    std::uint32_t column = 1;

    friend bool operator==(const LineColumn&, const LineColumn&) = default;
};

struct LineDirective {
    std::uint32_t offset = 0;
    std::uint32_t next_physical_line = 1;
    std::uint32_t virtual_line = 1;
    std::string file_name;
};

// Rewrites `path` to the portable form a debug record carries (ADR 0020): when
// `root` is non-empty, both are absolute, and `path` is lexically under `root`,
// the result is the `/`-separated path relative to `root`; every other path --
// relative already, outside the root, or matched only as a string prefix rather
// than a path component -- is returned unchanged.
//
// The mapping is lexical only. It never touches the filesystem, the working
// directory, the environment or the case of a component, so two hosts that pass
// their own roots get the same relative path for the same source, and a path
// with no root returns exactly the input bytes.
[[nodiscard]] std::string rewrite_recorded_path(std::string_view root,
                                                std::string_view path);

class SourceFile {
public:
    SourceFile(std::uint32_t id, std::string name, std::string text);

    [[nodiscard]] std::uint32_t id() const noexcept { return id_; }
    [[nodiscard]] const std::string& name() const noexcept { return name_; }
    [[nodiscard]] const std::string& text() const noexcept { return text_; }
    [[nodiscard]] std::uint32_t size() const noexcept {
        return static_cast<std::uint32_t>(text_.size());
    }

    [[nodiscard]] LineColumn line_column(std::uint32_t offset) const;
    [[nodiscard]] std::uint32_t physical_line(std::uint32_t offset) const;
    [[nodiscard]] std::string_view line_text(std::uint32_t offset) const;
    [[nodiscard]] std::string_view display_name(std::uint32_t offset) const;
    void add_line_directive(std::uint32_t offset, std::uint32_t next_physical_line,
                            std::uint32_t virtual_line, std::string file_name = {});

private:
    std::uint32_t id_;
    std::string name_;
    std::string text_;
    std::vector<std::uint32_t> line_starts_;
    std::vector<LineDirective> line_directives_;
};

class SourceManager {
public:
    std::uint32_t add_buffer(std::string name, std::string text);
    std::optional<std::uint32_t> load_file(const std::filesystem::path& path, std::string& error);

    [[nodiscard]] const SourceFile& file(std::uint32_t id) const;
    [[nodiscard]] std::size_t file_count() const noexcept { return files_.size(); }

    [[nodiscard]] SourceLocation location(std::uint32_t file_id, std::uint32_t offset) const;
    [[nodiscard]] LineColumn line_column(SourceLocation location) const;
    [[nodiscard]] std::uint32_t physical_line(SourceLocation location) const;
    [[nodiscard]] std::string_view spelling(SourceLocation location, std::uint32_t length) const;
    [[nodiscard]] std::string_view line_text(SourceLocation location) const;
    [[nodiscard]] std::string_view file_name(std::uint32_t file_id) const;
    [[nodiscard]] std::string_view file_name(SourceLocation location) const;

    // The root rewritten out of recorded debug paths (ADR 0020). Empty leaves
    // `recorded_file_name` equal to `file_name`. Set it before the first buffer
    // is added; the compiler sets it from `Options::source_root`.
    void set_recorded_source_root(std::string root);
    // The path a debug record carries for `location`: `file_name(location)`
    // mapped through `rewrite_recorded_path` with the recorded root. Diagnostics
    // and `__FILE__` keep the physical path, which is what the user typed.
    [[nodiscard]] std::string recorded_file_name(SourceLocation location) const;

    void add_line_directive(std::uint32_t file_id, std::uint32_t offset,
                            std::uint32_t next_physical_line, std::uint32_t virtual_line,
                            std::string file_name = {});

    void push_include(std::uint32_t file_id);
    void pop_include() noexcept;
    [[nodiscard]] std::span<const std::uint32_t> include_stack() const noexcept {
        return include_stack_;
    }
    [[nodiscard]] std::uint32_t current_file() const noexcept {
        return include_stack_.empty() ? SourceLocation::kInvalidFile : include_stack_.back();
    }

private:
    std::vector<SourceFile> files_;
    std::vector<std::uint32_t> include_stack_;
    std::string recorded_source_root_;
};

}  // namespace krc::frontend
