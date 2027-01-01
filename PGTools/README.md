# pgtools

## `pgtools run`

Runs PGPatcher over the load order with its saved settings and without its user interface. Mod priorities come from
`modrules.json`, which is only read: mods it does not list are ordered as the conflict manager would list them first.

| Argument | Meaning |
| --- | --- |
| `--cfg <folder>` | Folder of `settings.json` and `modrules.json` (default: `cfg` beside `pgtools.exe`) |
| `--log <folder>` | Folder of `PGPatcher.log` (default: `log` beside `pgtools.exe`). The log of the last run and its rotated files (`PGPatcher.1.log`, ...) are deleted |
| `--appdata <folder>` | Folder of the game's `plugins.txt` (default: the system's) |
| `--documents <folder>` | Folder of the game's INI files (default: the system's) |
| `--update` | Update the previous output instead of regenerating it |
| `--consider-allmeshes` | Patch meshes that no plugin uses as well |
| `--ignore-mo2vfscheck` | Do not require running under Mod Organizer 2's virtual file system |
| `--disable-dyncubemap` | Do not apply the dynamic cubemap to Complex Material |
| `--force-always-cm` | With the upgrade to Complex Material enabled, upgrade everything |
| `--exclude-facegens` | Do not patch facegen meshes |
| `--esm-all`, `--no-esm` | ESM flag every output plugin, or none (default: only `PGPatcher.esp`) |

Relative folders in the arguments are relative to the working directory. Relative paths inside `settings.json` are
relative to the folder of `pgtools.exe`, also when `--cfg` names another folder.

### Exit codes

| Code | Meaning |
| --- | --- |
| 0 | The output is complete, or there was nothing to patch |
| 1 | The run failed; the console and the log say why. This includes a `settings.json` that is missing or cannot be read |
| Other | The arguments are invalid, or the process crashed |

A run that fails before patching leaves the previous output as it was. One that fails while patching can leave an
incomplete output. If the output could not be zipped, its loose files are kept.
