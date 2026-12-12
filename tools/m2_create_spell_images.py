#!/usr/bin/env python3
"""Spell images for a texture pack: a short video of each spell look and a still of it, and index.html to browse them.

Given the pack's m2 folder (the one holding assets.txt), or the pack's own folder:

    python tools/m2_create_spell_images.py <pack>/m2                draw the looks not drawn yet
    python tools/m2_create_spell_images.py <pack>/m2 --redo         delete them and draw them all again
    python tools/m2_create_spell_images.py <pack>/m2 --instances 4  4 copies of the client at once, each a quarter
                                                                    of the list (one CPU core and its own memory a copy)
    python tools/m2_create_spell_images.py <pack>/m2 --fps 15       the videos at 15 frames a second (10)
    python tools/m2_create_spell_images.py <pack>/m2 --all-spells   every look, not only player spells
    python tools/m2_create_spell_images.py <pack>/m2 --skill-categories 7,9
                                                                    the looks of racials and riding too
    python tools/m2_create_spell_images.py <pack>/m2 --stop         end a run on that pack, and every copy it started

It reads the folder's assets.txt for the archive folder (mpq, mpq_locale, casc, casc_product). A listfile of numbers
and names in the folder (community-listfile.csv, from wow-listfile; else any *listfile*.csv there or in the pack's
folder; --listfile names another) names a CASC install's models, named by number, in the pictures' comments and
index.html. Then it runs:

  1. m2spells --images <archives> <m2 folder>
       writes spell_visuals.txt, spell-images/jobs.txt and spell-images/index.html (all written anew each run; the
       pack's own spell_visuals.txt blocks, numbered from 1,000,000,000 up, are kept). The pictures are of the looks
       of spells a player learns (class skills and pet abilities, talents, and the spells they trigger), not those
       only creatures' and items' spells use: --all-spells for every look, --skill-categories for others
  2. hailstone --textures <pack> --model-batch spell-images/jobs.txt
       plays each look on two figures, the Luclin wood elf woman casting it at another: her cast, the missile flying
       across, and its landing and lasting kits on the target, as spell-images/images/<spell_visual>.webm (VP8,
       the client's own encoder) and a still a moment after it lands, <spell_visual>.jpg

index.html shows the stills; a look's video plays while the pointer is over it, and in the zoom (click it).

The EQ game folder comes from hailstone.ini (assets.path), as for the client's other viewers, unless --game-dir is
given. The client is looked for above the pack (<hailstone>/textures/<pack>/m2), then above this script (the build
copies it into the client's tools/ folder), then in this checkout's build folders; m2spells in the client's tools/
folder (where the build puts it), else beside it or in an older build's Release, RelWithDebInfo, MinSizeRel or Debug
folder. --hailstone and --m2spells name them instead.

Ctrl+C (with the console's focus) stops the run and every copy of the client it started; --stop does the same from
another prompt. The looks already saved are kept: run again without --redo to draw the rest.
See docs/m2-models.md "Spell images".
"""

import m2_images

if __name__ == "__main__":
    m2_images.main(m2_images.SPELLS, __doc__)
