# PengVIn (Linux x86-64)

Add `https://github.com/oguska/OStimGTA/tree/pengvin-local` in Mod Browser → Sources. Refresh and install OStimGTA (prebuilt). Use the same source and Update for subsequent releases. This channel tracks the native port, not every Windows release.

The launcher replaces `mods/ostimgta` on update. The first run seeds `mods/.pengvin/data/ostimgta/OStimGTA` from the bundled base; existing packs are never overwritten. Keep OStimGTA.ini beside that persistent OStimGTA directory. To migrate a manual install, close the game, back up the old mod outside mods, copy its INI and OStimGTA folder into the empty persistent directory, then move the manual package out of mods before installing. Do not run install_pengvin.sh over a managed install.

Maintainers: bump pengvin/mod.toml, run `bash package_pengvin.sh` with GCC, Python 3.11+, Pillow and NumPy, commit the generated catalog with the code, and publish the named tarball unchanged at the catalog tag. The base comes from OStimNG revision 7741d7d5e58d939aab128d28ae200de1f2716b4c via install_pengvin.sh. No installed user files are packaging inputs.
