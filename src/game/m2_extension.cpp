// The M2 models extension (docs/m2-models.md, core/extensions.h): models in the M2 format, read from a folder of
// MPQ archives the texture pack names (its m2/assets.txt). It opens the archives (assets/mpq/mpq_archive_set.h),
// decodes BLP textures (assets/blp/blp.h), draws M2 models in zones and in hand (assets/m2/m2_models.h), draws spawns
// as M2 creatures (assets/m2/m2_creatures.h) and plays M2 models as spell effects (game/m2_effects.h). WMO models
// will be an extension of their own. Its entry is in game/, below which the effect hook lies.

#include "assets/blp/blp.h"
#include "assets/m2/m2_creatures.h"
#include "assets/m2/m2_models.h"
#include "game/m2_effects.h"
#include "core/config.h"
#include "core/extensions.h"
#include "core/log.h"

namespace hailstone::extensions {

void m2_start() {
    if (!assets::register_blp_decoder())
        log::warn("m2: the texture decoder list is full: BLP textures will not decode");
    if (!assets::register_m2_models())
        log::warn("m2: a model loader or zone hook list is full: M2 models will not be drawn");
    if (!assets::register_m2_creatures())
        log::warn("m2: the actor model source list is full: M2 creatures will not be drawn");
    if (!game::register_m2_effects())
        log::warn("m2: the effect source list is full: M2 spell effects will not play");
}

void m2_configure(const Config& config) {
    // The archive folder is the texture pack's (its m2/assets.txt, assets::pack_archives); hailstone.ini's
    // assets.mpq of before is no longer read. Said once, so a player who set it knows where it went.
    static bool said = false;
    if (!said && (!config.get_string("assets.mpq").empty() || !config.get_string("assets.mpq_locale").empty())) {
        said = true;
        log::warn("hailstone.ini assets.mpq is no longer read: name the archive folder as mpq = <folder> in the "
                  "texture pack's m2/assets.txt (docs/m2-models.md \"The archive folder\")");
    }
}

} // namespace hailstone::extensions
