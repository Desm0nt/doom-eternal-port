# Vulkan driver

No driver binaries are stored in this repository.

**The bundled driver.** The release APK carries one Vulkan driver package, `assets/drivers/turnip27-occ3/`: Mesa **Turnip**
(the open-source Vulkan driver for Adreno, MIT) built from Mesa main `1c3a936490f9` — the commit of
[Banners-Turnip v27.0.0-20261029](https://github.com/The412Banner/Banners-Turnip/releases/tag/v27.0.0-20261029) (The412Banner),
with the same build recipe — plus one patch of this port, [`turnip27-occ3/0001-tu-DM-per-draw-savings.patch`](turnip27-occ3/0001-tu-DM-per-draw-savings.patch)
(Adreno 7xx: descriptor set re-emissions with unchanged bases dropped, occlusion query ends without a wait each, one depth cache
invalidate per render pass, the LRZ state not re-emitted when unchanged; DOOM Eternal issues 9 000-13 000 draws per frame, so
per-draw costs matter). The package is in the adrenotools layout
([`meta.json`](turnip27-occ3/meta.json) + `libvulkan_freedreno.so`, the library exports only `HMI`); Mesa's licence:
[`turnip27-occ3/LICENSE-mesa.rst`](turnip27-occ3/LICENSE-mesa.rst).

On Adreno the app uses it by default; on other GPUs it is never copied to the phone and the phone's own driver is used.

**Building the APK yourself.** `build.bat` packages whatever is in `work/driver-assets/drivers/`. The easy way to fill it is to
copy the package out of a released APK:

```text
build.bat -DriverApk DOOM-Eternal-Mobile-v0.1.0-arm64.apk
```

(`libvulkan_freedreno.so` of v0.1.0: 13 535 192 bytes, SHA-256 `58425b6e47eae30c862a7d797752f48a2004c23e72ad9804265e9477ce0ec154`.)
Or build it: Mesa `1c3a936490f9` + the three "NDK r29" sed fixes of the Banners-Turnip build script + the patch above, Android NDK
r29 (29.0.14206865), `aarch64-linux-android34-clang`, and

```text
meson setup -Dbuildtype=release -Dstrip=true -Dplatforms=android -Dvideo-codecs= -Dplatform-sdk-version=36 -Dandroid-stub=true
  -Dgallium-drivers= -Dvulkan-drivers=freedreno -Dvulkan-beta=true -Dfreedreno-kmds=kgsl -Degl=disabled -Dandroid-libbacktrace=disabled
```

then put `libvulkan_freedreno.so` with `meta.json` and `LICENSE-mesa.rst` into `work/driver-assets/drivers/turnip27-occ3/`.
Without a package the APK is built anyway and Adreno phones use the system driver.

**Other drivers.** The gear dialog's *Manage drivers…* installs adrenotools driver packages (zip) picked with the system file
picker and lists packages for this GPU from the GitHub releases named in the DOOM Mobile repository's `drivers/sources.json`.
A package can also be copied by hand into `Download/DOOM Eternal Mobile/drivers/` on the phone (the zip or the unpacked folder);
restart the game, pick it under *Vulkan driver* and restart again. If a chosen driver keeps failing, the app returns to the system
driver and says so. DOOM Eternal Mobile has been tested only with the bundled driver.
