# SDL3 for framebuffer handhelds

`libSDL3.so.0` for handhelds with a framebuffer and no KMS/DRM display, such as KNULLI on the Allwinner
H700 (Mali-G31) and A133 (PowerVR GE8300). It is SDL 3.4.16, the release of the package's main SDL, with
`sdl3-mali-fbdev.patch`: a `mali` video driver modelled on SDL3's Vivante driver and on the mali-fbdev
driver that KNULLI patches into its SDL2. It opens one fullscreen window the size of `/dev/fb0` and hands
EGL the Mali blob's `fbdev_window`, or NULL for PowerVR. There is no rotation.

The patch also numbers a gamepad's buttons in the order of their key codes, as the SDL2 of KNULLI and muOS does.
Their controller mappings count on that order; with SDL's own, every button is shifted by a few.

```sh
docker run --rm --platform linux/arm64 -v <repo>:/work/repo -v <inputs>:/work/in debian:trixie-slim \
    bash /work/repo/docker/sdl3-fbdev/build.sh
```

It needs `<inputs>/glibc-2.28` from `docker/glibc-2.28/get.sh` and writes `<inputs>/sdl3-fbdev/libSDL3.so.0`,
which `port/package.sh` copies to `lib/fbdev`. It checks the SDL tarball against its SHA-256.
Put `SDL3-3.4.16.tar.gz` in `<inputs>` to build without downloading it.

SDL is under the zlib license; this build is an altered version, marked as such in the patch.
