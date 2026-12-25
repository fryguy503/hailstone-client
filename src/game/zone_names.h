#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace hailstone::game {

// Names from the original client's zone table; empty for unknown ids. A server's own zone rows
// (set_zone_name_override) are answered before the table by every function here.
std::string zone_short_name(std::uint32_t zone_id);
std::string zone_long_name(std::uint32_t zone_id);
// A zone's id by its short name (any case), 0 when unknown.
std::uint32_t zone_id_by_short_name(std::string_view short_name);
// The zone's flags (EQZoneInfo +0x198, the zone table's), 0 for unknown ids.
std::uint32_t zone_flags(std::uint32_t zone_id);
// EQWorldData::ExpansionZone @0x7dc510: the zone's expansion (EQZoneInfo +8; 6 for the Lost Dungeons of Norrath
// adventures), 0 for unknown ids (ids above 1000 masked with 0x7fff).
std::uint32_t zone_expansion(std::uint32_t zone_id);
// Where nobody can tell the game time, the eqstr id of the line /time (@0x5207a0) says instead: 4036 in the Plane of
// Time (219 and 223), 12388 on Luclin (expansion 3), where the sun does not move. 0 in every other zone.
std::uint32_t no_game_time_string(std::uint32_t zone_id);
// EQWorldData::IsNewbieZone @0x7dc550: flag 0x2 (ids above 1000 masked with 0x7fff).
bool is_newbie_zone(std::uint32_t zone_id);

// ---- the server's zone rows (an extension past RoF2: the content feed, net/content_feed.h) ----
// A server's short name, long name and expansion for a zone id, over the table's or for an id it does not have. The
// flags stay the table's (0 for an id it lacks). While an id has a row, the table's own short name for it no longer
// finds it (zone_id_by_short_name). The rows are the process's, as the table is: the connection that set them takes
// them back when it leaves the server.
// Refused (false, nothing changes) for id 0, an empty short name, or a control character in either name.
bool set_zone_name_override(std::uint32_t zone_id, std::string_view short_name, std::string_view long_name,
                            std::uint32_t expansion);
// The server's row for the id gone: the table's names show again.
void erase_zone_name_override(std::uint32_t zone_id);
void clear_zone_name_overrides();
std::size_t zone_name_override_count();
// Changes whenever a zone's names may have changed: a caller that keeps one redoes it then.
std::uint64_t zone_names_revision();

} // namespace hailstone::game
