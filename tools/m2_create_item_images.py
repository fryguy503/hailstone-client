#!/usr/bin/env python3
"""Item images for a texture pack: a picture of each held item's model and texture, and index.html to browse them.

Given the pack's m2 folder (the one holding assets.txt), or the pack's own folder:

    python tools/m2_create_item_images.py <pack>/m2                draw the pictures not drawn yet
    python tools/m2_create_item_images.py <pack>/m2 --redo         delete the pictures and draw them all again
    python tools/m2_create_item_images.py <pack>/m2 --instances 4  4 copies of the client at once, each a quarter
                                                                   of the list (one CPU core and its own memory a copy)
    python tools/m2_create_item_images.py <pack>/m2 --stop         end a run on that pack, and every copy it started

It reads the folder's assets.txt for the archive folder (mpq, mpq_locale, casc, casc_product). A listfile of numbers
and names in the folder (community-listfile.csv, from wow-listfile; else any *listfile*.csv there or in the pack's
folder; --listfile names another) names a CASC install's models, textures and glows, named by number, in the
pictures' comments and index.html. Then it runs:

  1. m2items --images <archives> <m2 folder>
       writes item_visuals.txt, item-images/jobs.txt and item-images/index.html (all written anew each run; the
       pack's own item_visuals.txt blocks, numbered from 1,000,000,000 up, are kept)
  2. hailstone --textures <pack> --model-batch item-images/jobs.txt
       draws each look into item-images/images/<itemdbc>.jpg, as the pack draws that item (its glows are not drawn)

The EQ game folder comes from hailstone.ini (assets.path), as for the client's other viewers, unless --game-dir is
given. The client is looked for above the pack (<hailstone>/textures/<pack>/m2), then above this script (the build
copies it into the client's tools/ folder), then in this checkout's build folders; m2items in the client's tools/ folder (where the build puts it), else beside it or in an older build's
Release, RelWithDebInfo, MinSizeRel or Debug folder. --hailstone and --m2items name them instead.

Ctrl+C (with the console's focus) stops the run and every copy of the client it started; --stop does the same from
another prompt. The pictures already saved are kept: run again without --redo to draw the rest.
See docs/m2-models.md "Item images".
"""

import m2_images

if __name__ == "__main__":
    m2_images.main(m2_images.ITEMS, __doc__)
