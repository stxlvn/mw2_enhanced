# DLSS bridge (`mw2coop_dlss.dll`)

NVIDIA's DLSS Super Resolution for the mod's upscaling path (`[display] dlss=1`, `src/fsr3.c`). It is a separate DLL on purpose.

## Why it is apart from the mod

NVIDIA's SDK (headers, libraries, `nvngx_dlss.dll`) is under the **NVIDIA RTX SDKs License** (`LICENSE.txt` in [NVIDIA/DLSS](https://github.com/NVIDIA/DLSS)), which is not an open source license.
Among other things it does not let the SDK be distributed as source, or become subject to an open source license (clauses 4b, 4e), and it asks for terms at least as protective as its own
when NVIDIA's binaries are passed on (2c). So:

- nothing from NVIDIA's SDK is in this repository, and the main `winmm.dll` has no NVIDIA code in it: it only loads `mw2coop_dlss.dll` at run time (`dlss_dir`);
- `dlss_bridge.cpp` and `msvc_shims.c` here are the mod's own code (GPL-3.0-or-later like the rest of the mod; the GPL section 7 permission in `NOTICE` lets the bridge be
  conveyed linked with NVIDIA's library, which stays under NVIDIA's license) and include NVIDIA's headers only at build time, from a local copy of the SDK;
- the GitHub nightly build fetches the SDK only to build the bridge (NVIDIA/DLSS at the commit pinned in `.github/workflows/nightly.yml`, its headers and the one static
  library checked against [`sdk.sha256`](sdk.sha256), the repository's bytes) and never publishes it;
- the bridge DLL is not part of the default release archives: it is a separate archive of the release, `mw2coop-dlss-<version>.zip` (owner, 2026-11-18), made by
  `tools/make_dlss_archive.sh <version>` (on the developer's PC for a release; the nightly workflow makes one for each nightly, owner 2026-12-03) with `content/release/dlss/INSTALL-DLSS.txt` and `NOTICE-DLSS.txt`. The bridge links NVIDIA's static library, so the archive follows the
  license's distribution requirements (2a-2d): it is distributed only as a part of the mod (never as the SDK on its own, 4b), `NOTICE-DLSS.txt` gives the players terms at least as
  protective as NVIDIA's for its portions (2c: use with the mod only, no reverse engineering, no separate distribution, no open source license, as is, no endorsement by NVIDIA), and
  NVIDIA's `nvngx_dlss.dll` is never packed: players take it from NVIDIA (`lib/Windows_x86_64/rel` of https://github.com/NVIDIA/DLSS).

## Build (needs the SDK on the machine)

```sh
# the SDK: a checkout of https://github.com/NVIDIA/DLSS (folders include and lib/Windows_x86_64 are enough), pinned by commit and checked by hand;
# the DLL is signed by NVIDIA (Get-AuthenticodeSignature)
DLSS_SDK=../third-party/dlss sh src/dlss/build_dlss.sh      # -> build/mw2coop_dlss.dll
```

`nvsdk_ngx_s.lib` is built with MSVC; it links into the llvm-mingw build with `msvc_shims.c`, which provides the 12 MSVC runtime symbols the library imports (the stack cookie, the
thread-safe statics support, `operator new` / `delete` and two STL failure helpers) and with the MSVC default-library directives switched off in the link line.

## Use

Put `mw2coop_dlss.dll` and NVIDIA's `nvngx_dlss.dll` (from the SDK's `lib/Windows_x86_64/rel`) into `mw2coop\dlss` in the game folder (the default `dlss_dir`), or into another
folder and set in `settings.ini`:

```ini
[display]
dlss=1
dlss_dir=C:/path/to/that/folder
upscale_width=1920
upscale_height=1080
```

The game's own resolution (Options > Video or `r_customMode`) is the render size, as with FSR 3. A GeForce RTX card and a current NVIDIA driver are needed; the log (`mw2coop.log`, lines
starting with `dlss:`) says why DLSS did not start.

## What it does

`dlss_bridge_init` starts NGX on the game's Direct3D 12 device (the Direct3D 9 on 12 layer) and checks that DLSS is available; `dlss_bridge_create` makes the feature for the render and output
sizes (low-resolution motion vectors, DLSS's own exposure, LDR color); `dlss_bridge_evaluate` records one evaluation on the mod's command list with the color, the depth, the motion
vectors in render pixels (without jitter), the output and the jitter offsets. Everything else (the camera, jitter in the projection, depth and vector passes, history resets) is the code
shared with FSR 3 in `src/fsr3.c` (and, on the native Direct3D 12 renderer, `src/dx/natfsr3.c`).

`dlss_bridge_create_view` / `dlss_bridge_evaluate_view` (2026-12-01) do the same for one of up to four views, each with a feature of its own: the native renderer upscales the split
screen's two players separately, each with its own history (one feature shared by two cameras would blend them). `dlss_bridge_create` / `_evaluate` are view 0. The mod still works
with an older bridge that lacks the view functions: one view as before, and in the split screen the second player's view is stretched (the log says so); the release's DLSS archive
must be built again from this source for the split screen.
