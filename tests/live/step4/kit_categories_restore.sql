-- Slice N7c: undoes kit_categories_relabel.sql. Run on Hailstorm's content database, then
-- kit_categories_restore.quest.
UPDATE hs_fellowship_kit_categories SET label = 'Type: Buffs' WHERE id = 7;
