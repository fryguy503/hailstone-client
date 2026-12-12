# WoWDBDefs table definitions

The column layouts of the DB2 tables Hailstone reads from a CASC install (docs/m2-models.md "A CASC install",
docs/formats/dbc.md "DB2 tables (WDC5)"): one `.dbd` file per table, and `manifest.json`, which gives each table's
DB2 file by number.

- Source: WoWDBDefs, github.com/wowdev/WoWDBDefs, commit 7f300e661e8e9d7317a5558e9b1e0007359dcff9 (2026-12-05):
  `definitions/<table>.dbd` and `manifest.json`.
- Licence: Creative Commons Attribution-ShareAlike 4.0 International, by the WoWDBDefs contributors
  (`LICENSE.md`, the repository's own, unchanged; its "Data" part covers these files).
- Unchanged: each file is as the repository has it. Only the tables Hailstone reads are here.
- Separately licensed data, not part of Hailstone's GPL-2.0-only code: the client reads them at run time and
  compiles none of them in (THIRD_PARTY.md).

To read a newer game build whose tables' layouts are not here, replace these files with the same ones from a newer
WoWDBDefs commit (the tools take `--dbdef <folder>` to try a full `definitions` folder first). The tables read:
AnimationData, CreatureDisplayInfo, CreatureDisplayInfoGeosetData, CreatureModelData, CreatureSoundData, Item, ItemModifiedAppearance,
ItemAppearance, ItemDisplayInfo, ItemVisuals, ModelFileData, TextureFileData, SpellName, SpellXSpellVisual,
SpellVisual, SpellVisualEvent, SpellVisualKit, SpellVisualKitEffect, SpellVisualKitModelAttach,
SpellVisualEffectName, SpellVisualMissile, SoundKit, SoundKitEntry, and for m2spells' player spells SkillLine,
SkillLineAbility, SpellEffect and TraitDefinition (SpellVisualKit, SpellVisualKitEffect and SoundKit not read yet;
kept for the spell looks still to come).
