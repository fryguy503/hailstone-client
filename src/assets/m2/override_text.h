#pragma once

// The M2 extension's override files (docs/m2-models.md "Override files"): m2/eq_item_model_overrides.txt and the spell
// files. Each is blocks of lines:
//   [<kind> <number>]     starts a block, to the next header; the number is 1 to 2,147,483,647
//   <key> = <value>       a setting of the block
//   # ...                 a comment, to the end of the line
// Kinds and keys are matched in any case; blank lines and spaces around words do not count.

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

namespace hailstone::assets {

struct OverrideKey {
    std::size_t line = 0;
    std::string key; // lower case
    std::string value;
};

struct OverrideBlock {
    std::size_t line = 0;
    std::string kind; // lower case
    std::int32_t number = 0;
    std::vector<OverrideKey> keys;
};

// The blocks of `text`, in order. Each problem adds a message ("line 3: ...") to `problems`:
//   - a header that does not read ([kind number], the number 1 or more): its lines are skipped, to the next header;
//   - a line before the first header, or one that is not key = value: that line is skipped;
//   - a header given again: the later block is the one kept.
std::vector<OverrideBlock> parse_override_blocks(std::string_view text, std::vector<std::string>* problems = nullptr);

// The blocks of `text` whose header's number is `first` or more, as they are written (their comments and spacing
// kept), each from its header to the next header or the end: what a tool that writes the file again keeps of it.
std::string override_blocks_from(std::string_view text, std::int64_t first);

// A value as a finite number, or three of them ("x y z"); nullopt when it is not one.
std::optional<float> override_float(std::string_view value);
std::optional<glm::vec3> override_vec3(std::string_view value);
// A value as a whole number from 1 to 2,147,483,647, or nullopt.
std::optional<std::int32_t> override_number(std::string_view value);
// yes / no (also true / false, 1 / 0, on / off), or nullopt.
std::optional<bool> override_yes_no(std::string_view value);

} // namespace hailstone::assets
