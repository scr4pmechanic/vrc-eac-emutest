# eac-emu log bridge

A MelonLoader plugin that receives the emulator's records over a named pipe and writes
them through `MelonLogger`, so they land in `MelonLoader/Latest.log` with everything else.

The plugin's name is `eac-emu` on purpose: MelonLoader prints the assembly name as the log
section, so records read `[time] [eac-emu] [function] message` and the message does not
have to repeat the tag.

## Why a plugin and not reflection

The emulator used to resolve `MelonLogger` through the Il2Cpp API. On MelonLoader 0.7 that
never binds: the loader hosts its own runtime, so its assembly is not in the Il2Cpp domain
and there is no type to find. The log fills with `MelonLogger not bound` and the records
stay in the fallback file. A plugin sidesteps all of it and keeps working when the loader
renames things.

## How the modes work

| Side | MelonLoader | This plugin | Behaviour |
| --- | --- | --- | --- |
| Linux (`version.dll`) | never | - | Own console window and `eac-emulator-linux.log` |
| Windows (`EOSSDK-…`) | no | - | Own console window and `EOSSDK-Win64-Shipping.log` |
| Windows (`EOSSDK-…`) | yes | not installed | No window, no file; records are buffered in memory |
| Windows (`EOSSDK-…`) | yes | installed | No window, no file; records go to `Latest.log` through here |

The Linux side never looks for a loader, so it always has a window to watch and a file to
read. On Windows, a loader means no window and no standalone file at all.

`EACEMU_LOG_MODE=console|file|plugin` forces a branch, which is the only way to test the
plugin path on a machine that has the plugin installed but does not want it.

## Build

```sh
dotnet build -c Release -p:MelonLoaderDir="/path/to/VRChat/MelonLoader/net6"