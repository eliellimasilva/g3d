#pragma once
// Declarations shared by the parser and the validator. Not a public header: the public
// surface is include/g3d/model.hpp.
#include "g3d/model.hpp"

#include <string>
#include <string_view>
#include <utility>

namespace g3d {
void report(Document& doc, std::size_t line, std::string message,
            Diagnostic::Severity severity = Diagnostic::Severity::error);

/// A complete, finite decimal number — `end` must reach the end of the text, so "1.5x"
/// and "0.1.2" are rejected rather than silently truncated.
bool number_text(std::string_view text, double& out);

/// The §5 relative-path policy for archive-relative @src values.
bool safe_relative_path(std::string_view path, std::string& reason);

/// Semantic rules that need no bytes: value domains, §17 limits, and the arithmetic
/// between declarations. Called by parse() once the document is collected.
void validate(Document& doc);

/// BINARY.md byte checks for the declared pool. Called by load() on an otherwise valid
/// document; parse() deliberately never touches the filesystem.
void validate_pool_bytes(Document& doc);

/// Byte checks for pool bytes already read into memory (used by load_archive()).
void validate_pool_data(Document& doc, const std::vector<std::uint8_t>& data);
} // namespace g3d
