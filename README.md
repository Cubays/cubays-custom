# Custom

English | [简体中文](README.zh-CN.md) | [繁體中文](README.zh-TW.md) | [日本語](README.ja.md)

Intro page with short demos: <https://cubays.github.io/cubays-custom/>

Extends Cubase's colour popups with a picker, live preview and hex input, and shows your own picture behind the events.

## What it does

Custom extends Cubase's colour popups across four entry points — **Project > Colorize** (`Alt+Shift+C`) and the toolbar colour button, the **track colour** popup (track header, Channel Settings, Inspector, MixConsole), the **event colour** popup (Color tool modifier-click), and the **Add Track** colour selector — by placing Cubase's own HSV colour picker, a **Hex** input field, and **OK / Cancel** buttons beside the swatch grid or name list. The Project Logical Editor colour filter popup stays unchanged.

- **Live preview:** while **Project > Colorize**, the toolbar colour popup, **track colour**, or **event colour** is open, dragging the HSV picker or typing a valid Hex colour previews live on the target tracks and events (arrange view, track header band, MixConsole, Inspector, Channel Settings) without changing the project palette, Edit History, or project modified flag. Pressing **Cancel**, **Esc**, clicking outside, clicking a swatch or **Default**, switching selection, using a key command (such as `Ctrl+S` or `Ctrl+Z`), switching to another app, or unloading Custom restores every target to its exact previous colour, so a save or undo never acts on preview colours. **Add Track** keeps the picker's **New Color** swatch as its preview.
- **Two-way sync & swatch following:** dragging the hue bar, SV square, or editing H/S/V updates the **Hex** field; typing a valid `#RRGGBB` or `RRGGBB` updates the picker and its **New Color** swatch at once. Clicking another swatch or **Default** while a popup stays open updates **Current Color**, **New Color**, the HSV picker, and **Hex** to that colour and resets the edit state so you can tweak it and click **Replace** or **OK** directly.
- **Exact palette slots:** pressing **OK** (or **Enter** in the **Hex** field) after editing reuses an existing project palette slot matching that ARGB (or `#RRGGBB` name), or appends a new uppercase `#RRGGBB` slot and applies it through Cubase's own colour command. Pressing **OK** without editing acts as **Cancel** (no change, no Edit History entry).
- **Delete / Replace custom slots:** a **Delete / Replace** row is always shown below **OK / Cancel** so popup height stays consistent. Both buttons are enabled only when Cubase highlights a white-framed slot added after the 128 presets (**track colour**, **event colour**, and **Add Track**), and disabled (greyed out) on preset slots, uncoloured targets, and **Project > Colorize** (which draws no white frame). **Replace** updates that slot in place so every track and event using it follows; **Delete** removes the slot, resets its users to default, and shifts later slot indices. Both record into Cubase's Project Edit History (`Ctrl+Z` / `Ctrl+Shift+Z`).
- **Native data:** colours are stored in Cubase's project colour set (`.cpr`), so projects keep the same colours with the mod disabled or opened without Cubays.

**A picture behind the events:** import a transparent picture, such as a standing character, and it stands at the lower right of the **Project window** and the **Key Editor**: behind events and notes, in front of the background and the grid. It stays where it is while you scroll, zoom or play, never takes a click, and is on the screen only: nothing of it is saved in the project. Keep several pictures and switch between them with one click; each remembers its size and place.

## Install

Requirements: **Cubase 16.0.10** (licensed copy; Cubays and Custom are not affiliated with Steinberg) and **Cubays 1.3.0** or later.

1. Open Cubase **Settings > Mods** (or the Lower Zone **Mods** tab) and click **Install .zip**, then pick `custom-1.2.1.zip`.
2. Or unpack the `custom` folder into `%APPDATA%\Cubays\mods\custom\`.

Custom installs no inline hooks, so enabling, disabling, or updating it hot-reloads without restarting Cubase.

## Usage

- **Pick or type a colour:** open any of the four colour popups, drag the picker or enter `#RRGGBB` / `RRGGBB` in **Hex**, then click **OK** (or press **Enter** in **Hex**). Clicking another swatch or **Default** on the left applies it as in stock Cubase and syncs the picker and **Hex** to that colour; clicking **OK** without further edits, **Cancel**, **Esc**, or outside leaves colours unchanged.
- **Replace a custom slot:** open the **track colour**, **event colour**, or **Add Track** colour popup on a target using an added slot (or click an added slot index 128 or higher while open, marked by Cubase's white frame), adjust the synced colour in the picker or **Hex**, and click **Replace**. Undo with `Ctrl+Z`.
- **Delete a custom slot:** open the **track colour**, **event colour**, or **Add Track** colour popup on a target using an added slot (marked by Cubase's white frame) and click **Delete**. Undo with `Ctrl+Z`.
- **Show a picture:** open **Settings > Mods**, expand Custom and click **Import Picture…**. Custom keeps a copy in `%APPDATA%\Cubays\custom\figures`, so the original may be moved or deleted.
- **Switch, move, resize:** click another one under **Picture**; **Size**, **Right margin** and **Bottom margin** are those of the chosen picture.
- **Remove a picture:** choose it and click **Remove Picture…**. Only Custom's copy is deleted; Custom does not touch the file you imported.

## Settings

In **Settings > Mods**, under Custom:

| Setting | Default | Effect |
|---|---|---|
| Show in Project window | on | shows the chosen picture behind the events |
| Show in Key Editor | on | shows it behind the notes, in the Lower Zone and in its own window |
| Opacity | 50 % | for all pictures |
| Size | 80 % | height of the chosen picture, as a share of the visible area |
| Right margin | 0 % | 0 = at the right edge, 100 = at the left edge |
| Bottom margin | 0 % | 0 = at the bottom, 100 = at the top |
| Picture | the first one | which picture is shown |

Nothing is shown until a picture is imported.

## Limits

- Live preview uses Cubase's per-target direct colour attribute during the drag; Chord tracks (and Time Scale tracks) ignore that attribute in Cubase and stay in their default colour while dragging, then apply normally on **OK**.
- A preview shows only while you work in the popup: after a click elsewhere, a key command or a switch to another app, a change made in the popup (for example with the mouse wheel) previews again only after you click or type in the popup. **OK** applies it either way.
- Live preview runs in the active project only; a colour popup opened in the window of an inactive project applies on **OK** as usual but does not preview.
- A Cubase auto-save that runs while a preview shows (for example with **Project > Colorize** left open after a drag) can write the preview colours into its backup file; the project file itself is saved only after the preview is restored.
- When previewing four or more tracks or events at once, arrange-view list refreshes are throttled during the drag (and flushed when the drag pauses) so the picker and track header bands stay responsive.
- Dragging the picker uses Cubase's integer HSV model (`H 0..359`, `S/V 0..100`); type in **Hex** for exact 8-bit RGB values.
- Only `#RRGGBB` and `RRGGBB` hex formats are accepted (`#RGB` and `#AARRGGBB` are rejected).
- Appending a new slot via **OK** is not undoable (matching Cubase's own `+` button in Settings > Project Colors Setup); undoing the apply leaves the slot in the project palette.
- Switching or resetting the palette preset in Cubase remaps only slots present when the project opened; slots appended in the same session reset to default colour (Cubase's behaviour).
- If Cubase's Settings project colour-set page controller cannot be reached, Custom still reuses existing slots but refuses to append or delete new slots to keep Settings safe.
- Disabling or hot-reloading Custom revokes its callbacks on existing Edit History steps; undoing a prior **Delete** afterwards still undoes Cubase's track/event index remap without re-inserting the removed palette slot, so affected colours may shift (no crash).
- Opening **Project > Colorize** (or the toolbar colour button) raises the internal `colorIndex` upper bound on Cubase's cached popup controller to match the live palette size; it stays raised after the popup closes (display-only, harmless).
- Pictures can be PNG or WebP; of an animated one the first frame is shown. All its frames are read all the same, so a long animation can be refused as too large although it is within 8192 x 8192 pixels and 128 MB. WebP needs *WebP Image Extensions* from the Microsoft Store on some installations of Windows 10.
- An open In-Place Editor covers the picture; at a display scale of 125 % a thin line of it can show there.
- A picture is not shown in the other MIDI editors and the overview above the notes. With the track list divided, both parts show it.
- While you scroll, Cubase paints the events in front of the picture again at every step. A large picture over many events makes scrolling less smooth; a smaller **Size** helps.
- Two pictures whose file names differ only in the extension (`a.png`, `a.webp`) have the same name in the list.
- Importing a file again makes a second copy if its name is longer than 80 characters, or if it was stored under a numbered name because another picture had the same one.
- At a display scale of 125 % or 175 % the picture can shift by 1 to 2 pixels when you scroll to the very start of the project. At scales such as 115 % scrolling with a large picture is less smooth.
- Uninstalling Custom leaves the imported pictures in `%APPDATA%\Cubays\custom\figures`.
- Standalone colour pickers, Settings > Project Colors Setup, Logical Editor colour filter, and Score / SoundSlot / Note Expression colour sets are not modified.

If one of these gets in your way, [open an issue](https://github.com/Cubays/cubays-custom/issues). Fixes are welcome as a pull request; the [contribution guide](https://github.com/Cubays/cubays/blob/main/CONTRIBUTING.md) says what to send.

## Changelog

See [CHANGELOG.md](CHANGELOG.md).

## Building

Not affiliated with Steinberg. A licensed Cubase is required, and so is Cubays (the mod loader); this repository
contains neither, it builds only the mod. Cubays never touches Cubase's licensing.

Needs Windows x64, Visual Studio 2022 with the C++ workload (MSVC x64) and CMake 3.21 or newer. In an "x64 Native
Tools" prompt (or any shell where `cl` and `nmake` work):

```
cmake -S . -B build -G "NMake Makefiles" -DCMAKE_BUILD_TYPE=RelWithDebInfo
cmake --build build
```

The staged mod folder (`mod.json`, `custom.dll`, `CHANGELOG.md`, `CHANGELOG.zh-CN.md`) and `custom-1.2.1.zip` come out in `dist\`. To install, copy
`dist\custom` to `%APPDATA%\Cubays\mods\custom`, or use Cubays' "Install .zip". The mod is built against the Cubays mod
SDK in `sdk/` (MIT); `sdk/CUBAYS_VERSION` names the Cubays version that copy came from. The guide for mod authors is `sdk/docs/MODS.md` (task index: `sdk/docs/API-INDEX.md`).
