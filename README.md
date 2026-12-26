# Ultimate Deadly Encounters - patches

Ultimate Deadly Encounters and Spawns (UDE) by tonycubed2: https://www.nexusmods.com/skyrimspecialedition/mods/3093

The main mod is about 1.4 GB, so it is uploaded to Nexus by hand. This repository holds the small patches released between main versions: the changed scripts (`scripts/*.pex`) with their source (`Source/Scripts/*.psc`), and the plugin when it changes.

`release/UDE-Patch.zip` is uploaded to Nexus automatically (as the "UDE Patch" file) whenever it changes on `main`. The version comes from `VERSION`, the changelog from `CHANGELOG.txt`.

## Installing a patch

1. Install the UDE main file.
2. Install the patch over it. In Mod Organizer 2: install it as its own mod and place it below UDE in the left pane, or choose Merge when MO2 asks.

## Source of UDE's SKSE plugin

`Source/SKSE/UDEEventLog` holds the source of `UDEEventLog.dll` (event log and enemy assassins), GPL-3.0-or-later.
