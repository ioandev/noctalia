![Noctalia, wide awake. Every machine by its name. Any size, any color, one click. And windows you can pick up.](docs/before-and-after/images/00-hero.webp)

# Ioan's Noctalia

**Pick up a window and put it on another workspace. See every virtual machine by its name. Change the size and the color of the bar on the bar.**

[Noctalia](https://github.com/noctalia-dev/noctalia) is a wonderful desktop shell for Wayland. This fork follows it closely and adds what its settings can't do. Nothing looks different until you turn it on.

### [👀 See it before and after →](docs/before-and-after/README.md)

[![Before, an icon on the taskbar stays where it is. After, you drag it to another workspace, and the others make room.](docs/before-and-after/images/02-drag.webp)](docs/before-and-after/README.md)

### [Install it →](docs/before-and-after/README.md#stay-up-late)

## Everything that changed

### Your windows

|                               | Noctalia                                                  | Ioan's Noctalia                                                                                                                                                        |
| ----------------------------- | --------------------------------------------------------- | ---------------------------------------------------------------------------------------------------------------------------------------------------------------------- |
| Dragging an icon              | Puts pinned apps in order                                 | Also **moves the window**: to another place, another workspace, a new one in between, or **another screen**. You stay where you are \*                                 |
| Which windows a taskbar shows | All of them, one workspace, or all but some workspaces    | You choose by app and title, so your virtual machines can have **a card of their own**                                                                                 |
| Titles                        | The whole title, when windows aren't grouped by workspace | Also just the part you need, such as the name of the machine. Right-click to call it something else                                                                    |
| An app that won't close       | Close                                                     | Close. The second time, it offers to **kill it** \*                                                                                                                    |
| Virtual machines              | –                                                         | A **+** that lists the ones without a window, starts the one you pick, and opens it. It uses `virsh` and [a program of your choice](docs/user/bar/widgets/taskbar.mdx) |

### Your workspaces

|                          | Noctalia                             | Ioan's Noctalia                                                          |
| ------------------------ | ------------------------------------ | ------------------------------------------------------------------------ |
| Names                    | Shows the ones your compositor knows | **Right-click a number** and type one \*                                 |
| Removing one you named   | A command in a terminal              | The bin next to its name. Its windows move to the workspace beside it \* |
| Their order              | A shortcut, for the one you're on    | **Drag one by its name or number**, and its windows come along \*        |
| The one you're on        | Has a border in another color        | Or stands on a tile that slides along when you switch                    |
| The ones you're not on   | Show the same as the one you're on   | Can fade, or shrink to dots or a number                                  |
| The size of their labels | Follows the bar                      | Follows the bar, or your own                                             |

### The bar

|                  | Noctalia                                                      | Ioan's Noctalia                                                                      |
| ---------------- | ------------------------------------------------------------- | ------------------------------------------------------------------------------------ |
| Size             | Height, content, corners, and gaps, each with its own setting | The same, or **one slider on the bar** for all of them                               |
| Background color | From the theme                                                | From the theme, or **any color**, from a palette on the bar. The text stays readable |
| Separate cards   | You can build them from capsule groups                        | One setting, in the middle or spread out                                             |
| Song and artist  | On one line                                                   | On one line or two                                                                   |
| Clock            | One size for all lines                                        | The same, or a large first line                                                      |

### The rest of the screen

|                          | Noctalia                    | Ioan's Noctalia                                                                                                       |
| ------------------------ | --------------------------- | --------------------------------------------------------------------------------------------------------------------- |
| Clock on the lock screen | A widget you place yourself | The same, or one switch for a large one that fits every screen                                                        |
| A frame around it        | –                           | With the bar growing out of it, your workspaces along an edge, and a light that goes around when a notification comes |
| Scripts                  | –                           | `noctalia msg frame-pulse` and `frame-progress`: your build is done, and the frame tells you                          |

\* On [niri](https://github.com/YaLTeR/niri).

### What you give up

- There's no package. You build it yourself, and again when you want an update.
- The new parts are only in English so far.
- Dragging, naming, and killing only work on niri. Killing doesn't work for X11 apps.
- Updates from Noctalia arrive when I merge them. If you want them first, or anything above isn't for you, [the original](https://github.com/noctalia-dev/noctalia) is excellent.

---

What follows is the README of Noctalia itself.

<p align="center">
  <img src="https://assets.noctalia.dev/noctalia-logo.svg?v=2" alt="Noctalia Logo" style="width: 192px" />
</p>

<p align="center">
  <a href="https://docs.noctalia.dev/noctalia/getting-started/installation/">
    <img
      src="https://img.shields.io/badge/Install_Noctalia-FFF59B?style=for-the-badge&labelColor=FFF59B"
      alt="Install Noctalia"
      style="height: 50px"
    />
  </a>
</p>

<p><br/></p>

<p align="center">
  <a href="https://github.com/noctalia-dev/noctalia/commits">
    <img src="https://img.shields.io/github/last-commit/noctalia-dev/noctalia?style=for-the-badge&labelColor=FFF59B&color=FFF59B&logo=git&logoColor=070722&label=commit" alt="Last commit" />
  </a>
  <a href="https://github.com/noctalia-dev/noctalia/stargazers">
    <img src="https://img.shields.io/github/stars/noctalia-dev/noctalia?style=for-the-badge&labelColor=FFF59B&color=FFF59B&logo=github&logoColor=070722" alt="GitHub stars" />
  </a>
  <a href="https://docs.noctalia.dev">
    <img src="https://img.shields.io/badge/docs-FFF59B?style=for-the-badge&logo=gitbook&logoColor=070722&labelColor=FFF59B" alt="Documentation" />
  </a>
  <a href="https://discord.noctalia.dev">
    <img src="https://img.shields.io/badge/discord-FFF59B?style=for-the-badge&labelColor=FFF59B&logo=discord&logoColor=070722" alt="Discord" />
  </a>
</p>

# Noctalia

Noctalia is a native Wayland desktop shell for people who want a polished, configurable Linux desktop without stitching together a separate bar, launcher, notification daemon, lock screen, wallpaper tool, and settings UI.

It provides the shell layer around your compositor: bars, widgets, dock, launcher, control center, notifications, wallpaper, lock screen, session actions, clipboard history, OSDs, tray integration, and desktop widgets. The project is built directly on Wayland and OpenGL ES with no Qt or GTK dependency, so the UI, rendering, configuration, and IPC model are designed as one cohesive shell instead of a collection of unrelated panels and scripts.

## Why Noctalia?

Most Wayland setups leave the desktop shell to a stack of small tools: one bar, another launcher, another notification daemon, a lock screen, a wallpaper daemon, scripts for session actions, and separate config formats for each piece. That can be flexible, but it also makes a complete desktop feel fragile and hard to keep visually consistent.

Noctalia solves that by providing one configurable shell layer that owns the common desktop surfaces and services while still fitting into compositor-driven Wayland workflows. It is meant for users who want the control of a custom desktop environment with fewer moving parts and a consistent UI.

To understand the values and philosophy guiding the project, read our [ethos](https://noctalia.dev/ethos).

## What It Includes

- Multi-monitor bars with configurable widgets, taskbar, workspaces, system tray, media, network, battery, brightness, weather, clipboard, and custom script-backed widgets.
- Dock, launcher, control center, notification toasts/history, wallpaper picker, OSD overlays, lock screen, session panel, and desktop widgets.
- TOML configuration with hot reload, GUI-managed overrides, theme/palette support, template application, and IPC for runtime control.
- Direct Wayland integration for layer-shell, session lock, idle behavior, clipboard, foreign toplevels, workspaces, fractional scaling, and compositor-specific workspace backends where needed.

## Wayland Compositor Support

Noctalia supports Wayland compositors that provide the layer-shell protocols it needs for shell surfaces. Workspace integration works through compositor-native backends where needed, or through `ext-workspace-v1` on compositors that implement it.

Current compositor integrations include Niri, Hyprland, Sway, Scroll, Mango, Labwc, dwl, and other compatible Wayland compositors. Other compositors may run Noctalia but can have reduced workspace, window, output, or session-action integration depending on the protocols and IPC they expose.

## Scope

Noctalia is a desktop shell, not a full desktop environment. It provides the visual and service layer around your Wayland compositor; window management, compositor configuration, and standalone desktop applications belong elsewhere, and non-essential features live in plugins. See [SCOPE.md](SCOPE.md) for what the project takes on and declines.

## Build from source

Source dependencies, distro-specific package commands, build modes, and install layouts live in [BUILDING.md](BUILDING.md).

## Configuration

A ready-to-use starting config with all defaults is at [example.toml](example.toml). The full configuration reference lives in the [documentation site](https://docs.noctalia.dev/noctalia/). The source MDX files are in [`docs/user/`](docs/user/); sync them to a local docs checkout with `tools/sync-docs.sh`.

## Contributing

Developer notes, code style, contribution rules, testing, project layout, and debugging commands live in [CONTRIBUTING.md](CONTRIBUTING.md). The architecture and its invariants are described in [ARCHITECTURE.md](ARCHITECTURE.md).

See [MAINTAINERS.md](MAINTAINERS.md) for trusted release signers and the signature policy.

Bug reports, fixes, documentation updates, themes, and configuration examples are welcome. Questions and help requests go to the [issue tracker](https://github.com/noctalia-dev/noctalia-shell/issues) too; [Discord](https://discord.noctalia.dev) is for community chat, not support.

## Credits

Thank you to the [contributors](https://github.com/noctalia-dev/noctalia/graphs/contributors) and community members who test Noctalia, report issues, share configurations, and help shape the project.

## Donations

Donations are appreciated but completely optional.

<p>
  <a href="https://www.buymeacoffee.com/noctalia">
    <img src="https://img.shields.io/badge/Buy_Me_a_Coffee-FFF59B?style=for-the-badge&logo=buymeacoffee&logoColor=070722&labelColor=FFF59B" alt="Buy Me a Coffee">
  </a>
  <a href="https://ko-fi.com/noctaliadev">
    <img src="https://img.shields.io/badge/Ko--fi-FFF59B?style=for-the-badge&logo=kofi&logoColor=070722&labelColor=FFF59B" alt="Ko-fi">
  </a>
</p>

## License

MIT License. See [LICENSE](LICENSE) for details.

## Packaging

Distro packaging notes (description, deps, install layout, Meson options) live in [PACKAGING.md](PACKAGING.md).

## Star History

<p align="center">
  <a href="https://noctalia.dev/shell">
    <img src="https://api.noctalia.dev/stars-animated/noctalia" alt="Star History" />
  </a>
</p>
