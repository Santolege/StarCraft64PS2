# Build the Stage 4 port on Windows

For a playable image, the [release installer](../README.md#first-launch) is the short path. These instructions are for developers. Use a fresh clone in a short path without spaces. Allow enough disk space for a host compiler, generated files and object files.

## Tools

- Python 3.9+, Git, CMake 3.20+, a C++20 host compiler and Ninja.
- A Windows [ps2dev toolchain](https://github.com/ps2dev/ps2dev) with EE GCC/G++, PS2SDK including the IOP modules, ports and gsKit. Set `PS2DEV` to the directory containing `ee`, `ps2sdk` and `gsKit`. Put all DLL dependencies in PATH.
- A verified USA Z64 dump. Check [its SHA-256](../README.md#first-launch) before generation. Keep the dump and generated game code local.

## Generate and compile

Run the following from the repository root in PowerShell. Stop if any command fails. Put the dump at `rom/starcraft64.z64` before running the generator.

```powershell
$env:PS2DEV = 'C:\ps2dev'
New-Item -ItemType Directory -Force rom,generated/game,dist,build | Out-Null
git clone https://github.com/N64Recomp/N64Recomp.git build/recompiler
git -C build/recompiler checkout ffb39cdad1da5de07eaaa48bd1db4a89a7986771
git -C build/recompiler submodule update --init --recursive
git -C build/recompiler apply ../../recipe/N64Recomp.patch
cmake -S build/recompiler -B build/host -G Ninja -DCMAKE_BUILD_TYPE=Release
cmake --build build/host --target N64RecompCLI
Get-FileHash rom/starcraft64.z64 -Algorithm SHA256
.\build\host\N64Recomp.exe recipe/sc64.toml
python ps2/build_ps2.py
python ps2/build_iso.py
```

If your CMake generator places the executable under a configuration subdirectory, use that path instead. The patch is for the host tool, not the ROM. The supplied recipe covers 4,245 functions and should generate 86 files under `generated/game`. Do not mix generated files from another revision. Use a clean build after changing headers or compiler flags.

## Outputs

The compiler writes `dist/STARCRAFT64.ELF`. The ISO builder packages this ELF with your local ROM as `dist/StarCraft64_PS2.iso`. Keep both the ISO and the dump private.

The release patch targets the archived Stage 4 disc image. A clean Windows build with the existing patched N64Recomp executable generated the game code, linked the ELF and produced an ISO. Its SHA-256 differed from the archived image. Only the installer targets the checksum published in the README. The clean build was not play-tested and the host compiler was not rebuilt during this check.
