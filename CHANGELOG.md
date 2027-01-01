# Changelog

## UNRELEASED

- [Common] Fixed an extra leading backslash in texture paths when using `rename` with `match1` through `match8` in PBR JSON files.
- [PGLite] PGLite now requires SKSE Menu Framework 3.4 or later for its settings, editor and loading progress. If the framework is unavailable, PGLite disables itself and shows a warning. Open **PGLite** in the Mod Control Panel, where each former tab of the PGLite menu is a page of its own.
- [PGLite] Removed the first-run welcome message. Opening the settings page no longer creates or updates `settings.json`.
- [PGLite] Fixed the language selector showing the code `zh_cn` instead of `简体中文` while another language is selected.
- [PGLite] Apply now pauses the game and interface while rebuilding the patch plan. Mesh reload progress updates once the game resumes.
- [PGLite] Removed the standalone menu and editor hotkeys (`iMenuKey` and `iEditorKey`) and the four menu control DLL exports. Run `pgedit` with nothing selected to reopen the last object you opened in the editor this session.
- [Common] The "smooth_angle" PBR json field no longer opens seams between two shapes it applies to that shade as one surface in the original mesh, seen as hard edges in snow and lighting on thatched roofs
- [Common] Fixed Add Hair Flow Map not setting the flow map on meshes with fewer than 8 texture slots when no shader patcher is enabled
- [Common] Add Hair Flow Map now reads a hair sidecar next to the normal map (`<normal>.json`, see `schema/hair.schema.json`): `normal_flow` adds the Community Shaders `CSHairNormalFlow` marker for normal maps that hold the flow map, and `flow_map` names the flow map in place of the `_flow` match
- [Common] A mesh file that declares more data than it holds is now rejected as corrupt when it is read
- [PGPatcher] Added `pgtools run`, which runs PGPatcher over the load order with its saved settings and without its user interface

## [2.6.0] - 2026-12-10

- [PGLite] Meshes are now only patched when they are read instead of when they are opened
- [Common] Fixed some textures being skipped due to PG not reading them as the engine would (some paths the engine accepted before but PG rejected)
- [Common] Disable Pre-Patched Materials patcher now also removes parallax from meshes of statics with a single pass material
- [Common] Updated RU and ZH_CN localization

## [2.5.0] - 2026-11-30

- [PGLite] Clicking apply will now hot-reload meshes in the scene (requires Mesh Reload Framework)
- [PGLite] Added the `pgedit` console command, an in-game editor for the PBR, complex material and parallax (Requires Mesh Reload Framework)
- [PGLite] The `pgblock` and `pgallow` console commands are commands of their own now instead of taking over two unused commands of the game
- [PGLite] Cache files are written in place now instead of being deleted and created again (prevents files landing if overwrite every time)
- [PGLite] Moved the classification cache into the `cache` folder
- [PGPatcher] Clarified generate dyndolod files tooltip
- [Common] Removed the "cubemap" and "lock_cubemap" PBR json fields, which went with environment mapping: the PBR shader has no cubemap
- [Common] TruePBR patcher only removes environment map scale, glossiness and specular strength animations from the shapes it patches now
- [Common] Disabled mods keep their place in the conflict manager instead of moving to the bottom, and every mod can be reordered whether it is enabled or not
- [Common] Added an "Only Show Enabled Mods" option to the conflict manager; mods moved while it is on go right above or below the mod they are dropped on

## [2.4.1] - 2026-11-19

- [Common] Fixed a crash when TruePBR patches a shape whose environment map scale is animated
- [Common] TruePBR patcher now removes every shader animation from the shapes it patches
- [Common] Updated RU and ZH_CN translations
- [PGPatcher] Renamed the "Generate DynDOLOD Files" processing option to "Only Generate DynDOLOD Files (For PGLite Users)"
- [PGLite] Fixed a Dear ImGui error box showing when hovering the checkbox of the first mod in the Conflict Manager

## [2.4.0] - 2026-11-08

- [PGPatcher] Fixed the conflict manager not noticing unsaved changes to the mod list (order, enabled, Ignore Meshes)
- [PGPatcher] BodySlide ShapeData meshes are only patched with the new "Patch BodySlide ShapeData" processing option
- [PGPatcher] Renamed the PGLite Mode processing option to "Generate DynDOLOD Files" and locked it behind PBR being enabled
- [PGPatcher] Fixed "Recalculate Bounds" patcher making some meshes turn invisible
- [PGLite] Added the `pgblock` and `pgallow` console commands to block selected meshes quicker
- [PGLite] Ignore Meshes now also leaves the facegen heads of the mod unpatched, as PGPatcher does
- [PGLite] Added `PGLite_Open`, `PGLite_Close`, `PGLite_IsMenuOpen` and `PGLite_SetHotkeyEnabled` DLL exports
- [PGLite] Fixed certain patchers breaking after enabling PGLite with Apply in a session that started with it disabled
- [Common] Fixed a possible crash when a PBR JSON entry with `"delete": true` removed a shape that a later entry of the same JSON also matched
- [Common] Fixed `PG_IGNORE` only keeping the shader patchers away, those shapes will never be touched by any patcher now
- [Common] Fixed a crash when a PBR JSON entry has a `texture`, `match_*`, `path_contains`, `nif_filter` or `rename` value that is the wrong type

## [2.3.1] - 2026-10-19

- [Common] Updated RU localization
- [Common] Updated ZH_CN localization
- [PGPatcher] Fixed a rare race that could let PGPatcher check, cache or zip the output before the last patched mesh was written
- [Common] Fixed a rare hang when a background task queue was stopped right after its last task, such as at the end of mesh patching or texture classification
- [Common] Added parallax metadata JSONs
- [Common] Added the `disabled` key to complex material JSONs and to the parallax JSONs: `"disabled": true` makes PG ignore the texture when matching
- [PGLite] Fixed a crash while loading a mesh with patched alternate textures when another plugin hooks the engine's form map lock
- [Common] Fixed build CI (this is the reason 2.3.1 is disregarding conventional commits versioning, the feats were supposed to be part of 2.3.0)

## [2.3.0] - 2026-10-18

- [PGLite] Multiple mods can now be selected when moving mods in the conflict manager tab
- [PGLite] Fixed autoscrolling while dragging sometimes not working
- [PGLite] Fixed GUI draw behavior, CS HDR should no longer discolor it
- [PGLite] Fixed cursor sensitivity
- [Common] A texture header that could not be read is remembered for five seconds and read again afterwards, instead of being read for every mesh that needs it
- [PGPatcher] Added an optional "Recalculate Bounds" global patcher: recalculates the bounds of every mesh PG outputs and the OBND of TREE and GRAS records, which TexGen reads to pick the trees and grass that get LOD billboards (also available in `pgtools` as `recalculatebounds`)
- [PGLite] A generated texture whose generation failed is made again at a later mesh load that needs it, up to three tries, instead of staying missing for the session
- [PGLite] A mesh whose patch could not read one of its inputs is patched again at a later load, up to 3 times that session

## [2.2.1] - 2026-10-15

- [PGLite] Startup tasks are run concurrently with engine tasks now, improving loading times
- [PGLite] Under Mod Organizer 2 the file map is built from the instance folder rather than the data folder, improving loading times
- [PGPatcher] Under Mod Organizer 2 the file map and the mod attribution are built from the instance's mod folders concurrently, improving populating map runtime
- [Common] Mod manager is auto-selected and MO2 instance folder defined by default when no existing configuration exists

## [2.2.0] - 2026-10-14

- [PGLite] Added PGLite, an SKSE runtime implementation of PGPatcher
- [PGPatcher] Added the PGLite Mode processing option: only what TexGen, DynDOLOD and BodySlide read is patched
- [PGPatcher] BodySlide ShapeData meshes will now be patched
- [Common] Added the `PG_STOCK` extra data block for preserving initial mesh state
- [PGPatcher] Added `pgtools gendiffblocks` for mod authors, which creates the `PG_STOCK` blocks from an original and a patched mesh or folder
- [Common] Added the `alphaprop_flags`, `alphaprop_thresh`, `alphaprop_create` and `alphaprop_delete` PBR json fields
- [Common] Extended dedup behavior of texture sets in meshes to NiAlphaProperties and shader properties
- [Common] Changed `nif_filter` in PBR JSONs to only apply to regular meshes; facegen and BodySlide ShapeData meshes are not filtered
- [PGPatcher] Fixed alternate textures of a plugin record not being patched when the mesh itself needed no changes
- [Common] Texture rules now match regardless of case and slash direction; a rule typed with forward slashes or capitals never applied before
- [Common] Fixed the Restore Default Shaders post-patcher being named HairFlowMap in logs
- [PGPatcher] Fixed the `pgtools` Convert to HDR patcher running the Parallax to Complex Material shader instead of its own
- [PGPatcher] Fixed a plugin error from one run being reported again by every later plugin operation in the same session
- [PGPatcher] Fixed plugin names with non-ASCII characters being read incorrectly from plugins
- [Common] Fixed truncated NIF files being patched as if they were complete
- [Common] Fixed folders inside the data directory being listed as files
- [Common] Fixed the thread count on systems with two or fewer logical processors
- [Common] Fixed a complex material JSON whose `specular_color` has an entry that is not a number killing the run, ignoring instead

## [2.1.2] - 2026-10-05

- Improved performance of the preparation steps that run before patching
- Fixed Light Placer JSON patching when model paths are uppercase
- Fixed Light Placer JSON acceptance criteria to match Light Placer itself
- Fixed the mesh progress bar filling up twice under the same status when updating a previous output

## [2.1.1] - 2026-09-17

- Fixed PBR shader not removing Facegen_RGB_Tint flag if exists
- Fixed alternate textures on skin tint shapes being patched (they are ignored in vanilla)
- Updated French localization (cl3mus)

## [2.1.0] - 2026-09-15

- Added DPI awareness for all GUI components
- All windows now show the PGPatcher icon in their title bar
- Removed restriction that prevents grass meshes from being patched for PBR (CS will now support PBR grass)
- Removed restriction that prevents rgb tint flag shapes from being patched for PBR
- Changed layout of config buttons in the launcher window
- Fixed restore defaults/load config logic mismatching with enable state of save config button
- Fixed some strings not in the localization files
- Fixed some cases of exceptions causing hangs in multithreaded context
- Updated Russian localization with new strings (enbl1tenment)
- Added Chinese simplified localization (LoyiNuts)
- Added French localization (cl3mus)

## [2.0.0] - 2026-09-10

- Added "Update Output" button to the launcher which will be available if your output location has a previous output with a cache in it
- Added --autostart-update CLI argument, which updates the previous output like the "Update Output" button (--autostart keeps regenerating from scratch)
- The conflict manager's "Save Changes and Update Output" now only re-patches meshes affected by the changed mod order or mod state
- Improved plugin patching performance by copying records only when a mesh actually changes them (lazy loading)
- Added support for relative game paths in modorganizer.ini
- Added support for relative paths for MO2 instance location, game path, and output path
- PBR json fields will now be validated by data type. Fields with wrong type will be silently ignored.
- Added Turkish localization (khanblood007)
- Added Russian localization (enbl1tenment)
- Fixed warnings and errors of the previous patching step not being shown again after re-running from the conflict manager
- Fixed some labels being cut off in dialogs for certain translations
- Fixed pgtools dynamic cubemap file copy exception
- Fixed pgtools --no-multithreading CLI argument not behaving correctly
- BREAKING CHANGE Removed the "pbr" PBR json field
- BREAKING CHANGE Removed the "env_mapping", "env_map_scale", and "env_map_scale_mult" PBR json fields

## [1.3.0] - 2026-08-31

- GUI now follows the system light/dark theme by default, theme can be set from the new settings dialog
- Mistmatch warnings no longer appear, instead the conflict viewer has an option to show potential conflicts
- Added GUI localization system with JSON translation files in the "translations" folder, selectable via the new settings (gear) button in the launcher
- Added "Highlight New Mods" checkbox to the conflict manager
- Added --no-esm CLI argument to disable the ESM flag on PGPatcher.esp
- Removed the ESMify Plugin option from the launcher, replaced by the --esm-all CLI argument
- Removed --force-light and --force-dark (replaced by GUI setting)
- Changed wording for some GUI strings
- Fixed broken wiki link in conflict manager
- Fixed message box popups and the completion dialog collapse arrows not rendering in dark mode
- Fixed weight mismatch error showing when weighted mesh was used in both weighted and non-weighted contexts
- Fixed conflict manager always reporting unsaved changes after a run even when nothing was changed

## [1.2.0] - 2026-07-21

- Added Conflict viewer dialog to see any matching conflicts
- Conflict manager will no longer appear during patching, it is accessible from the completion dialog
- Conflict manager can now re-run the patching step for quick changes
- Added "Open Mod Folder" option to the conflict manager
- Meshes with no plugin uses and not flagged for patching will not be loaded during patching step
- Fixed sometimes ambiguous matching priority when multiple matches of different shader types come from the same mod
- Added confirmation dialog for unsaved changes in the conflict viewer
- Removed --highmem CLI argument
- Removed purple highlight for new mods from conflict manager
- Added --exclude-facegens CLI argument to skip patching facegen meshes
- Fixed PBR shader not removing Facegen_Detail_Map flag if exists

## [1.1.4] - 2026-06-24

- Fixed shape deleting during patching messing up 3d indices in plugins
- Fixed deleting shape when trigger is in plugins rather than meshes
- Fixed randomness around order of patching shapes

## [1.1.3] - 2026-06-16

- Changed build pipeline to package .NET runtime and VCRedist alongside PGPatcher, meaning these are no longer required on the system
- Fixed unhandled exception when file is not found in BSA due to corrupt BSA
- Fixed unhandled exception modlist.txt not found due to wide chars

## [1.1.2] - 2026-05-28

- Fixed unicode character exception during non-plugin mesh logging

## [1.1.1] - 2026-05-28

- Fixed unicode character exception during facegen checking

## [1.1.0] - 2026-05-28

- Added matchX attributes for PBR config
- Added search bar to mod window
- Confirmation dialog can now be resized freely when a message list is expanded
- Added `--disable-dyncubemap` CLI argument to tell PGPatcher to never apply dynamic cubemap for Complex Material
- Added `--ignore-mo2vfscheck` CLI argument to ignore enforcing running under USVFS DLL (For Linux users)
- Added `--consider-allmeshes` CLI argument to force PGPatcher to consider patching meshes even if they do not show up in plugins
- Removed "Fix Effect Lighting (CS Only)" patcher as this has been superceded by Community Shaders volumetric shadows
- Facegen meshes are now included in the patching pipeline
- Fixed uncaught exception for corrupt BSA files
- Fixed invalid shader permutation with anisotropic lighting and parallax together
- Fixed "ignore" in the confirmation dialog scrolling the list back to the top
- Fixed game directory textbox becoming enabled again when mod manager is selected

## [1.0.0] - 2026-02-23

- Added help buttons on every dialog
- Added --shortcut CLI option for pgtools.exe to keep it open when done running until ENTER is pressed
- Refined warning and error messages to be more clear and reflect the [docs](https://github.com/hakasapl/PGPatcher/wiki/Error-Message-Guide)
- Fixed flow map textures being detected as backlight textures with prepatched meshes

## [0.9.14] - 2026-02-21

- Lots of refactors and cleanup with no functional changes
- Added additional progress dialog status messages during initialization
- Fixed 1st person model ARMA patching when 1st person model and real model are the same
- Fixed potential race condition where old plugin may not be read for caching purposes

## [0.9.13] - 2026-02-16

- Added "--force-always-cm" CLI argument to force upgrade to CM in every case for upgrade patcher instead of only when required
- Changed record header flag for ignored records from 22 to 24 (this is a breaking change if you've been using this)
- Optimized order of model use operations to minimize amount of duplicate meshes where possible
- Fixed race condition where mod manager initialization may not be complete before reading NIFs, leading to a CTD
- Fixed potential race condition for PBR `path_contains` caching
- Fixed undefined case for aspect ratio check of textures when height is 0 (corrupt texture)
- Fixed destructible meshes not getting patched for their destruction stages
- Fixed some undefined cases in string callers

## [0.9.12] - 2026-02-12

- Added dummy ini file to package archive for mod manager purposes
- Fixed rare case where base mesh information is lost due to combination of patchable and non-patchable alternate textures
- Fixed ParallaxGen_Diff.json getting extra entries for ignored base meshes
- Fixed certain mods not appearing in conflict view

## [0.9.11] - 2026-02-11

- Added secret experimental dark mode GUI (--force-dark CLI argument)
- Added warning message for weighted ARMA records that have mesh names not ending in _0 or _1
- Reworded several error messages to make them clearer
- New mods will no longer be highlighted if all mods are new (initial PGPatcher run)
- GUI color and help text adjustments
- Grass will now explicitly not be patched for all shader types should a grass Parallax/CM map exist for some reason
- Fixed ignore meshes by mod only working on loose files not BSA meshes

## [0.9.10] - 2026-02-09

- Overhauled launcher GUI for usability (your configs here will be lost in this update, mod rules are preserved)
- Added ability to ignore patching meshes by mod in the mod dialog
- Added ability to indicate ignoring a specific record using record flag 22
- Added ability to ignore certain modeled record types for patching (and their corresponding meshes)
- Mod dialog will have mods that contain just meshes too
- Improved mesh patching performance by only considering what actually exists in plugins
- Added Mod Dev Mode Toggle
- TruePBR patcher is now disabled by default since it is CS only
- Removed Disable Multi-Layer Parallax Patcher
- Removed Plugin Patching option (Now always on)
- Removed Read BSAs option (Now always on)
- Removed TruePBR settings (use Mod Dev Mode toggle)
- Removed Complex Material dynamic cubemap blocklist (use CM metadata spec instead)
- Removed Upgrade Parallax to CM Only when Required toggle (Now always on)
- Fixed unable to open gif error
- Fixed race condition that resulted in CTD at the end of a run under certain conditions
- Fixed game location changing while locked by install location in launcher GUI
- Fixed pgtools crash during mesh patching
- Fixed wrong default arguments for truepbr patcher with pgtools
- Fixed wrong height resizing of completion dialog
- Fixed critical error relating to files in the data folder with non-ASCII extensions

## [0.9.9] - 2025-12-26

- Added warnings and error messages to confirmation dialog with ability to ignore them persistently
- Added progress dialog that appears during processing
- Console will no longer launch by default, can be launched by passing the --console argument
- Added minimize box to all GUI
- Added "Open Log File" button to confirmation dialog
- Mod mismatch warnings are now printed during generation (and are shown in the confirmation dialog)
- Added error messages for mismatched weighted meshes
- Added help text for outputs in launcher GUI
- Default for zip output is now disabled
- Skyrim (non-SE) and Enderal (non-SE) have been removed as game options
- Fixed weight variants being swapped for the other variant when it is not necessary
- Fixed out of order weighted mesh processing edge case

## [0.9.8] - 2025-12-01

- Added support for deleted shapes in combination with alternate textrues
- PBR patcher "delete" will delete the shape instead of setting alpha to 0 now
- Added cancel buttons to launcher and mod sort dialog
- Changed disabled text color in mod sort dialog to be darker for readability
- Added critical error for when vramr output is enabled
- Added error message for record copy failures
- Added context menus for advanced option lists (allowlist, blocklist, etc.)
- Archives will now include PDB files for PGPatcher libraries
- Fixed SSS patcher and Fix Mesh Lighting patcher will only patch default shader types now
- Fixed escape key assuming "okay" action in dialogs
- Fixed download zip file constructed incorrectly due to back slashes on linux
- Fixed restore default shaders assuming empty environment texture is invalid for environment mapping shader type
- Fixed error dialogs not appearing for some cases when multithreading was enabled
- Fixed uncaught exceptions in threads not propagating to the main thread
- Fixed DotNET missing message

## [0.9.7] - 2025-10-24

- Fixed texture hook patchers not generating the output texture

## [0.9.6] - 2025-10-23

- Fixed disable pre-patched materials patcher breaking some instances of upgrade parallax to CM

## [0.9.5] - 2025-10-20

- Added log message when creating zip output
- Fixed disable pre-patched materials patcher wrongly disabling complex materials with dynamic cubemaps
- Fixed slow output zip creation

## [0.9.4] - 2025-10-19

- Multithreading optimizations
- String optimizations
- Improved match caching performance
- Mod sort dialog no longer has "default" listed as a shader
- Added "meshes" blank folder to archive to make mod managers happy
- Added a default blocklist rule for other LOD meshes (click on restore defaults to see it with existing configs)
- Added error logs for failing texture hook patchers
- Fixed texture names in plugins for turkish locales
- Fixed backslashes in zip files for linux users
- Fixed crash from certain kinds of log messages
- Fixed vanilla SSS patcher not generating some texture maps
- Fixed complex material patcher allowing patches on MLP meshes

## [0.9.3] - 2025-10-18

- Added error handling for corrupt plugin (esp) files
- Fixed matching cache not using nif path as a validator key (affected nif filter for PBR)
- Fixed mesh permutation not comparing non-alternate texture sets resulting in incorrect texture results in-game

## [0.9.2] - 2025-10-17

- Fixed multithreading string formatting issue for logging

## [0.9.1] - 2025-10-16

- Fixed PBR prepatch mesh and texture set handling
- Fixed mismatch warning appearing even when no mismatches exist

## [0.9.0] - 2025-10-16

- Redesigned mod priority window for usability
- Rewrote mesh permutation system for accuracy and coverage of entire property tree, not just material type
- Vanilla/default mods can now be prioritized over extended material mods, which allows for non-special material mods to not be overwritten
- Mods can now be disabled such that assets from them are not used for patching your load order (meshes from those mods will still be patched)
- PGPatcher can now be installed as a mod (not required). Doing this will lock the data folder to where you installed it.
- Added metadata spec for complex material for mod author control over additional properties. See wiki.
- Added disable pre-patched meshes post patcher (replaces auto parallax functionality)
- Added "Only When Required" option for parallax to CM upgrade patcher which will convert to CM and patch for CM only when parallax cannot be applied
- Removed optimize meshes post-patcher
- Removed diagnostics advanced option
- If output directory is set to a folder containing an old generated output, the old plugin will be read to keep formids consistent where possible
- Added --highmem CLI argument. Do not use this unless you know what you are doing.
- Messageboxes will now be shown for critical messages and when generation is complete
- Vanilla SSS patcher will now downscale textures by half and save BC1 subsurface maps
- Vanilla SSS patcher is no longer experimental
- Main plugin renamed to PGPatcher.esp and flagged ESM
- Added better error handling for several common error cases
- Disable MLP patcher will now always apply regardless of whether CM exists or not
- Added debug logging and trace logging toggles to the launcher UI advanced options
- Improved logging in general for consistency
- Removed `-v` and `-vv` CLI arguments, they are in the GUI now
- PBR patcher will no longer create texture set jsons (mesh permutation system takes care of this instead)
- Fixed parallax applying on shapes with alpha properties which causes the blue LOD bug (use upgrade to CM option for these)
- Fixed plugins with missing masters being loaded
- Fixed multithreaded trace logs being in inconsistent order
- Fixed incosistent UI panels losing their persistence in the launcher
- Fixed mod managers assuming "shaders" folder should go into data and causing conflicts by renaming to "cshaders"
- Fixed duplicate mesh shapes not being patched for certain edge cases
- Fixed null texture sets not being factored when reordering NIF blocks
- Fixed "fix effect lighting" patcher patching facegen
- Fixed single pass material + parallax bad shader permutation
- Fixed single pass material + back/rim/soft lighting + environment mapping bad shader permutation
- Fixed zip output checkbox not updating apply button states in the launcher GUI
- Fixed some UTF8 files being corrupted in the output zip when converted to ascii (potentially caused the OAR startup crash)
- Fixed crash when modorganizer.ini uses quotes around bytearrays for certain fields
- Fixed plugin strings being set incorrectly for enderal (fix comes from mutagen library update)

## [0.8.13] - 2025-07-04

- Added Particle Effect Light prepatcher for CS (similar to CS particle patch)
- Added workaround for MO2 case where base_directory is not defined but wildcards are used
- Added hair flow map patcher for upcoming CS hair feature
- Added output plugin localization option
- Default blocklist no longer has sky, mps, and magic
- Slightly improved multithreading performance
- Launcher window will no longer be always on top
- Game location, type, and selected profile will be set automatically when MO2 is configured now
- If MO2 is selected and not launched from MO2 a critical error will not be shown
- Added extra data option for MAs to tell PG to ignore patching a shape (see wiki)
- Light placer JSONs will now be patched if PG created a duplicate NIF
- BSDynamicTriShapes will now be patched (primarily for hair)
- Added version to launcher title window
- Fixed nif_filter cache issue with PBR
- Fixed some NIFs being patched even if nothing was changed when TXST records existed
- Fixed CTD when diagnostics are enabled
- Fixed converttohdr pgtools patcher not initializing shader
- Fixed PBR match_normal not matching anything
- Fixed some meshes being skipped due to not having patchable shapes
- Fixed plugins not being created if no new texture sets were required
- Fixed edge case where certain corrupt NIFs cause hangs and memory leaks
- Fixed output exist check happening after existing output deleting
- Fixed EYE_ENVIRONMENT_MAPPING flag not being removed when patching for PBR

## [0.8.12] - 2025-05-18

- Improved efficiency of mod folder mapping by only checking relevant folders
- Improved efficiency of loose file mapping by only checking relevant folders
- Improved efficiency of BSA file loading (about 2x speed difference)
- High memory option will now preserve one step up the stack resulting in faster runtimes
- Changed PBR matching behavior - now known suffixes will not be removed from match_diffuse and match_normal
- Map textures from meshes option is removed, it is now always enabled
- Texture patching is split into its own section now
- PG EDIDs are more reable using the diffuse texture name
- Fixed duplicate NIFs leaving behind the MLP flag when it is incompatible
- Fixed MLP meshes having CM applied to them
- Fixed duplicate meshes with no shader type sometimes getting wrong textures due to common texture sets
- Fixed duplicate texture sets being patched incorrectly for some meshes

## [0.8.11] - 2025-04-05

- Fixed issue for Skyrim VR with mismatching formids between output plugins
- Fixed 3d index being calculated incorrectly for some meshes
- Fixed MO2 operator++ crash for cases where MO2 does not put hidden folders in the VFS
- Fixed mohidden files/folders being included in file map
- Fixed existing output folder deletion checks being case-sensitive
- Fixed PBR vertex_color modifiers not triggering a NIF change
- Fixed PBR empty slot commands having "texture" prepended to them causing errors
- Corrupt NIFs should be handled more gracefully now with an error message indicating which NIF
- Texture name base checks will only operate on a per-slot basis now instead of checking suffixes for every slot
- Fixed "textures" appearing more than once in NIF texture paths causing issues

## [0.8.10] - 2025-03-19

- FormIDs will now be kept persistent across runs where possible
- Fixed unhandled exception around UTF8 chars when diagnostics were enabled
- Fixed diagnostics JSON having some data in incorrect places due to stale pointers
- Improved GPU operation performance
- Added "Fix Subsurface Scattering" post-patcher
- Upgraded CM maps will no longer have red channel as this often is mismatched
- Added default fields support for PBR jsons
- Added "vertex_color_lum_mult" to PBR jsons
- Added "vertex_color_sat_mult" to PBR jsons
- Added critical error for modlist.txt from MO2 being empty
- Added metadata to exe (properties > details in Windows)
- Fixed .dds case check for texture hook patchers
- Added "zbuffer_write" option for PBR jsons
- Fix load order not checking case which results in duplicate modkeys when installing CC mods manually
- Fixed invalid shader permutation for CM + rim lighting + soft lighting + back lighting
- Changed wording on some GUI elements to be more clear
- Crash dumps will now include the local memory state
- Fixed crash dumps not having timestamp in the filename

## [0.8.9] - 2025-02-10

- Added a "Enable Diagnostics" advanced option to generate files to help with support
- Added "Check Paths" toggle for advanced options in the TruePBR patcher
- Added "Print Nonexistent Paths" toggle for advanced options in the TruePBR patcher

## [0.8.8] - 2025-02-04

- Added "Fix Mesh Lighting" pre-patcher (Thanks to Catnyss for their article!)
- Fixed bug where texture sets of duplicate NIFs were not being patched even if an alternate texture didn't exist
- Changed alpha message to say "beta"

## [0.8.7] - 2025-02-02

- Added --full-dump CLI argument to ParallaxGen.exe to generate a full crash dump
- Fixed PBR matching bug when multiple full paths were specified as well as a short path
- Disabled patching for CM on shaders with anisotropic_lighting and soft_lighting
- Re-enabled CM patching on texture sets with slots in 3,6,7
- Fixed non-ascii chars not working for paths in modorganizer.ini
- Issues with plugins will now be printed to console instead of an unhandled exception

## [0.8.6] - 2025-01-28

- 3D name is no longer considered for matching alternate textures
- ParallaxGen.esp now holds new TXST records only
- ParallaxGen_X.esp (where X is sequential numbers) will be created automatically as required based on master limit
- Plugin patching for armor weight checks is now verified that it is actually armor instead of just a NIF named as such (very rare edge case)

## [0.8.5] - 2025-01-27

- Fixed "_1" armor being renamed to "_0" in some cases in the plugin
- Fixed some records being copied to ParallaxGen.esp that were not needed
- Fixed non-armor plugin patching being broken
- Reverted localization change on parallaxgen.esp

## [0.8.4] - 2025-01-26

- Fixed some statics in plugins not being patched
- Fixed only one model of two in armor and armor addon records being patched
- Fixed localization breaking for overridden records in ParallaxGen.esp
- Fixed duplicate meshes not being created past PG1
- Fixed vanilla texture sets not being included in duplicate mesh consideration
- Fixed 1st person armor models not being patched
- Fixed duplicate meshes not being created for _0 or_1 armor meshes depending on which is in the plugin

## [0.8.3] - 2025-01-22

- Fixed some duplicate meshes saving with no data

## [0.8.2] - 2025-01-19

- Added `converttohdr` patcher for pgtools
- Temporarily disabled default patcher because it is causing issues, it will come back with revamped conflict resolution system in 0.9.0
- Removed the GPU Acceleration option, which is now required
- Fixed some custom paths in modorganizer.ini with %BASE_DIR% in them that were not properly parsed
- Specular flag will be set if CM map has glosiness
- Fixed duplicate modkeys crash
- Fixed mesh slot size being modified even if nothing is being patched
- Fixed duplicate meshes not being saved in some cases
- Hopefully fixed conversion error crash

## [0.8.1] - 2025-01-13

- Specular strength will be set to 1.0 for complex material
- Fixed repeated TXSTs not applying to STAT records on 2+ iterations
- Fixed new mods not being sorted according to shader type (including no shader)

## [0.8.0] - 2025-01-12

- Added pgtools.exe modding tools
- Added pgtools patcher to convert particle lights to light placer lights
- loadorder.txt is no longer required
- Mods that do not have any special shader type can be prioritized now
- Existing TXST records will no longer be patched, only new ones will be created
- Added support for PBR fuzz
- Added support for PBR hair
- When mixing shaders with alternate texture records meshes will now be duplicated where required
- Fixed 1PX black dynamic cubemap not being black which would cause really shiny surfaces in recent CS releases
- Parallax maps included in the pbr subdirectory will be considered a different "height pbr" texture type
- Closing mod sort dialog will now close the whole app
- BSMeshLODTriShapes will also be patched now
- Meshes that have higher priority than textures can be patched now
- Plugin patching will also be considered when evaluating mods for conflicts now
- Removed simplicity of snow warning as the mod is not inherently incompatible
- Fixed NULL output in ParallaxGen_Diff.json when PG patched nothing
- PBR patcher clears hair_soft_lighting flag now
- PBR texture swap JSONs are automatically generated
- Fixed yellow highlights staying in mod list after deselecting everything
- Fixed deleted texture maps not actually deleting
- Added additional help text to mod sort dialog
- PBR slot commands will have "textures\\" added to the beginning automatically if not already there
- Specular color will be set to white for complex material that has metalness
- Crash dumps will be generated automatically upon crashing
- PBR delete: true will now set alpha to 0 instead of deleting the shape

## [0.7.3] - 2024-12-09

- Added a warning for simplicity of snow users if PBR or CM is enabled (SoS is incompatible with these shaders)
- Fixed thread gridlock that casued mesh patching to get suck occasionally
- Fixed PBR JSON delete: true not working
- Fixed uncaught exception if mod folder does not exist in MO2
- Fixed dyncubemap blocklist not saving/loading correctly in the GUI
- Fixed dyncubemap blocklist not showing up on start in the GUI if advanced options is enabled
- Fixed uncaught exception when a NIF has non-ASCII chars as a texture slot

## [0.7.2] - 2024-12-07

- Added mesh allowlist
- Added mesh allowlist, mesh blocklist, texture maps, vanilla bsa list, and dyncubemap blocklist to GUI advanced options
- If using MO2 you now have the option to use the MO2 left pane (loose file) order for PG order
- Added ESMify option for ParallaxGen.esp
- Fixed unicode character handling
- Added critical error if outputting to MO2 mod and mod is enabled in MO2 VFS
- Added critical error if DynDoLOD output is activated
- Added "save config", "load config", and "restore config" buttons to the launcher GUI
- MO2 selection will respect custom paths for mods and profiles folder now
- Fixed exceptions when plugin patching is not enabled
- PBR prefix check accounts for slot commands now too
- Improved warning output for texture mismatches
- Fixed case where multiple PBR entries did not apply together
- Fixed PBR slot check to check at the end of applying all entries for the match
- When PBR is the only shader patcher selected "map textures from meshes" will be automatically unselected
- INI files in the data folder will be read for BSA loading now
- Advanced is now a checkbox with persistence in the launcher GUI
- Fixed failed shader upgrade applying the wrong shader
- Shader transform errors don't post more than once now
- Exceptions in threads will trigger exceptions in main thread now to prevent error spam
- Texture TXST missing warnings are changed to debug level
- If mesh texture set has less than 9 slots it will be resized to 9 slots automatically while patching
- New texture sets will be created if required for two different shader types in meshes now

## [0.7.1] - 2024-11-18

- Fixed PBR applying to shapes with facegen RGB tint
- Fixed exception when file not found in BSA archive for CM check
- Added workaround for MO2 operator++ crash
- Max number of logs has been increased from 100 to 1000
- Fixed warning for missing textures for a texture set when upgrading shaders
- User.json custom entries are no longer deleted

## [0.7.0] - 2024-11-15

- Added a launcher GUI
- All CLI arguments except --autostart and -v/-vv have been removed in favor of the persistent GUI
- Added a mod manager priority conflict resolution system with UI
- Complex material will set env map scale to 1.0 now
- Fixed PBR bug when there were two overlapping matches
- Default textures are applied when TXST record cannot be patched for a shader
- Output directory will only delete items that parallaxgen might have generates (meshes folder, textures folder, PG files)
- BSLODTriShapes are now patched too
- Upgrade shaders only upgrades what is required now
- If user does not have .NET framework an error is posted now
- PBR ignore Skin Tint and Face Tint types now
- meta.ini is not deleted when deleting previous output
- Fixed plugin patching bug that would result in some alternature texture records referencing the wrong TXST record
- Fixed NIF block sorting breaking 3d index in plugins
- ParallaxGen.esp will be flagged as light if possible
- Load order configs in the ParallaxGen folder will no longer do anything - use cfg/user.json instead

## [0.6.0] - 2024-10-06

- Added plugin patching
- Fixed PBR rename not functions with certain suffixes
- Fixed ParallaxGen thinking RMAOS files were CM
- -vv logging mode will only log to file now not the terminal buffer
- Added a function to classify vanilla BSAs in the config, which will ignore complex material and parallax files from them
- Fixed retrieval of game installation directories from the registry
- Normal is matched before diffuse for CM and parallax now
- If multiple textures have the same prefix, a smarter choice will be made based on the existing value
- Only active plugins will be considered when plugin patching and loading BSAs now
- Meshes are only considered in the "meshes" folder now
- Textures are only considered in the "textures" folder now
- Fixed "textures\" being added to end of slots in very rare edge cases

## [0.5.8] - 2024-09-21

- Fixed PBR bug when multilayer: false is defined
- Fixed upgrade-shader not generating mipmaps
- Fixed PBR bug with duplicate texture sets
- New method for mapping textures to types by searching in NIFs
- Added --disable-mlp flag to turn MLP into complex material where possible
- Removed weapons/armor from dynamic cubemap blocklist
- Added --high-mem option for faster processing in exchange for high memory usage
- Added wide string support in NIF filenames
- Fixed issue of blank DDS files being checked for aspect ratio
- CM will be rejected on shapes with textures in slots 3, 7, or 8 now
- Added icon to parallaxgen.exe
- At the end parallaxgen will now report the time it took to run the patcher

## [0.5.7] - 2024-09-05

- Fixed sorting issue that would result in some patches being missed
- Updated nifly library to the latest commit (fixes undefined behavior with badly configured NIFs)
- Logging is more detailed now in -vv mode for mesh patching

## [0.5.6] - 2024-09-03

- PBR multilayer: false is now processed correctly
- More robust CLI argument validation
- Runtime for parallax and CM is now n*log(n) worst-case instead of n^2
- Runtime for truepbr average case is n*log(n) instead of n^2
- Introduced multi-threading for mesh generation
- Added --no-multithread CLI argument
- Added --no-bsa CLI argument to avoid reading any BSAs
- Textures that have non-ASCII chars are skipped because NIFs can't use them
- Fixed TruePBR case issue with Texture being capital T
- upgrade-shaders will now check for _em.dds files when checking if an existing vanilla env mask exists
- actors, effects, and interface folders now included in mesh search
- Diff JSON file is generated with mesh patch results (crc32 hash comparisons)
- PARALLAXGEN_DONT_DELETE file is removed from output and replaced by diff file
- PBR will now not apply if the result prefix doesn't exists
- Logs are now stored in "ParallaxGenLogs" and use a rolling log system to make it more manageable
- Added PBR glint support

## [0.5.5] - 2024-08-10

- Fixed TruePBR nif_filter handling
- Fixed TruePBR slotX handling

## [0.5.4] - 2024-08-08

- Fixed complex material applying on PBR meshes
- Fixed output zip file capitalization
- Added error handling for failing to load BSA

## [0.5.3] - 2024-08-07

- BC1 is no longer considered for Complex Material
- Fixed CM lookup memory leak on the GPU
- UTF-16/8 optimizations

## [0.5.2] - 2024-08-06

- Fixed rename issue for truepbr patching
- No longer checking for mask.dds files for CM

## [0.5.1] - 2024-08-04

- Removed loading screen exclusions from NIF config
- findFilesBySuffix now is findFiles and uses globs exclusively
- _resourcepack.bsa is now ignored for complex material
- Creation club BSAs are now ignored for complex material
- _em.dds files are now checked if they are complex material
- mask.dds files are not checked if they are complex material
- User-defined generic suffixes is now possible
- Added JSON validation for ParallaxGen configs
- Complex material lookup is much smarter now
- Added --no-gpu option to disable GPU use

## [0.5.0] - 2024-07-28

- Initial TruePBR implementation
- Added allowlist and blocklist support
- Added --autostart CLI argument to skip the "Press Enter" prompt
- Existing ParallaxGen meshes in load order is checked after output dir is deleted
- Fixed exit prompt to refer to ENTER specifically

## [0.4.7] - 2024-07-27

- GPU code will now verify textures are a power of 2
- Added "skyrimgog" game type
- Top level directory is now checked to make sure a NIF comes from "meshes", dds from "textures"
- Fixed parallax or complex material texture paths not being set correctly for some edge case NIFs
- Fixed aspect ratio checks happening more than once for the same pair
- Output directory + data dir path checking is done using std::filesystem now instead of string comparison
- Fixed bugs where shaders wouldn't compile when in wrong working directory
- Diffuse maps are checked to make sure they exist now before patching mesh
- Fixed help not showing up with -h or --help argument

## [0.4.6] - 2024-07-23

- Added additional error handling for GPU code

## [0.4.5] - 2024-07-23

- Shaders are no longer pre-compiled, they are compiled at runtime
- Skinned meshes are only checked for vanilla parallax now
- Havok animations are only checked for vanilla parallax now

## [0.4.4] - 2024-07-23

- Fixed non ASCII characters in loose file extension causing crashes
- Added global exception handler w/ stack trace
- Dynamic cubemaps overwrite oold cubemap value for CM meshes now
- Shaders are in their own folder now

## [0.4.3] - 2024-07-22

- Fixed parallax being applied on soft and rim lighting

## [0.4.2] - 2024-07-22

- ParallaxGen no longer patches LOD
- Added dynamic cubemaps support

## [0.4.1] - 2024-07-18

- Fixed already generated complex parallax maps regenerating if a heightmap was also included

## [0.4.0] - 2024-07-18

- Added --upgrade-shader argument to enable upgrading vanilla parallax to complex material
- Implemented DX11 into --upgrade-shader process
- Lots of code cleanup and optimization
- Fixed some typos in log messages

## [0.3.3] - 2024-07-15

- Fixed parallax heightmaps not applying correctly for some meshes
- Aspect ratio of texture maps are checked for complex material now too
- Added additional error handling during BSA read step
- CLI arguments are now printed to console
- Wrong CLI arguments results in a graceful termination now

## [0.3.2] - 2024-07-15

- Fixed --optimize-meshes CLI arg not doing anything

## [0.3.1] - 2024-07-15

- Added option to optimize meshes that are generated
- Fixed issue where ignoring parallax caused nothing to work

## [0.3.0] - 2024-07-14

- Before enabling parallax on mesh heightmap and diffuse map are now checked to make sure they are the same aspect ratio
- Complex parallax checking is now enabled by default
- Added a -o CLI argument to allow the user to specify the output directory
- App will throw a critical error if the output directory is the game data directory
- Fixed bug where loadorder.txt would sometimes not be found
- complex material will now remove parallax flags and texture maps from meshes if required

## [0.2.4] - 2024-06-06

- Generation now sorts nif blocks before saving

## [0.2.3] - 2024-06-05

- Fixed crash from failure to write BSA file to memory buffer

## [0.2.2] - 2024-06-05

- Ignore shaders with back ligting, which seems to cause flickering

## [0.2.1] - 2024-06-05

- Fixed BSAs not being detected due to case insensitivity
- Made --no-zip enable --no-cleanup by default
- NIF processing logs will not show the block id of shapes
- getFile now logs which BSA it's pulling a file from
- Fixed crash that would occur if a shape doesn't have a shader
- Generation will now ignore shaders with the DECAL or DYNAMIC DECAL shader flag set

## [0.2.0] - 2024-06-04

- Added support for enderal and enderal se
- Fixed crash when reading invalid INI file

## [0.1.8] - 2024-06-04

- Fixed log level for havok animation warning to trace
- Added additional logging for pre-generation
- Added additional error handling for missing INI files

## [0.1.7] - 2024-06-03

- Added a helper log message for which file to import at the end of generation
- Meshes now don't process if there are attached havok physics

## [0.1.6] - 2024-06-03

- Added wstring support for all file paths
- Added additional trace logging for building file map
- Stopped using memoryio file buffer, using ifstream now
- After generation state file is now cleaned up properly

## [0.1.5] - 2024-06-03

- Fixed an issue that would cause hangs or crashes when loading invalid or corrupt NIFs

## [0.1.4] - 2024-06-03

- Set log to flush on whatever the verbosity mode is set to (trace, debug, or info). Should help reproducing some issues.

## [0.1.3] - 2024-06-02

- Fixed CLI arg requesting game data path instead of game path.
- Made some messages more descriptive
- Made some CLI arg helps more descriptive
- Added a check to look for Skyrim.esm in the data folder

## [0.1.2] - 2024-06-02

- Added error handling for unable to find ParallaxGen.exe
- Added error handling for invalid data paths
- Added error handling for logger initialization
- Added error handling for registry lookups
- Logs now flush on every INFO level message
- Enabled logging for BethesdaGame
- Fixed log message for deleteOutputDir()

## [0.1.1] - 2024-06-02

- Added log flush every 3 seconds to prevent log from being lost on app crash
- Added error message if loadorder.txt doesn't exist

## [0.1.0] - 2024-06-02

- Initial release
