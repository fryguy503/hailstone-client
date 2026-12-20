-- Slice N7c: relabel the Buffs kit category, not applied. Run on Hailstorm's content database while the server is up,
-- before kit_categories_live.quest. kit_categories_restore.sql undoes it.
UPDATE hs_fellowship_kit_categories SET label = 'Type: Campfire Buffs' WHERE id = 7;
