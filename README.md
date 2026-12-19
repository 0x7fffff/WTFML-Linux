<p align="center"><b>English</b> | <a href="README.zh-CN.md">简体中文</a></p>

<p align="center">
  <img src="assets/readme/hero.webp" alt="WTFML · Wonderful Tremendous Fantastic Minecraft Launcher" width="100%">
</p>

<p align="center">An elegant, easy-to-use, all-in-one, modern Minecraft launcher.</p>

<p align="center">
  <a href="https://github.com/0x7fffff/WTFML-Linux/releases"><img src="assets/readme/download-en.svg" alt="Download" height="48"></a>
</p>

Ubuntu 24.04 x86-64 preview. Download the AppImage, mark it executable and run it. If FUSE is unavailable, launch with `--appimage-extract-and-run`. This Linux port is based on [WTFML](https://github.com/Hyperlands/WTFML).

<p align="center">
  <a href="LICENSE"><img src="https://img.shields.io/badge/license-GPL--3.0-blue" alt="License: GPL-3.0"></a>
  <a href="https://hyperlands.github.io/wtfml/en/"><img src="https://img.shields.io/badge/Website-hyperlands.github.io%2Fwtfml-6C68BC" alt="Website"></a>
  <a href="https://discord.gg/FUWDcnDGVp"><img src="https://img.shields.io/badge/Discord-5865F2?logo=discord&amp;logoColor=white" alt="Discord"></a>
  <a href="https://x.com/WTFML_mc"><img src="https://img.shields.io/badge/@WTFML__mc-000000?logo=x&amp;logoColor=white" alt="X: @WTFML_mc"></a>
  <a href="https://www.youtube.com/@WTFML-mc"><img src="https://img.shields.io/badge/YouTube-FF0000?logo=youtube&amp;logoColor=white" alt="YouTube"></a>
</p>

<br>

## <img src="assets/readme/h-home-en.svg" alt="Home" height="40">

<p align="center">
  <img src="assets/readme/shot-home-en.webp" alt="Home page: greeting, quote of the day, current instance and Play button" width="100%">
</p>

## <img src="assets/readme/h-features-en.svg" alt="Features" height="40">

- **All in one** — Vanilla, Fabric, Quilt, Forge and NeoForge, plus Paper, Purpur and Spigot servers.
- **Accounts** — Microsoft, offline, or third-party accounts from a Yggdrasil authentication server such as LittleSkin; keep several and switch freely. Microsoft accounts can also change skins and capes.
- **Modpacks** — Import ZIP, mrpack, CurseForge or MultiMC / Prism instances; RAR and 7z too with 7-Zip.
- **Instances** — Group and favorite; mods, resource packs, shaders, data packs, worlds and servers in one place. Update mods one by one, or copy or move them to another instance.
- **Safe upgrades** — Move to a new game version as a copy, or in place behind a verified full snapshot you can roll back to.
- **Fast downloads** — Concurrent, resumable, speed limit and proxy; existing files verified and reused.
- **Java** — Finds installed Java or fetches one from Adoptium.
- **Servers** — Console, `server.properties` editor, whitelist / ops / bans, importing or creating worlds, backups.
- **Toolbox** — Enchanting order, coordinates, beacons, brewing, banners, colored text, server ping and more.
- **Agent** — Connect an OpenAI-compatible model, local ones included, to read logs, diagnose crashes, and find and install mods. Every change is backed up first; three permission tiers, Ask every time, Auto-approve and Full access, decide which steps need your approval. You can paste or drop images and long text into the composer; the model service is your own.
- **HUD** — A compact window that is just an input bar: pick an instance, launch, or ask the agent. One sentence is enough for the agent to install a game and start it.
- **Looks** — Three scenic themes over frosted glass; your own background and accent color.

<details>
<summary><b>More screenshots</b></summary>

<br>

<table>
  <tr>
    <td width="50%"><img src="assets/readme/shot-library-en.webp" alt="Library page"><br><sub>Library — instances and groups</sub></td>
    <td width="50%"><img src="assets/readme/shot-download-en.webp" alt="Download page"><br><sub>Download — game versions and loaders</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="assets/readme/shot-settings-en.webp" alt="Settings page"><br><sub>Settings — changes save as you go</sub></td>
    <td width="50%"><img src="assets/readme/shot-toolbox-en.webp" alt="Toolbox"><br><sub>Toolbox — tools for play, plus game settings</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="assets/readme/shot-agent-en.webp" alt="Agent page"><br><sub>Agent — chat about the current instance</sub></td>
    <td width="50%"><img src="assets/readme/themes-en.webp" alt="The home page in all three themes"><br><sub>Themes — the same home page in all three</sub></td>
  </tr>
  <tr>
    <td width="50%"><img src="assets/readme/shot-hud-en.webp" alt="HUD: confirming an install by the agent"><br><sub>HUD — install and start a game in one sentence</sub></td>
    <td width="50%"><img src="assets/readme/shot-account-en.webp" alt="Accounts and skins page"><br><sub>Accounts — Microsoft, third-party and offline</sub></td>
  </tr>
</table>

</details>

<details>
<summary><b>FAQ</b></summary>

<br>

**Where is my data stored?**

Game files stay in the game folder you selected (default: `~/.local/share/WTFML/.minecraft`). The launcher keeps its logs, downloaded Java, skin cache, task history, download recovery records, instance groups and favorites, recent launches, and update ignore/pin records in `~/.local/share/WTFML`; per-game launcher settings, presets, caches, backups and transaction records are in `<game folder>/versions/.wtfml/`. The full path list is in [docs/dev/DATA_PATHS.md](docs/dev/DATA_PATHS.md). The launcher's own settings and account list follow `XDG_CONFIG_HOME` and default to `~/.config/WTFML`; sign-in tokens go into the system keyring, which must be unlocked.

**Where is the log?**

`~/.local/share/WTFML/logs/wtfml.log`, rewritten on every start. The game's own output stays in the instance's `logs/` and a separate log window, not this file.

**Can I open two windows?**

One launcher window per game folder at a time; a second one is refused before it opens. A different game folder works fine.

**Where are agent conversations stored?**

On Linux, agent data is under `WTFML/agent` in the XDG data directory. Conversation text can be encrypted with a key protected by the system keyring.

</details>

## <img src="assets/readme/h-contributing-en.svg" alt="Contributing" height="40">

Issues and pull requests are welcome. When reporting a problem, attaching `WTFML/logs/wtfml.log` saves a lot of back-and-forth. The developer docs are written in Chinese.

- Building, running and source layout: [docs/dev/BUILDING.md](docs/dev/BUILDING.md)
- Running the tests: [docs/dev/TESTING.md](docs/dev/TESTING.md)
- Release notes (Chinese and English) and Discord updates: [docs/dev/RELEASE_NOTES.md](docs/dev/RELEASE_NOTES.md)
- Documentation index: [docs/README.md](docs/README.md)
- Repository rules (layout, docs, commits): [AGENTS.md](AGENTS.md)

## <img src="assets/readme/h-contributors-en.svg" alt="Contributors" height="40">

<a href="https://github.com/Hyperlands/WTFML/graphs/contributors"><img src="https://contrib.rocks/image?repo=Hyperlands/WTFML" alt="Contributors"></a>

## <img src="assets/readme/h-license-en.svg" alt="License" height="40">

WTFML is released under the [GNU GPL v3](LICENSE). Dancing Script and LXGW WenKai, used in the interface, are under the SIL Open Font License. The theme landscapes come from Wikimedia Commons; authors and licenses are listed in [assets/scenes/README.md](assets/scenes/README.md).
