# HD texture packs: details

See the [README](../README.md#hd-textures) for how to add a pack. This page covers what a pack needs and how to convert it on a PC.

## Updating or removing a pack

When you change the pack, the next launch converts only the pictures that changed. You can stop converting with Select + Start, and it continues the next time.

To go back to the game's own textures, empty the folder and start the game again.

## What a pack needs

The pack has to be for the US version (`UCUS98653` for Chains of Olympus, `UCUS98737` for Ghost of Sparta), with `hash = quick` in its `textures.ini` and `.png` or `.dds` (DXT5) files. Textures larger than 512 pixels are made smaller. Anything the pack does not cover keeps the game's own texture. `textures.log` in the game's folder lists the pictures that were left out because they are missing or are not real `.png` or `.dds` files.

**Converting on a PC (optional).** [tools/hdpack](../tools/hdpack/hdpack.c) is the same converter. On Linux, or in a Linux container:

```sh
gcc -O3 -pthread hdpack.c -lm -o hdpack
./hdpack PACK_FOLDER my-pack.aether
```

`PACK_FOLDER` is the folder with `textures.ini`. Copy only `my-pack.aether` into the game's `textures` folder, without the pack: it is much smaller to copy, and the handheld has nothing to convert.
