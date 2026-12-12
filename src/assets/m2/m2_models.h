#pragma once

// M2 models in zones (docs/m2-models.md "Models in zones"), for the M2 extension: the look only, as the glTF model
// overrides are (assets/model_overrides.h); collision, picking and every rule keep the zone's own meshes.
//
// In the texture pack's models/<zone>/ folder:
//   - <object>.m2: an M2 file (its <object>00.skin beside it) drawn in place of the zone object of that name, as a
//     .glb is;
//   - <object>.m2ref: a few lines naming an M2 (in the archive folder, the pack's m2/assets.txt, or a file beside
//     it) with a scale and a turn, drawn in place of that object;
//   - placements.txt: objects added to the zone, each a model file of that folder (.m2, .m2ref or .glb) at a place
//     in the zone's frame. An added object is drawn only: nothing collides with it.
// The models' BLP textures are read from the archive folder, else from a file of the same name in that models
// folder, and given to the zone (Zone::generated_files) when it loads.

#include <array>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

#include <glm/glm.hpp>

#include "assets/dbc/db2_defs.h"
#include "assets/dbc/dbc.h"
#include "assets/item_model_hooks.h"
#include "assets/model_overrides.h"
#include "assets/mpq/mpq_archive_set.h"


namespace hailstone::assets {

class MpqArchiveSet;

// An .m2ref file: key = value lines; '#' starts a comment.
//   model = <name in the archive folder>    or    file = <an .m2 beside the .m2ref>
//   scale = <factor>     (1 when not given: the model's own units)
//   turn = <degrees>     (about the up axis, counter-clockwise seen from above; 0 when not given)
//   texture = <a BLP>    (for the model's replaceable textures, the slots the game's data tables would fill: an
//                         item's or a creature's skin; without it those batches are left out)
//   roll = <degrees>     (about the forward axis, x; 0 when not given)
//   tilt = <degrees>     (about the left axis, y; 0 when not given)
//   offset = <x> <y> <z> (added after the scale and the turns; 0 0 0 when not given)
//   kind = <how it is held>  (item models only: other, blade, shield or whip; not given: the game's rules for the
//                         number decide)
// The model is scaled, then rolled, tilted and turned in that order, then moved by the offset.
struct M2Ref {
    std::string model;          // a name in the archives, or empty
    std::filesystem::path file; // a file relative to the .m2ref's folder, or empty
    float scale = 1.0f;
    float turn = 0.0f;
    float roll = 0.0f;
    float tilt = 0.0f;
    glm::vec3 offset{0.0f};
    std::string texture; // a name in the archives, or a file beside the models; empty: none
    HeldKind kind = HeldKind::Default;
};
std::optional<M2Ref> parse_m2ref(std::string_view text, std::string* error = nullptr);

// One line of placements.txt: `<model file> <x> <y> <z> [turn [scale]]`, '#' starting a comment. x, y and z are the
// zone's frame: the three numbers /loc prints, in its order (the zone's own placements' frame, game::door_transform).
// turn is in degrees, counter-clockwise seen from above.
struct AddedObject {
    std::string file;
    glm::vec3 position{0.0f};
    float turn = 0.0f;
    float scale = 1.0f;
};
// The lines that parse; each line that does not adds a message ("line 3: ...") to `problems`.
std::vector<AddedObject> parse_placements(std::string_view text, std::vector<std::string>* problems = nullptr);

// The texture pack's m2/assets.txt (docs/m2-models.md "The archive folder"): key = value lines, '#' starting a comment.
//   mpq = <folder>          the archive folder: one holding a Data folder of archives, or the archives themselves;
//                           absolute, or relative to the pack's folder (`pack`)
//   mpq_locale = <locale>   the locale folder to search (enUS ...); not given: enUS when there is one, else the first
//   casc = <folder>         a local CASC install searched after the archives (the folder holding .build.info);
//                           absolute, or relative to the pack's folder. Its files in mpq_locale's language (enUS when
//                           none). mpq may then be left out.
//   casc_product = <name>   which of the install's products (wow, wow_classic ...); not given: the first it lists
//   item_scale = <n>        every M2 item model this many times its size (kM2ItemToEqScale when not given)
//   spell_scale = <n>       every M2 spell look's models this many times their size (kM2SpellToEqScale when not
//                           given)
// Each problem (a line that is not key = value, a key not known, an empty folder) adds a message ("line 3: ...").
// An item model drawn as an M2 is made this many times its size before its block's scale: the archive folder's weapons
// and shields are about half the size EQ's hands need (every one tried by eye; docs/unknowns.md "M2 item sizes"), as
// kM2ToEqScale is for creatures.
inline constexpr float kM2ItemToEqScale = 2.0f;
// A spell look's models (every stage's, before the stage's and each model's own scale): the archive folder's spell
// models are about a tenth of the size EQ's spawns need (seen by eye; docs/unknowns.md "M2 spell sizes").
inline constexpr float kM2SpellToEqScale = 10.0f;

struct PackAssets {
    std::filesystem::path mpq; // empty: none
    std::string mpq_locale;
    CascFolder casc; // folder empty: none
    // In place of kM2ItemToEqScale for the pack's items (docs/m2-models.md "The archive folder"): for M2s of another
    // size. kM2ItemToEqScale when not given.
    float item_scale = kM2ItemToEqScale;
    // In place of kM2SpellToEqScale for the pack's spell looks; kM2SpellToEqScale when not given.
    float spell_scale = kM2SpellToEqScale;
};
PackAssets parse_pack_assets(std::string_view text, const std::filesystem::path& pack,
                             std::vector<std::string>* problems = nullptr);

// The archives of the texture pack in use (its m2/assets.txt), opened the first time they are asked for and kept
// until the pack changes; null when the pack names none or they do not open. What reads the archive folder asks
// here.
std::shared_ptr<const MpqArchiveSet> pack_archives();
// The texture pack's spell_scale (its m2/assets.txt), kM2SpellToEqScale when it gives none.
float pack_spell_scale();

// The model loaders (assets/model_overrides.h ModelLoader) for .m2 and .m2ref files.
std::optional<LoadedModel> load_m2_file(const std::filesystem::path& path, std::string* error);
std::optional<LoadedModel> load_m2ref_file(const std::filesystem::path& path, std::string* error);

// Scales `mesh` by `scale` and turns it `turn_degrees` about the up axis (counter-clockwise seen from above).
void scale_and_turn(Mesh& mesh, float scale, float turn_degrees);
// Places `mesh` as `ref` says: scale, roll, tilt, turn, then the offset.
void place_by_ref(Mesh& mesh, const M2Ref& ref);

// Item models (docs/m2-models.md "Item models", assets/item_model_hooks.h): the texture pack's
// m2/eq_item_model_overrides.txt (assets/m2/override_text.h), a [model <n>] block for each item model number IT<n>:
//   itemdbc = <n>           the look of Item.dbc row n: m2/item_visuals.txt's [itemdbc <n>] block, else the archive
//                           folder's tables (item_dbc_look); the block's own keys below override what it gives
//   m2model = <name>        the M2: a name in the archive folder, else a file in m2/ (its skin beside it). None (nor
//                           from itemdbc): the game's model of the number is kept (below kFirstExtraItemModel; from
//                           there up a block must give one, itself or through itemdbc)
//   m2texture = <a BLP>     drawn in the M2's replaceable texture slots (an item's skin)
//   kind, scale, turn, roll, tilt, offset    as an .m2ref's
//   effect<0-4>_m2model = <name> | none      a glow model on that attachment, or none: that slot left empty
//   effect<0-4>_scale = <factor>             its size
// m2/item_visuals.txt (written by m2items, or by hand) holds [itemdbc <n>] blocks of m2model, m2texture, kind and
// effect keys. The looks and glows (ItemModelSource::glows) are worked out once for the pack. Textures are read as a
// zone's are: the archive folder, else a file of that name in m2/. The files are read again each time the pack is
// set; each model is read once for it.
struct ItemGlowSlot {
    std::string m2model; // "none": the slot is left empty
    std::optional<float> scale;
};
// What an item looks like: what a block's keys give, or (resolved) what is drawn.
struct ItemLook {
    std::string m2model;
    std::string m2texture;
    HeldKind kind = HeldKind::Default;
    std::array<ItemGlowSlot, 5> effects;
    // own_effects: the M2's own moving parts (particles, glowing and animated layers) played on it; not given: yes.
    std::optional<bool> own_effects;
};
struct EqItemModelOverride {
    std::int32_t number = 0;
    std::int32_t itemdbc = 0; // 0: none
    ItemLook look;            // the block's own keys
    float scale = 1.0f;
    float turn = 0.0f;
    float roll = 0.0f;
    float tilt = 0.0f;
    glm::vec3 offset{0.0f};
};
// The [model <n>] blocks of an eq_item_model_overrides.txt. Each problem adds a message ("line 3: ...") to
// `problems`; a block with a value that does not read, or from kFirstExtraItemModel up with neither m2model nor
// itemdbc, is left out, and an unknown key or another kind of block is warned about and skipped.
std::vector<EqItemModelOverride> parse_eq_item_model_overrides(std::string_view text,
                                                               std::vector<std::string>* problems = nullptr);

// An m2/item_visuals.txt [itemdbc <n>] block: the look of Item.dbc row n.
struct ItemDbcBlock {
    std::int32_t itemdbc = 0;
    ItemLook look;
};
std::vector<ItemDbcBlock> parse_item_visuals(std::string_view text, std::vector<std::string>* problems = nullptr);

// `own` over `base`: each of its keys given takes the place of base's (an effect's model and scale apart).
ItemLook merge_looks(ItemLook base, const ItemLook& own);

// An Item.dbc row that is held (a weapon, a shield, an off-hand holdable), as the archive folder's tables give it
// and the client draws it (CCharacterComponent::AddHandItem): Item.dbc's display -> ItemDisplayInfo.dbc's first model
// and texture, in Item\ObjectComponents\Weapon\ (Shield\ for a shield), the model's .mdx as the .m2; its
// itemVisual -> ItemVisuals.dbc's 5 slots -> ItemVisualEffects.dbc's models. `kind`: Hailstone's, from the inventory
// type and subclass (docs/m2-models.md "Item models").
struct ItemDbcEntry {
    std::int32_t itemdbc = 0;
    std::int32_t display = 0;
    std::uint32_t item_class = 0, subclass = 0, inventory_type = 0;
    std::string model_name;      // ItemDisplayInfo's, as stored ("Sword_1H_Long_A_01.mdx")
    std::int32_t item_visual = 0; // ItemDisplayInfo's itemVisual (0: none)
    ItemLook look;
    // The item model's attachment points 0-4, the ones an effect slot can be drawn at (read_attachment_points);
    // nullopt when not read. model_missing: it was looked for and not found.
    std::optional<std::vector<std::uint32_t>> attachment_points;
    bool model_missing = false;
};

// The look an itemdbc row starts from (docs/m2-models.md "Item models"): item_visuals.txt's block (`listed`, null for
// none), unless its model is held nowhere (`held` says no) and the archive folder's tables have the row (`tabled`,
// asked only then): that row's look is used instead, and `fell_back` set. An item_visuals.txt made from 3.3.5
// archives names its models by path, which a CASC install mostly cannot find; the install's own row draws instead.
// nullopt when there is neither.
std::optional<ItemLook> itemdbc_base_look(const ItemLook* listed,
                                          const std::function<std::optional<ItemDbcEntry>()>& tabled,
                                          const std::function<bool(const std::string&)>& held,
                                          bool* fell_back = nullptr);
// The archive folder's tables, read (DBFilesClient\Item, ItemDisplayInfo, ItemVisuals, ItemVisualEffects). When the
// folder has no Item.dbc or ItemDisplayInfo.dbc, a CASC install's DB2 tables, their columns from `definitions`
// (assets/dbc/db2_defs.h; docs/m2-models.md "A CASC install"): an item's look through its default appearance
// (ItemModifiedAppearance, ItemAppearance, ItemDisplayInfo), its model and texture by number through ModelFileData and
// TextureFileData, its glows through ItemVisuals.
class ItemDbcTables {
public:
    // Reads them from `archives`; a table missing or damaged is named in `problems`, and what needs it is not there.
    static ItemDbcTables read(const MpqArchiveSet& archives, std::vector<std::string>* problems = nullptr,
                              const std::filesystem::path& definitions = shipped_db2_definitions());
    // Row `itemdbc`'s look, or nullopt when it is not there, is not held, or its display is missing.
    std::optional<ItemDbcEntry> entry(std::int32_t itemdbc) const;
    // Every row that is held, by id.
    std::vector<ItemDbcEntry> held_entries() const;

private:
    std::optional<ItemDbcEntry> entry_db2(std::int32_t itemdbc) const;
    std::optional<DbcTable> items_, displays_, visuals_, effects_;
    // The DB2 tables, when the DBC pair is not there.
    std::optional<Db2NamedTable> items2_, appearances2_, modified2_, displays2_, visuals2_, model_files2_,
        texture_files2_;
};

// Reads each entry's item model from `archives` and fills its attachment_points (m2items' comment). A model is read
// once however many entries name it.
void read_attachment_points(const MpqArchiveSet& archives, std::vector<ItemDbcEntry>& entries);

// item_visuals.txt's text for `entries` (m2items): the example block, then a block each, its comment the model's
// name, the display and the kind of item.
std::string write_item_visuals(const std::vector<ItemDbcEntry>& entries);

std::optional<ExtraItemModel> m2_item_model(std::uint32_t number);
bool m2_has_item_model(std::uint32_t number);
std::vector<ItemGlow> m2_item_glows(std::uint32_t number);
std::optional<std::vector<std::byte>> m2_item_file(std::string_view name);
HeldKind m2_held_kind(std::uint32_t number);
// ItemModelSource::try_look: `keys` read as a [model n] block's (its number one of the tried range, so itemdbc or
// m2model is needed), kept for as long as the client runs; 0 with the reason when a key does not read or the model
// does not draw.
std::uint32_t m2_try_item_look(std::string_view keys, std::string* why);

// The zone hook (assets/zone_hooks.h): adds placements.txt's objects to `zone`, then gives it the BLP textures its
// drawn objects name and its archives lack. Any problem is logged; the zone loads either way.
void m2_zone_hook(Zone& zone);

// Registers the two loaders, the zone hook and the item model source; once, any number of calls. False when a list
// was full.
bool register_m2_models();

} // namespace hailstone::assets
