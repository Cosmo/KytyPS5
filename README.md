# KytyPS5 for Xbox

This fork runs [KytyPS5](https://github.com/KytyPS5/KytyPS5), a free and open-source PlayStation 5 translation layer, on the **Xbox Series X** in Developer Mode, as a UWP app that also runs on Windows.

> [!IMPORTANT]
> KytyPS5 is not affiliated with Sony Interactive Entertainment or PlayStation. The project does
> not distribute games or copyrighted system software. Use only game files that you have obtained
> legally.

What the Xbox version adds:

- **An app made for the controller.** A game library with covers, game options, settings, trophies, a controller guide and a statistics overlay, laid out like the Xbox's own screens.
- **A Direct3D 12 renderer** next to upstream's Vulkan renderer. Shaders are translated with Mesa's `spirv_to_dxil`.
- **Room for big games on the console.** Game memory is committed as it is used, a swap file keeps games within the Series X's app memory limit, and texture options trade detail for memory.
- **Up to four players.** The DualSense's touchpad, motion sensors, adaptive triggers, haptic feedback, speaker and microphone are mapped to the Xbox controller and its headset.
- **Games on a USB drive or in Development Files.** Game folders and `.zar` archives play from either, and saves, patches and trophies can live there too.

## Screenshots

<p align="center">
  <strong>Library</strong><br>
  <img src="docs/screenshots/xbox-01-home.png" width="608" alt="The game library of KytyPS5 on the Xbox Series X">
</p>

<table align="center">
  <tr>
    <td align="center">
      <strong>Controller guide</strong><br>
      <img src="docs/screenshots/xbox-02-controller.png" width="300" alt="How the Xbox controller's buttons work as the DualSense's">
    </td>
    <td align="center">
      <strong>Trophies</strong><br>
      <img src="docs/screenshots/xbox-03-trophies.png" width="300" alt="A game's trophies with the details of one">
    </td>
  </tr>
  <tr>
    <td align="center">
      <strong>Settings</strong><br>
      <img src="docs/screenshots/xbox-04-settings.png" width="300" alt="The memory and texture settings with their explanation">
    </td>
    <td align="center">
      <strong>Local co-op</strong><br>
      <img src="docs/screenshots/xbox-05-local-coop.png" width="300" alt="A game with four Xbox controllers as four players">
    </td>
  </tr>
  <tr>
    <td align="center">
      <strong>Light game</strong><br>
      <img src="docs/screenshots/xbox-06-overlay.png" width="300" alt="A light game at 4K and 60 fps with the statistics overlay and the log">
    </td>
    <td align="center">
      <strong>Heavy game</strong><br>
      <img src="docs/screenshots/xbox-07-astros-playroom.png" width="300" alt="A heavy 3D game with most of its memory in the swap file">
    </td>
  </tr>
</table>

## Getting started

- [Releases](https://github.com/Cosmo/KytyPS5/releases) has builds for the Xbox Series X|S in Developer Mode, with the install steps.
- [CHANGELOG.md](CHANGELOG.md) lists what changed in each release.
- [src/uwp/README.md](src/uwp/README.md#setting-up-your-games-folder) explains how to set up your games.

Not every game that runs on a PC runs on the Xbox, and draws that the Series X cannot do, such as tessellation, are skipped.

## Development

- [XBOX_CHANGES.md](XBOX_CHANGES.md) lists every change against upstream, one commit per topic, and the known limits on the Series X.
- [src/uwp/README.md](src/uwp/README.md) explains how to build and install the app.

> [!NOTE]
> The Xbox changes always sit on top of the latest KytyPS5. When upstream changes, they are rebased onto it and put on a new branch, `xbox-on-upstream-<date>-<upstream commit>`. The newest branch is the default branch, and releases are built from it. A new branch may rewrite the Xbox commits, for example to combine them per topic; earlier branches stay as they are. To follow this fork, switch to the newest branch instead of pulling into an old one.

## KytyPS5

For everything else, such as the desktop builds, running on a PC, the project's status and contributing, see [KytyPS5's README](https://github.com/KytyPS5/KytyPS5#readme).

## License

KytyPS5 is licensed under the [GNU General Public License version 2](LICENSE)
(`GPL-2.0-only`).

This project is based on the original [Kyty](https://github.com/InoriRus/Kyty), which was released
under the MIT License. Kyty's original copyright and license notice are preserved in
[`LICENSES/Kyty-MIT.txt`](LICENSES/Kyty-MIT.txt). Third-party components remain subject to the
licenses included with those components.
