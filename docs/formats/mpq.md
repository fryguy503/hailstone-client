# MPQ archives

MPQ is an archive format: a header, a hash table that finds a file by its name, a block table that says where each
file is stored and how, and the files. Hailstone reads MPQ archives for the M2 models extension
([m2-models.md](../m2-models.md)). It reads only, from a folder the player chooses, and never writes one.

Sources: "The MoPaQ Archive Format" (Justin Olbrantz and Jean-Francois Roy) and StormLib's documentation and headers
(Ladislav Zezula, MIT), as format knowledge only ([THIRD_PARTY.md](../../THIRD_PARTY.md)). The code is
[src/assets/mpq/](../../src/assets/mpq/mpq.h).

## Layout

All numbers are little-endian.

- **Header.** It is found at a 512-byte boundary: at 0 in an archive of its own, further on when the archive follows
  other data. Hailstone looks through the first 128 MiB. `MPQ\x1A` starts the header. `MPQ\x1B` starts a user-data
  block, whose third field is the header's offset from it.

  | Offset | Size | Field |
  |---|---|---|
  | 0 | 4 | magic |
  | 4 | 4 | header size |
  | 8 | 4 | archive size (not used: the file's own size is) |
  | 12 | 2 | format version: 0 to 3 for header versions 1 to 4 |
  | 14 | 2 | sector size shift: a sector is 512 << shift bytes |
  | 16 | 4 | hash table position, from the header |
  | 20 | 4 | block table position |
  | 24 | 4 | hash table entries (a power of two) |
  | 28 | 4 | block table entries |
  | 32 | 8 | version 2 on: hi-block table position |
  | 40 | 2, 2 | version 2 on: high 16 bits of the hash and block table positions |
  | 44 | 24 | version 3 on: 64-bit archive size, BET and HET table positions |
  | 68 | 40 | version 4: the tables' stored sizes (a size below entries x 16 means the table is compressed), then sizes and MD5s Hailstone does not read |

- **Hash table.** 16 bytes an entry: name hash A, name hash B, locale (u16), platform (u16), block index. A name's
  search starts at slot `hash(name, 0) & (entries - 1)` and goes on to the next slot. It stops at a slot whose block
  index is 0xFFFFFFFF (never used). It goes past 0xFFFFFFFE (deleted). It takes a slot whose hashes A and B match.
  Of several matching entries (one per locale), Hailstone takes the neutral one (locale 0), else the first.
- **Block table.** 16 bytes an entry: offset from the header, stored size, file size, flags. Version 2 on, the
  hi-block table adds 16 bits to each offset.
- **Encryption.** Both tables are encrypted, with the keys `hash("(hash table)", 3)` (0xC3AF3770) and
  `hash("(block table)", 3)` (0xEC83B3A3). A version 4 table that is also compressed is decrypted first, then
  decompressed.

## Hash and cipher

A table of 1280 32-bit words is built from the seed 0x00100001: for each `i` below 256, five values at `i`,
`i + 256`, ... `i + 1024`, each made of two steps of `seed = (seed * 125 + 3) % 0x2AAAAB`. The first step gives the
high 16 bits and the second the low 16 bits.

- **The hash** of a name with type `t` (0 the slot, 1 and 2 the checks, 3 a key) starts from `s1 = 0x7FED7FED` and
  `s2 = 0xEEEEEEEE`. For each character `c`, with ASCII letters upper-cased and `/` read as `\`:
  `s1 = table[t * 256 + c] ^ (s1 + s2)`, then `s2 = c + s1 + s2 + (s2 << 5) + 3`. The result is `s1`.
- **The cipher** works on whole 32-bit words; a buffer's last 1 to 3 bytes are stored as they are. With key `k` and
  `s = 0xEEEEEEEE`, for each word: `s += table[1024 + (k & 0xFF)]`, then `plain = stored ^ (k + s)`, then
  `k = ((~k << 21) + 0x11111111) | (k >> 11)`, then `s = plain + s + (s << 5) + 3`.

## Files

| Flag | Meaning | Hailstone |
|---|---|---|
| 0x00000100 | PKWARE implode | refused |
| 0x00000200 | compressed, each unit's first byte naming how | read |
| 0x00010000 | encrypted | read |
| 0x00020000 | adjusted key | read |
| 0x00100000 | incremental patch file | refused |
| 0x01000000 | single unit: stored whole, not in sectors | read |
| 0x02000000 | delete marker: hides a lower archive's file | read |
| 0x04000000 | sector checksums follow the sectors | read, not checked |
| 0x80000000 | exists | read |

- **Sectors.** Unless it is a single unit, a file is stored in sectors of the archive's sector size, the last one
  shorter. A compressed file starts with a table of sector offsets, from the file's start: one per sector, then
  the end, then one more with checksums. A sector stored no smaller than its unpacked size is stored as it is. A
  smaller one is compressed: its first byte is the compression mask, 0x02 for zlib and 0x10 for bzip2. Hailstone
  refuses the other masks, by name: 0x01 Huffman, 0x08 PKWARE implode, 0x12 LZMA, 0x20 sparse, 0x40 and 0x80 ADPCM,
  and any combination.
- **Keys.** An encrypted file's key is `hash(name without folders, 3)`. With the adjusted-key flag it is then
  `(key + block offset) ^ file size`, the offset being the low 32 bits from the header. Sector `i` takes `key + i`;
  the sector offset table takes `key - 1`.
- **The listfile.** A file named `(listfile)`, when the archive has one, lists its names, one a line. An archive
  need not have one, as the hash table stores no names.

## Sector size

A compressed file's sector table begins with its own size in bytes, (sectors + 1, or + 2 with checksums) x 4, so it
says how many sectors the file was written in. In every archive the reference client reads its data from, that
matches the header's sector size. Its `enUS/backup-enUS.MPQ`, a downloader's backup, does not: the header says 16 KiB
and its files' tables were written for 4 KiB. When the header's size does not fit a table, Hailstone takes the one
power of two from 512 bytes up that does; when none does, the header's. Not the original's rule: what that client
does with such a file is not known (docs/unknowns.md).

The archives of a later client's Data folder (Mists of Pandaria's `model.MPQ`, 16 KiB sectors) write every compressed
file's table one word longer than it needs, the end offset again, without the checksum flag. With the header's
sector size that fits as sectors + 2; for a file of two sectors it is also the size of three half-size sectors' table,
which the rule above would take. So a table that fits the header's sectors with one word more, that word repeating
the end, keeps the header's size first. A table written for smaller sectors cannot end so: its repeated word would
close an empty sector.

## Limits on damaged archives

Hailstone checks a value before it allocates for it. It refuses tables of more than 2^22 entries, sector shifts above
15, files above 1 GiB, and a hash table that is not a power of two. A compressed unit is unpacked into a buffer of
the size it declares, so that size is checked against its stored bytes first: a zlib unit may declare at most 1040
times them (zlib cannot pack more than 1032:1), a bzip2 one 4096 times. A sectored file in all, and a version 4
header's compressed table, may declare at most 4096 times their stored bytes. Both tables are checked against the
archive's size before either is read. Anything that would read past the archive's end throws an `MpqError` that
names the archive and the file.

## Archive order

`MpqArchiveSet` ([src/assets/mpq/mpq_archive_set.h](../../src/assets/mpq/mpq_archive_set.h)) searches a folder of
archives in one order, so that a name gives one file. The order follows the reference client's (OpenArchives
@0x405dd0, PatchFiles::PatchFiles @0x405ab0). The folder is the chosen folder's `Data` child when it has one, else
the folder itself. The locale is a four-letter child folder holding `locale-<locale>.MPQ`: `enUS` when there is one,
else the first by name, unless the setting names one.

1. **Patches.** `patch-*.MPQ` and `<locale>/patch-<locale>-*.MPQ`, in reverse case-insensitive order of their path
   from the folder. So `patch-3` comes before `patch-2`, and the folder's before the locale's. Then `patch.MPQ`, then
   `<locale>/patch-<locale>.MPQ`.
2. **Base archives.** The names in the client's table, in its order: `kBaseArchives` in
   [src/assets/mpq/mpq_archive_set.cpp](../../src/assets/mpq/mpq_archive_set.cpp). The locale's own archives are
   among them.
3. **Others.** Any other `.MPQ` in the folder or the locale's, by path. This is not the client's rule: it opens no
   other names. It means an archive of one's own models works under any name. To be searched before the base archives,
   name it `patch-<something>.MPQ`.

A delete marker hides its file from every archive searched after it.
