# Packaging Flow

## Overview

`ActionManager::BuildData(Platform platform, bool embedded)` is the main function responsible for packaging game assets and compiling the executable. The GameCube is the only platform it packages for; any other platform is refused with an error.

**Location:** [ActionManager.cpp:152](Engine/Source/Editor/ActionManager.cpp#L152)

---

## Function Parameters

| Parameter | Type | Description |
|-----------|------|-------------|
| `platform` | `Platform` | Target platform (GameCube; `Platform` also has Windows, the editor's host, which is not packaged) |
| `embedded` | `bool` | Whether to embed assets into the executable |

---

## Flow Diagram

```
BuildData()
    |
    v
[1] Gather Engine State & Paths
    |
    v
[2] Create Packaged Directory
    |
    v
[3] Cook & Save Assets (Engine + Project)
    |
    v
[4] Generate Asset Registry
    |
    v
[5] Generate Embedded Files (Assets + Scripts)
    |
    v
[6] Copy Scripts (or embed them)
    |
    v
[7] Copy Project Files (.octp, Config.ini)
    |
    v
[8] Compile Executable (make -f Makefile_GCN)
    |
    v
[9] Copy Executable to Packaged Directory
    |
    v
[10] Write the banner and the disc image (.iso)
```

---

## Detailed Step-by-Step Flow

### Step 1: Initialize Paths and State

```cpp
std::string octaveDirectory = SYS_GetOctavePath();
const EngineState* engineState = GetEngineState();
bool standalone = engineState->mStandalone;
const std::string& projectDir = engineState->mProjectDirectory;
const std::string& projectName = engineState->mProjectName;
```

**Path Resolution (`SYS_GetOctavePath`):**
- First checks current directory for `Octave/imgui.ini`
- Falls back to executable directory if `Standalone/Standalone.rc` not found
- Returns empty string on the GameCube

### Step 2: Create Packaged Directory Structure

**Directory Structure Created:**
```
{ProjectDir}/Packaged/
    └── GameCube/
        ├── Engine/
        └── {ProjectName}/
```

- Existing platform directory is **deleted** and recreated fresh

### Step 3: Cook Assets

The `saveDir` lambda recursively processes asset directories:

1. Creates corresponding directory in packaged folder
2. Loads each asset (if not already loaded)
3. Saves platform-specific `.oct` file
4. Optionally adds to embedded assets list (if `embedded`)
5. Unloads asset if it wasn't originally loaded

**Packaged Asset Paths:**
- Engine assets: `{PackagedDir}/Engine/{path}/`
- Project assets: `{PackagedDir}/{ProjectName}/{path}/`

### Step 4: Generate Asset Registry

Creates `{PackagedDir}/{ProjectName}/AssetRegistry.txt` containing:
```
{AssetType},{AssetPath}
{AssetType},{AssetPath}
...
```

### Step 5: Generate Embedded Files

Creates in `{ProjectDir}/Generated/`:
- `EmbeddedAssets.h` / `EmbeddedAssets.cpp`
- `EmbeddedScripts.h` / `EmbeddedScripts.cpp`

If `standalone`, copies Generated folder to `Standalone/`

### Step 6: Handle Scripts

| Mode | Behavior |
|------|----------|
| `embedded` | Gathers scripts for embedding |
| Otherwise | Copies script folders to packaged directory |

**Script Locations:**
- Engine: `{OctaveDir}/Engine/Scripts/` -> `{PackagedDir}/Engine/Scripts/`
- Project: `{ProjectDir}/Scripts/` -> `{PackagedDir}/{ProjectName}/Scripts/`

Note: `LuaPanda.lua` is removed for non-desktop platforms (saves 148KB)

### Step 7: Copy Project Files

Copies to packaged directory:
- `{ProjectName}.octp` (project file)
- `Config.ini` (configuration)

### Step 8: Compile

Always compiled (there is no prebuilt game executable to reuse):
```
make -C {BuildProjDir} -f Makefile_TEMP -j 12
```
`Makefile_TEMP` is a copy of the project's `Makefile_GCN` (copied from `Standalone/` if the project has none). The
Generated files and, if missing, `Standalone/Source` are copied into the build folder first.

### Step 9-10: Copy, Banner and Disc Image

The `.dol` is copied from `Build/GCN/` into the packaged folder and renamed to the project's name, then
`opening.bnr` and the bootable `.iso` are written beside it.

---

## Output Paths Summary

### Packaged Directory
```
{ProjectDir}/Packaged/{Platform}/
```

### Build Output
| Platform | Build Path | Extension |
|----------|-----------|-----------|
| GameCube | `Build/GCN/` | `.dol` (and `.iso` in the packaged folder) |

### Generated Files
```
{ProjectDir}/Generated/
    ├── EmbeddedAssets.h
    ├── EmbeddedAssets.cpp
    ├── EmbeddedScripts.h
    └── EmbeddedScripts.cpp
```
