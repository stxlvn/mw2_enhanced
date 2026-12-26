<p align="center"><b>English</b> · <a href="README.ru.md">Русский</a></p>

<p align="center">
  <img src="docs/banner.jpg" alt="Call of Duty: Modern Warfare 2 Enhanced" width="100%">
</p>

<p align="center">
  <a href="https://github.com/stxlvn/mw2_enhanced/releases/latest"><img alt="Latest release" src="https://img.shields.io/github/v/release/stxlvn/mw2_enhanced?label=release&color=78c020"></a>
  <a href="https://www.nexusmods.com/codmw2/mods/99"><img alt="Nexus Mods" src="https://img.shields.io/badge/Nexus_Mods-MW2_Campaign_Co--op-d98f40"></a>
  <img alt="Status: release" src="https://img.shields.io/badge/status-release-78c020">
  <img alt="Players: 2" src="https://img.shields.io/badge/players-2-4a4a4a">
  <img alt="Windows x64" src="https://img.shields.io/badge/Windows-x64-4a4a4a">
  <a href="LICENSE"><img alt="License: GPL-3.0-or-later" src="https://img.shields.io/badge/license-GPL--3.0--or--later-4a4a4a"></a>
</p>

<h3 align="center">Call of Duty: Modern Warfare 2 (2009), made better. Play the whole campaign with a friend.</h3>

<p align="center">
  <b>Modern Warfare 2 Enhanced</b> (formerly MW2 Campaign Co-op Mod) is a mod for the original 2009 game on Steam, in the spirit of <a href="https://github.com/alicealys/h2-mod">h2-mod</a>. It adds what the game lacks most: <b>two-player co-op for the whole campaign</b>, over the network or on one PC in <b>split screen</b>, and fixes and improves the game itself along the way. From the author of <a href="https://github.com/stxlvn/cod4_enhanced">Call of Duty 4: Modern Warfare Enhanced</a>.<br>
  <a href="https://github.com/stxlvn/mw2_enhanced/releases/latest"><b>⬇ Download the latest release</b></a> · <a href="https://www.nexusmods.com/codmw2/mods/99">Nexus Mods</a> · <a href="#install">Install</a> · <a href="#known-issues">Known issues</a>
</p>

<p align="center">
  <a href="https://discord.gg/5cyCznrVw"><img alt="Join our Discord server" src="https://img.shields.io/badge/Join_our_Discord_server-5865F2?style=for-the-badge&logo=discord&logoColor=white" height="52"></a>
</p>

---

## ✨ Features

### 🤝 Co-op campaign

- 🤝 **The real campaign, for two.** Both PCs run the same level in lockstep, so the world, the enemies and every scripted scene are shared, not faked.
- 🎬 **Every set piece reworked for two players**: vehicles, turrets, climbs, swims, cutscenes and the final knife fight. The [list](#missions) is below.
- 🎯 **Enemies fight both of you**, and scenes that protect the player protect both.
- 🩹 **Downs and revives** with the game's own Spec Ops system; both down means a restart together. The host picks in the lobby what happens to a player nobody revived in time: the mission fails, or they get up beside their partner.
- 🚩 **The game's own checkpoints**: a failed mission takes both back to the last one, with the level, the enemies and both players' weapons as they were.
- 💾 **A save for each playthrough**, kept by the host. It remembers who played it: "Continue" goes on with that partner from the last checkpoint, "Pick a save" lists the rest. A partner who was not in that session is asked whether to get the checkpoint from the host. Missions and achievements unlock for both, as in single player.
- 🔁 **Back after a broken connection**: when the link breaks or one game crashes, the partner's game joins the host's lobby again by itself, and both go on from the last checkpoint after 5 seconds. A game that closed asks at its next start, within 30 minutes, whether to go on.
- 🧭 **Hosting and joining in the game's menus**: a lobby with Ready and Start, the mission select, open, friends-only or password access, a list of games on the network, joining by address, by name or by Steam invite.
- 🎚 **Difficulty**: online, the host picks one for both; in split screen each player picks their own.
- 🔫 **Friendly fire switch** in the lobby (on by default).
- 📍 **Markers for your partner**: tap Z to mark what you look at: an enemy, a vehicle, a grenade, a weapon or a place. Twice quickly marks danger. Hold Z for a wheel of signals, with "On me" and "Need ammo" among them. Your squad calls the marker out.
- 📏 **Where your partner is**: an arrow at the edge of the screen shows the way and the distance in metres.
- 💬 **Text chat**: T opens a line, Enter sends it.
- 🎙 **Push-to-talk voice**: hold CapsLock to talk, no Discord needed.
- 🎞 **Loads like single player**: the mission's briefing film plays for both, and either player can skip it.
- 🌐 **Made for real connections**: a Windows Firewall prompt and UPnP port forwarding for the host, and Steam invites that get through any router. On a bad connection the picture catches up smoothly and your shots still count.
- 🖥 **Split screen on one PC** (experimental): two players in one window, cut top and bottom as on the Xbox 360, in the campaign and in Spec Ops. Each has their own view, weapons, HUD and difficulty, and their own aim assist and vibration on a gamepad.
- 🐞 **Report a bug**: a row in the pause menu packs the logs of both PCs, a screenshot and the crash dump into a zip in `mw2coop\reports`.

### 🛠 Fixes and improvements of the game

- 🎮 **Gamepads**: Xbox, and PlayStation, Switch or 8BitDo through SDL 3, with the console layout, aim assist, vibration and their buttons in the hints, in single player and in co-op.
- 🧭 **A new main menu**: Campaign, Spec Ops and Multiplayer in one place, and the mod's options in Settings → Enhanced.
- 🖼 **Borderless full screen by default**, so Alt+Tab does not lose the graphics device. In windowed mode the window fits on the screen.
- ⚡ **Faster level loads**: a level loaded again opens about a fifth faster.
- 🔫 **cg_weaponFov**: the weapon keeps its normal size however wide you set the view.
- ⌨️ **A developer console** on the `~` key, with search, Tab completion and pinned variables.
- 🧾 **The HUD stays on the screen** while a subtitle shows, and on ultrawide monitors (21:9, 32:9) the view, the HUD, the menus and the films keep their proportions.
- 🔭 **Upscalers and new renderers** (experimental, off by default, 64-bit): AMD FSR 3, NVIDIA DLSS, and DirectX 11 and 12 with HDR and low latency. [More](#upscalers).
- 🔤 **Fonts closer to the English original** and corrected lines in the Russian game.
- 🔊 **The 64-bit game's own bugs**: rooms echo and the scenes' sound filters work again, the music goes on after a checkpoint instead of starting over, and swapping the flare for a weapon on the floor in Whiskey Hotel no longer drops to the menu.
- 🐞 **The game's own mission bugs** (both builds): no more getting stuck under the Gulag's catwalk, no failed mission for the C4 on the oil rig, no third weapon in Second Sun, no M4 in the unarmed run of The Hornet's Nest, no Team Player crash from Dunn in the convoy queue, Wolverines! waits for you to board, and more fixes in Contingency, Just Like Old Times, Exodus and S.S.D.D.
- 🔄 **Updates from the game**: the main menu offers a newer release and installs it.
- 🧩 **Nothing of the game replaced**: one `winmm.dll` and a `mw2coop` folder. Without a co-op session the co-op scripts stay off.

<a id="missions"></a>
## 🎮 Missions

| Mission | Reworked for two |
|---|---|
| S.S.D.D. | a rifle, a pistol and grenades for each at the range; the course's gates close once both are through, and either player's sprint counts |
| Team Player | the first at the glowing seat is the gunner, the other rides along; you cannot hurt each other on the ride; the crash is for both |
| Cliffhanger | you climb the ice side by side, each with your own icepicks; Soap catches each of you after the big jump; a snowmobile each; the helicopter waits for both |
| No Russian | both are in Makarov's crew; cover and the line of fire count for either player; the ending shoots both |
| Takedown | both ride in the opening car, each ducks on their own key |
| Wolverines! | your partner rides in the opening and closing Humvees; either player's smoke grenade marks the BMP |
| The Hornet's Nest | both start together; both jump the gap and Soap reaches for each; the first on the rope ladder starts the scene, the other grabs it too |
| Exodus | both start together; the laser designator goes to one of you at random |
| The Only Easy Day... Was Yesterday | an SDV each, both surface; whoever strikes first does the stealth kill; the hostage assault waits for both; the escape helicopter takes both |
| The Gulag | both fly in at the helicopter's door; the explosion and the fall knock both down; the cellblock's rope in turns; each hooks up for the evacuation |
| Of Their Own Accord | the Blackhawk ride is for both; the Barrett belongs to whoever takes it |
| Contingency | in split screen a gamepad steers the Predator missile too |
| Second Sun | both wake up in the crash and stand side by side at the ISS; after the blast both walk slowly, and a falling helicopter chases each of you |
| Whiskey Hotel | a flare each on the roof |
| Loose Ends | a mine each in the ambush on the way to the house; Shepherd's betrayal hits both |
| The Enemy of My Enemy | your partner rides in the back seat of the UAZ into the C-130 |
| Just Like Old Times | the first to hook up goes down and kills the guard, the other follows; the cave's collapse takes both |
| Endgame | one drives the boat, the other shoots from the bow; whoever strikes Shepherd first plays the knife fight, the other watches with the knife in their own fist |

A mission's intro holds both players and plays only the first time it starts. Met a scene that follows player 1 only? Tell us.

## 🧭 Plans

Modern Warfare 2 Enhanced grows from a co-op mod into an improvement of the whole game: the translation and the fonts, the picture, quality of life. There are no dates; what is done is in the [changelog](CHANGELOG.md). Ideas and bug reports go to [Issues](https://github.com/stxlvn/mw2_enhanced/issues) or [Discord](https://discord.gg/5cyCznrVw).

<a id="install"></a>
## 📦 Install

> You both need **Call of Duty: Modern Warfare 2 (2009) on Steam** and **the same version of the mod**.

1. Download `mw2coop-<version>.zip` from [Releases](https://github.com/stxlvn/mw2_enhanced/releases/latest). For the older 32-bit game or the iw4x-sp client take `mw2coop-<version>-x86.zip` instead.
2. Steam → Library → Modern Warfare 2 → ⚙ Manage → **Browse local files** (the folder with `iw4sp.exe`).
3. Copy `winmm.dll` and the `mw2coop` folder there and start the game.
4. **Host:** Campaign → Two players online. The lobby has the mission, the difficulty and the access.
5. **Partner:** accept the host's Steam invite, or Campaign → Join a game: pick the host's game from the list or type the host's address.
6. Both press **Ready**, the host presses **Start**.

**Split screen on one PC:** Campaign → Split screen. Each player presses a button on the device they will play on (the cards Alpha and Bravo show it), then Start. Gamepad options: Settings → Controls → Gamepad: Alpha and Gamepad: Bravo.

**Updates:** when a newer release is out, the main menu offers it. **Update** downloads it, checks its SHA-256, puts the files in place and restarts the game; your settings, saves and logs stay, and if anything goes wrong every file is put back. The request carries nothing about you but the mod's version. Settings → Enhanced → "Check for updates" turns it off. Update both PCs.

> **Nightly builds:** every change of the code is published as the pre-release [nightly](https://github.com/stxlvn/mw2_enhanced/releases/tag/nightly). It is only compiled and run through the tests that need no game, not played: back up your `winmm.dll` and `mw2coop` folder, and expect bugs.

<a id="verify"></a>
<details>
<summary>🔏 <b>Check that a nightly was built from this code</b></summary>

GitHub signs each nightly archive and the `winmm.dll` in it: which commit it was built from, and by which run. With [GitHub's command line tool](https://cli.github.com) (signed in):

```
gh attestation verify mw2coop-nightly-<date>-<commit>.zip --repo stxlvn/mw2_enhanced
```

Only nightlies are signed, from the end of December 2026 on: the releases and the older nightlies give an error there. GitHub shows the SHA-256 of each archive next to it on the release's page.

</details>

**To uninstall:** delete `winmm.dll` and the `mw2coop` folder.

<a id="linux"></a>
### 🐧 Linux and Steam Deck

The mod is the same one; the game runs in Steam's Proton. Start the game once without the mod, quit, then in a terminal (Steam Deck: Desktop Mode → Konsole):

```sh
curl -fsSLO https://raw.githubusercontent.com/stxlvn/mw2_enhanced/main/content/release/mw2coop-linux.sh
sh mw2coop-linux.sh
```

The script finds the game (also with Steam from Flatpak or Snap, or on an SD card), downloads the newest release, checks its SHA-256, copies the files and switches the mod on in the game's Proton prefix. It needs no root. Run it again to update, or with `--uninstall` to take the mod out.

**By hand:** copy the files as on Windows, then Steam → the game's Properties → Launch Options:

```
WINEDLLOVERRIDES="winmm=n,b" %command%
```

Without that line Wine uses its own `winmm.dll` and the mod does not start. The iw4x-sp client needs it too, in its own launch options.

> **Tested only in part.** With the iw4x-sp client the mod runs under GE-Proton 11 in WSL 2 (Linux inside Windows): the install script, the menu, the films, a level, and a network game with a Windows PC. The official 32-bit and 64-bit games, a real Linux PC and a Steam Deck are not tested. Tell us how it went, and attach `mw2coop/mw2coop.log`.

## 🌐 Playing over the internet

The host needs UDP port **28960** reachable from outside. The mod asks your router to open it (UPnP) and offers to add the rule to the Windows Firewall. If the router does not do UPnP, forward the port by hand. On Linux the mod does not look at the firewall: if yours is on (ufw, firewalld), let UDP 28960 in.

No way to forward the port? Join through a **Steam invite**: when the host does not answer within 3 seconds, the join goes through Steam by itself, behind any router. Or use a shared VPN such as Radmin VPN: the host's game shows up in the partner's list, or the partner types the host's VPN address. The iw4x-sp client has no Steam path: use a VPN there.

Something wrong? Open the pause menu → **Report a bug** and attach the zip to an [issue](https://github.com/stxlvn/mw2_enhanced/issues) ([how to write one](docs/reporting-issues.md)). If the game froze, wait about 20 seconds before you end it (over a minute on a loading screen): the mod writes into its log what the game was doing, and the report made after the next start has it. If the join never gets through, see [below](#joining).

<a id="known-issues"></a>
## ⚠️ Known issues

- **Not every mission has been played to its end by people.** Two players went through the campaign, on older builds; the rest is tested by bots. Tell us how far you got.
- Not tried for real yet: a PlayStation, Switch or 8BitDo pad, any gamepad outside the split screen, and a Steam invite that switches to Steam by itself (tested with a stand-in for Steam).
- Linux and Steam Deck: tested only with the iw4x-sp client, in Linux inside Windows (WSL 2); the official games and a real Linux PC are not ([how to install](#linux)). The DirectX 11 and 12 renderers and the upscalers are untested there.
- The older 32-bit game: a failed mission starts again at the level's section, not at the last checkpoint, because the game's own integrity check stops it when a save loads. It used to freeze on a loading screen with Discord's overlay on; 15 test loads since the fix were clean, but if it still happens, turn the overlay off and tell us. In Takedown's opening car both players have to duck: if one is shot there, the same check closes both games.
- The 64-bit game has no Juggernaut music (the sting when a Juggernaut attacks, in Spec Ops and the museum): `sound\music\pmc_time_running_out_losing.mp3` is missing from its install, and the mod may not hand out the game's files. If you have the older 32-bit game, open its `main\iw_20.iwd` (a zip archive) and copy `sound\music\pmc_time_running_out_losing.mp3` to `<64-bit game>\main\sound\music\`: the game plays it from there.
- Split screen: one keyboard and mouse, the rest are gamepads. Each sound is heard from the nearer player's place.
- Slow motion plays on both screens, whoever triggers it.
- The DirectX 11 and 12 renderers were tested by bots on all 19 levels, not yet by people in whole missions.
- Upscalers do not add frames where the processor is the limit, as at 1080p on our RTX 3060 laptop.

## 🧪 How it's tested

Two copies of the game on one PC (host and partner), or one copy in split screen, driven by in-game bots. Each check runs on both machines and reports PASS or FAIL; the bots press real buttons where it matters, and a level tour visits every start point and takes pictures of both screens. Every fix comes with a test that failed before it and passes after. On GitHub every pull request checks the patches and scripts and builds the mod.

---

<a id="keys"></a>
<details>
<summary>⌨ <b>Keys and settings</b></summary>

| What | Key | How to change it |
|---|---|---|
| mark what you look at; hold for the wheel | Z (a pad's Back) | `[input] ping_key`, or `bind <key> +mw2coop_ping` in the console |
| talk to your partner | CapsLock | `[voice] talk_key`; `[voice] enabled=0` turns the voice off |
| text chat (Esc closes it, Ctrl+V pastes) | T | `[chat] key`, or `bind <key> mw2coop_chat` in the console |
| the developer console | `~` | |

The wheel of markers: enemy, attacking, going here, wait here, danger, fall back, watching, covering, On me (brings your partner to you, outside the story's scenes), Need ammo (your partner presses Use on you to hand over a magazine).

Some switches in `mw2coop\settings.ini`, which you edit with the game closed:

- `[gameplay]`: fall damage, jump height and gravity; the host's values go to both players.
- `[display] borderless=0`: the game's own full screen. `window_fit=0`: windows as the game makes them. `marker_distance=0`: no distances on the markers. `fonts=0`: the Russian game's own fonts.
- `[native] solopad=0`: no gamepad outside the split screen.
- `[network] version_check=0`: the host lets in a partner with another version of the mod. `steam_fallback=0`: a join never switches to Steam. `steam_relay=1` on both PCs: a Steam invite goes through Steam from the start.

All of them, with their defaults: [docs/settings-reference.md](docs/settings-reference.md).

</details>

<a id="joining"></a>
<details>
<summary>🌐 <b>If joining does not work</b></summary>

**"Joining game, attempt 1", then an error after about 20 seconds that no signal came from the other player:** the partner's packets do not reach the host. Most often the host's router or provider lets nothing in: the lobby's NAT type says Strict, or the provider gives no public IPv4 address (CGNAT, DS-Lite), and UPnP cannot open a port there.

- Join through a Steam invite, or set `steam_relay=1` on both PCs. The older 32-bit game has it too; the iw4x-sp client does not.
- Over a VPN join through Campaign → Join a game, or `mw2coop_join <address>` in the console. The game's own `connect` skips the mod's join step and waits for ever.
- Each player needs their own Steam account: the host ignores a join from its own Steam ID.
- The port can be changed in `mw2coop\settings.ini`, the same on both PCs.

Still nothing? Send `mw2coop\mw2coop.log` from both PCs.

</details>

<a id="upscalers"></a>
<details>
<summary>🔭 <b>Upscalers and the DirectX 11 and 12 renderers</b></summary>

Experimental, off by default, in the 64-bit game only.

**Renderers:** Settings → Enhanced → DirectX version (`[display] directx11=1` or `directx12=1`). They replace the game's Direct3D 9 drawing and add tearing and low latency, HDR, forced anisotropic filtering, an anti-aliasing override and a shader cache. See [docs/native-dx-plan.md](docs/native-dx-plan.md).

**Upscalers:** Settings → Enhanced → Upscaler. The game renders below the window's size and AMD **FSR 3** or NVIDIA **DLSS** (GeForce RTX) scales the picture up, on the DirectX 12 renderer. They pay off where the graphics card is the limit. On an RTX 3060 laptop at 1080p, where the processor is, they cost frames: about 200 fps without, 184–189 with FSR 3 and 163–173 with DLSS.

The mod does not ship the vendors' files. Put them in `mw2coop\fsr3` and `mw2coop\dlss` in the game folder (or name other folders with `fsr3_dir` and `dlss_dir`):

- FSR 3: `amd_fidelityfx_loader_dx12.dll` and `amd_fidelityfx_upscaler_dx12.dll` from AMD's FidelityFX SDK, folder [`Kits/FidelityFX/signedbin`](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK/tree/7539ae8b6568ad29ed78a753404351daf3b5cca7/Kits/FidelityFX/signedbin) (checked with the SDK 2.4.0).
- DLSS: `mw2coop_dlss.dll` from `mw2coop-dlss-<version>.zip` of the same release (it contains NVIDIA's SDK code, under NVIDIA's terms in its `NOTICE-DLSS.txt`; [how it is built](src/dlss/README.md)), and `nvngx_dlss.dll` from NVIDIA's DLSS SDK, folder [`lib/Windows_x86_64/rel`](https://github.com/NVIDIA/DLSS/tree/9981c6350dc58c0ce21f024fd65e31e851c31689/lib/Windows_x86_64/rel) (checked with DLSS 310.9.16).

</details>

<details>
<summary>🛠 <b>For developers: how it works</b></summary>

- `winmm.dll` is a proxy: all 180 `winmm` exports go to the system DLL. `iw4sp.exe` imports `winmm.dll`, so Windows loads the proxy from the game folder.
- Addresses come from reverse engineering the 64-bit build and the official 32-bit build (Ghidra) and are listed with what they are in `src/game.h`, `src/scripts.c`, `src/native.c` and the other sources. Every use goes through `XR()`: on the builds the mod was made on they are used as they are, the iw4x-sp client's 1.0.159 exe has its own table (`src/addr159.c`), and on any other build (an update, another edition) the mod finds them by byte signatures (`addresses-x64.txt` / `addresses-x86.txt`, made by `tools/addrsig.py`) and runs when 95% or more are found (`[native] movedbuilds`); a feature whose addresses were not found turns itself off. See [docs/address-resolution.md](docs/address-resolution.md).
- `Scr_AddSourceBuffer` is replaced: `mw2coop\scripts\<file>` adds or replaces a script, `mw2coop\patches\<file>.patch` edits the game's own script text when it loads. Both only in a co-op session (the dvar `coop` is 1); in single player the game's own scripts run untouched, except the fixes of the game's own bugs that are no part of the co-op (`<script>.fix.patch`, `maps\_mw2fix*.gsc`: the Museum civilians), which load in every session. The mod never ships whole game scripts. Patch format: see `src/scripts.c`. If another mod already replaced the function, mw2coop chains it.
- `content/scripts/maps/_mw2coop.gsc` is the co-op campaign framework: campaign mode in a co-op session, keeping player 2 with player 1, weapon sync, checkpoints as level start points, restart when both players are down, the end of a mission. Scripts ask the host's DLL for actions (restart, save progress) through the dvar `mw2coop_cmd`.
- Saves: the game's own checkpoints (autosaves) are taken as in single player, on both PCs in the same frame, and kept in memory; a failed mission loads the last one on both, so the level comes back as it was at the checkpoint (its scripts, AI, objectives and dialogue too; `src/saves.c`). The official 32-bit exe quits when it loads a save (its own integrity check, which the mod does not touch), so with it, and in a session with such a partner, a failed mission still restarts at the level's start point; the iw4x-sp client loads them like the 64-bit game. Before it loads, the host checks that the client holds the same checkpoint; if not, both restart at the level's start point. Between sessions ("Continue") the host's save is `mw2coop\progress\save_<n>.txt` (mission, start point, the last checkpoint's tag, members: each partner's id from his `mw2coop\player.ini`, Steam ID and name; see `src/progress.c`), and each PC keeps its own copy of the last checkpoint in `players\save\mw2coop_<key>.svg` (its tag in `mw2coop\progress\snap_<key>.txt`). "Continue" loads that checkpoint on both PCs, so only the partner the playthrough was last played with can continue it: anyone else is offered a new game. A save from before checkpoints (no tag) continues at its start point, as before.
- In a co-op session GSC `getdvar` only returns dvars with certain flags; the DLL flags `start` and the QA dvars, and every dvar a level script sets itself, so levels that read back their own dvars behave as in single player.
- Difficulty: the lobby's popup only latches `g_gameskill`; the DLL hooks `profile_difficultySave` for the host's pick and sends it to the client with `coopLaunch`.
- Diagnostics in `mw2coop\mw2coop.log`: GSC errors with the script call stack (repeats logged at 1, 2, 3, 10, 100, 1000... hits), crashes with the faulting RVA and stack, `!trace <rva>` logs every call of a builtin method.
- Split screen: one game process runs two local players. The DLL keeps a second copy of the client state (view, HUD, effects system, input, sound listener) and swaps it in for player 2 every frame; each player is drawn in a renderer frame of his own and both are shown in one present, as the Xbox 360 version does (mode 11: `src/native.c`, [docs/native-splitscreen-360.md](docs/native-splitscreen-360.md); the first design, which composed two halves and was removed on 2026-11-18, is in `docs/native-splitscreen-plan.md`). The lobby picks each player's device from the first button pressed on it.
- The 32-bit mod (`sh build.sh x86`, `docs/32bit-plan.md`) also runs on the iw4x-sp client (it recognises the client's 1.0.159 exe at run time; that exe's addresses are mapped in `src/addr159.c`, generated by `tools/gen_addr159.py`) and ships as `mw2coop-<version>-x86.zip` in each release.

</details>

<details>
<summary>⌨ <b>Hosting and joining by hand (console)</b></summary>

For scripted tests, these lines can go into `mw2coop\commands.txt`, which the mod runs in order (appended lines run as they arrive; `!sleep <ms>` waits). For one-off use, enter the same game commands in the developer console; `!`-prefixed diagnostics from the command file (such as `!cmds`, `!dvars` and `!menus`) also work there directly. The game must show its online connection first (about 10 s after start).

Host:
```
set coop_mapName trainer
listen
coopLaunch
```
`coopLaunch` can be given early: the game starts the mission once the partner has joined. To carry on where you stopped, replace `set coop_mapName ...` with `mw2coop_continue`. The host sends the client the start point with `coopLaunch`. To pick a checkpoint by hand, `set start <start point>` before `coopLaunch`; `set mw2coop_god 1` turns the test god mode on (the client follows the host).

Client (`8305` is port 28960 byte-swapped; the game's `connect` expects it that way):
```
mw2coop_party_join
connect <host IP> 8305
```
`mw2coop_party_join` stands in for the Steam-lobby step of a normal invite.

</details>

<details>
<summary>🗂️ <b>Files you can edit</b></summary>

Everything the mod shows or decides is in readable files in the game's `mw2coop` folder; edit one with the game closed.

- `settings.ini`: the options. The mod makes it at the first start of the game and brings it up to date at every start (new keys and comments come in, the values you changed stay; the old file is saved as `settings.ini.bak`). Every key the mod reads, with its default, is listed in [docs/settings-reference.md](docs/settings-reference.md).
- `localizedstrings\mw2coop.str` and `console.str`: the only editable source for the mod's English and Russian wording. Add or change `REFERENCE`, `LANG_ENGLISH` and `LANG_RUSSIAN` lines directly; any stock game `REFERENCE` can also be overridden. Restart the game to reload them; see [docs/localization.md](docs/localization.md) for the format and fallback rules.
- `missions.csv`: the missions (title in Discord, Spec Ops zone, lobby picture).
- `menus.menu`: the buttons and popups the mod adds to the main menu, in the `.menu` syntax of Call of Duty.
- `addresses-x86.txt`, `addresses-x64.txt`: byte signatures for finding the game's addresses in a build the mod has not seen ([docs/address-resolution.md](docs/address-resolution.md)).
- `SDL3.dll`, `SDL3-LICENSE.txt`: [SDL 3](https://libsdl.org) (zlib license), unchanged from its official release: it reads the pads that are not Xbox pads (PlayStation, Switch, 8BitDo in its own modes). Without it the mod has the Xbox pads only.

</details>

<details>
<summary>🔧 <b>Build</b></summary>

Needs [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) and a POSIX shell (Git Bash):
```
LLVM_MINGW=/path/to/llvm-mingw-ucrt-x86_64 ./build.sh release
```
`tools/make_release.sh <version> [x86]` builds the release DLL (checked for local paths) and packs `dist/mw2coop-<version>.zip` with the scripts, patches and `content/release` (`INSTALL.txt`, `settings.ini`, the firewall helper), plus its SHA-256; `x86` packs `mw2coop-<version>-x86.zip` (the older 32-bit game and the iw4x-sp client). `tools/gen_winmm_proxy.py` regenerates the export stubs from the system `winmm.dll`.

Testers: use a **copy** of the game folder, not your Steam install, and start it with `SteamAppId=10180` and `SteamGameId=10180` set (without them the Steam DRM wrapper exits and Steam starts your **real** install instead); `tools/run_test.ps1` does this and kills any `iw4sp.exe` outside the test folder.

</details>

<details>
<summary>🧪 <b>Testing</b></summary>

`tools/qa_pair.sh <scenario> [start point] [seconds] [map]` starts a host and a client copy on one PC, connects them, runs an in-game check scenario on both (`content/scripts/maps/_mw2coop_qa.gsc`; Cliffhanger's climb in `_mw2coop_climb_qa.gsc`), prints both logs and closes the copies once the scenario is done. One Steam account is enough: the QA-only command `!xuid_add` gives the second copy a different player id. `MW2COOP_GOD` sets the test god mode (on by default in QA), `MW2COOP_HOST_CMDS` runs host-only lines before `coopLaunch`. It refuses to start when the two copies differ in their scripts, patches, `missions.csv` or, for copies of the same bits, `winmm.dll` and the address file: such a pair diverges from the first frame and looks like a sync bug. `deploy.sh` puts the same content into both copies; `MW2COOP_QA_MIXED=1` runs two different versions on purpose.

Scenarios:
- **Any map:** `spawn`, `leash`, `look` (players face each other for frames), `targets` (whom the enemies fight), `buttons` (real Forward and Use on each player's machine), `introfreeze`, `rotors` (frames of every helicopter), `sights` (Estate, boneyard, airport: an aimed sight), `tour` (every start point of a level, real-input walk, triggers, frames from both screens).
- **Downs and difficulty:** `god`, `downs` (Recruit), `bledout` (the lobby's "If not revived"), `sceneskill` (a scene's threatbias and accuracy through a down and a revive), `skill` (the host's pick on both machines).
- **S.S.D.D.:** `intro`, `restart`, `end`, `resume` (`@continue`), `pickups`, `bay`.
- **Team Player:** `rkintro`, `board`, `rideend`, `turret`. **Wolverines!:** `ride`. **Takedown:** `takedown`, `takedown2`.
- **The Only Easy Day:** `oilrig`, `oilrig2`. **Cliffhanger:** `climb`, `snow`, `snowpick`.
- **No Russian:** `nrend`, `nrend2`, `cover`, `lineoffire`, `bodyview`. **Crash site / Second Sun:** `crashsite`, `dcemp`, `street`.
- **Whiskey Hotel:** `flares`, `whbreach`, `flareswap` (the flare swapped for a weapon on the floor). **Loose Ends:** `betrayal`. **Just Like Old Times:** `rappel`, `rappelview`. **Endgame:** `boat`, `boat2`, `boatcp`, `knife`, `knife2`, `knifehand` (close-ups of the partner's knife hand), `knifeframe` (the first-person rig's hold measured), `knifelook` (the knife on both bodies as the campaign gives it, `af_chase` start `wakeup`), `knifemash`, `knifehold` (the knife pull with quick presses and with a held key, map `ending`, start `pullout`).
- **Checkpoints:** `nativesave`, `cpcheck`, `cprestart`, `cpweapons`, `cpflags`, `cpwalk`, `failwalk`, `cptour`, `musicpair` (the music after a load, 64-bit). **Spec Ops:** `bbcheck` (Big Brother's gunner); `tools/qa_specops_sweep.sh` loads every operation in split screen.
- The full list is the `switch` of `_mw2coop_qa.gsc`; most split screen checks (`p2walk`, `padwalk`, `laserpad`, `predsteer`, `hidep2`, `fxhalf`...) run through `tools/qa_native.sh`.

A scenario can press a player's buttons for real: `press( player, "activate", ms )` makes that player's own machine run the key binding (`mw2coop_bind +activate`, see `src/control.c`). Real key input runs in `buttons`, `pickups`, `introfreeze`, `bay`, `look`, `flares` and the tour's walk; the older set-piece scenarios still move players by script (button holds, velocity pushes) and have not been checked with real input. Split screen: `tools/qa_native.sh [seconds] [extra [native] lines]` runs one copy with both players in it and saves frames of the window (`shot11`); `MW2COOP_LOBBY=1` goes through the menus and the lobby with simulated gamepads (`MW2COOP_PAD`), other options are in the script's header. `tools/check_patches.py` checks the patches against extracted game scripts without starting the game; `tools/gen_*_patches.py` generate the larger patches from the extracted scripts.

</details>

## 🙏 Credits

Modern Warfare 2 Enhanced (`mw2coop` inside: the folder, the scripts and the settings keep that name) stands on other people's work:

**People**

- **[VladWinner](https://github.com/VladWinner)**: developer. The speed of the single-player game, the developer console, the Russian texts and fonts, many fixes of the co-op and the split screen.
- **Thanks to everyone who sent reports!**

**The game and the projects we learned from**

- **Infinity Ward**: the game, and its own Spec Ops co-op, which the mod turns into a campaign mode.
- **[MW2 Recompiled](https://github.com/PaulCombal/mw2-recompiled)** by PaulCombal and contributors (the Xbox 360 game recompiled for PC): how the console game's split screen is built, and the ideas of the network packet guard, of making the shaders before a level starts and of the graphics options.
- **[h2-mod](https://github.com/alicealys/h2-mod)** by alicealys and contributors: the model for this mod, and the source of the Russian wording of an objective in The Hornet's Nest.
- **COD-MOD** and its campaign co-op pack (`x_coop`, author unknown): the first MW2 campaign co-op, for the old 32-bit build. We looked at how it handled each mission before building ours. The COD-MOD client is by momo5502 and contributors ([FreeTheTech101/cod-mod](https://github.com/FreeTheTech101/cod-mod)).
- **[iw4x-sp](https://git.alterware.dev/alterware/iw4x-sp)** by AlterWare: read for how the engine handles player input and asset pools (reference only; no code taken).
- **[IW4x](https://github.com/iw4x/iw4x-client)**: a reference for the console, and the multiplayer that the main menu can start.
- **[IW4-Dump-Files](https://github.com/FreeTheTech101/IW4-Dump-Files)** by FreeTheTech101: a reference for the split screen's HUD.

**Technology in the mod**

- **NVIDIA**: the [DLSS SDK](https://github.com/NVIDIA/DLSS) (NVIDIA RTX SDKs License) behind DLSS and DLAA; [RTX Remix](https://github.com/NVIDIAGameWorks/rtx-remix), whose way of following moving objects the mod uses.
- **AMD**: the [FidelityFX SDK](https://github.com/GPUOpen-LibrariesAndSDKs/FidelityFX-SDK), behind FSR 3 and the sharpening (RCAS, MIT license).
- **Intel**: [XeGTAO](https://github.com/GameTechDev/XeGTAO) (MIT license), which the ambient occlusion follows.
- **Microsoft**: Direct3D, [Direct3D 9 on 12](https://github.com/microsoft/D3D9On12) and the [shader compiler](https://github.com/microsoft/DirectXShaderCompiler).
- **[SDL](https://libsdl.org)** 3 by Sam Lantinga and contributors (zlib license): the gamepads that are not Xbox pads. Unchanged.
- **H\*-Mod fonts** by Vlad Loktionov, made for [h2-mod](https://github.com/alicealys/h2-mod): the fonts of the Russian game's new look, SIL Open Font License 1.1 (notes and license in `mw2coop\fonts`).

**Tools**

- **[Co-op Anything](https://github.com/cranebeaker/coop-anything)** by cranebeaker: the playbook and test tools this mod was built with.
- **[Claude Code](https://claude.com/claude-code)** (Anthropic): much of the code was written with it.
- [Ghidra](https://github.com/NationalSecurityAgency/ghidra) (NSA), [llvm-mingw](https://github.com/mstorsjo/llvm-mingw) (Martin Storsjö), [Capstone](https://www.capstone-engine.org/).
- **Valve**: Steam's networking, which connects the players, and the [Steamworks documentation](https://partner.steamgames.com/doc/home).

More by the same author: [Call of Duty 4: Modern Warfare Enhanced](https://github.com/stxlvn/cod4_enhanced), [Shrek 2 Enhanced](https://github.com/stxlvn/shrek2-enhanced).

## ⚖️ Legal

- **Single player only.** The mod works in the single-player game (`iw4sp.exe`, and `iw4x-sp.exe` of the iw4x-sp client) and does not touch multiplayer: in any other program its `winmm.dll` only passes the system's calls through. The main menu's Multiplayer button starts the official multiplayer or IW4x's own launcher.
- **Not a cheat.** The co-op is the game's own Spec Ops co-op, between two players who agree to play together; no anti-cheat is touched or bypassed.
- **No game code and no game files.** You need your own copy of the game. The mod finds the game's functions in the running game and changes what they do in memory; this repository is not a decompilation of it. Patch files quote short lines of the game's scripts only to say where a change goes; those lines belong to their owners and are not covered by the mod's license.
- Not affiliated with or endorsed by Activision or Infinity Ward. Call of Duty and Modern Warfare are trademarks of Activision; the banner uses the game's Steam artwork and logo as a fan work. The mod's own code is free software under the [GNU GPL, version 3 or later](LICENSE), with an additional permission to combine it with NVIDIA's DLSS and AMD's FidelityFX libraries ([NOTICE](NOTICE)); releases up to v1.7.5 are under the MIT license ([LICENSE-MIT](LICENSE-MIT)).
- If you hold rights to something here and want it changed or removed, open an issue: it will be dealt with promptly.
