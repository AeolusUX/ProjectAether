# HD texture packs: details

See the [README](../README.md#hd-textures) for how to add a pack. This page covers what a pack needs and how to convert it on a PC.

## Updating or removing a pack

When you change the pack, the next launch converts only the pictures that changed, and adds them to the converted file instead of copying it. A picture counts as changed when its size, its modification time or its change time (ctime) differs; a picture whose times changed but whose contents did not is read, found the same and kept. You can stop converting with Select + Start, and it continues the next time. If the power goes off while it converts, the next launch finishes it: the converted file is never left with a wrong table, only with the old one, the new one, or one the launcher knows to finish.

When most of the converted file holds pictures the pack no longer uses (more than 256 MB of them), the converter copies the rest into a new, smaller file, if the card has room for it.

Some cards (FAT and exFAT) keep times only to the second or two. A picture replaced by another of exactly the same size, with its old times put back, is then not noticed. `hdpack --verify` reads every picture and converts the ones whose contents differ.

To go back to the game's own textures, empty the folder and start the game again.

## What a pack needs

The pack has to be for the release on your disc (`UCUS98653` for the US Chains of Olympus, `UCUS98737` for the US Ghost of Sparta, or a European one: see [regions.md](regions.md)), with `hash = quick` in its `textures.ini` and `.png` or `.dds` (DXT5) files. Textures larger than 512 pixels are made smaller. Anything the pack does not cover keeps the game's own texture. `textures.log` in the game's folder lists the pictures that were left out because they are missing, are links, or are not real `.png` or `.dds` files (the first 100, then how many more). A path in `textures.ini` that leads out of the pack folder (an absolute path or `..`) is not used, and neither is a picture reached through a link.

A picture that could not be read (a card error) stops the conversion with its name on the screen, instead of being left out for good; the next launch tries it again. A picture too large for the handheld's memory is left out and named in `textures.log`; with more memory (on a PC, or `AETHER_HDPACK_MEMORY_MB`), it is tried again.

**Memory.** The converter checks each picture's size from its header before reading it, and keeps the pictures it decodes at once within a budget: 224 MB on a 1 GB handheld, 448 MB on a 2 GB one, a quarter of the memory on a PC. It runs fewer pictures at a time when they are large. `AETHER_HDPACK_MEMORY_MB=N` sets another budget.

**Converting on a PC (optional).** [tools/hdpack](../tools/hdpack/hdpack.c) is the same converter. On Linux, or in a Linux container:

```sh
gcc -O3 -pthread hdpack.c -lm -o hdpack
./hdpack PACK_FOLDER my-pack.aether
./hdpack --check PACK_FOLDER my-pack.aether      # 0: up to date, 1: needs converting, 2: the pack cannot be used
./hdpack --verify PACK_FOLDER my-pack.aether     # reads every picture, converts those whose contents changed
```

`PACK_FOLDER` is the folder with `textures.ini`. Copy only `my-pack.aether` into the game's `textures` folder, without the pack: it is much smaller to copy, and the handheld has nothing to convert.

## How the game loads a pack

The game reads the pack's textures on a thread of its own, as it draws them, and shows its own textures until the pack's are read: it never waits for the card while it draws. A texture is taken at once only when its part of the `.aether` file is already in memory. With nothing to read, the thread reads the `.aether` file through, as far as a quarter of the handheld's memory, so the system keeps that part in memory. `AETHER_HD_WARM=0` turns that off (only what is drawn is read), `AETHER_HD_WARM=1` reads all of it.

What it holds is limited: about 32 MB of textures read and not yet handed to the GPU, and about 96 MB on the GPU (it lets go of those not drawn for a while, and, over 128 MB, of the least recently drawn). A pack as it is (`textures.ini` and its pictures) is slower: each `.png` is checked from its header (at most 4096 pixels a side) before it is decoded, and made 512 pixels at most before its smaller levels are made. A picture that fails to read is tried again later, less and less often, and given up after six tries; one that is not a picture it can use is given up at once.

`AETHER_HD` (or the older `BIFROST_HD`) names the pack: a `.aether` file, or a folder. In a folder with more than one `.aether` file, the first by name is used, and `play.log` says so. In a folder with neither a `.aether` file nor `textures.ini`, the game looks in its subfolder named after the release (`UCUS98653`, `UCUS98737`, or a European one).
