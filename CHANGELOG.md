English | [简体中文](CHANGELOG.zh-CN.md) | [繁體中文](CHANGELOG.zh-TW.md) | [日本語](CHANGELOG.ja.md)

# Changelog

## 1.2.1 - 2026-12-23

### Changed
- Require Cubays 1.3.0 or later

### Added
- Show a transparent picture of your own, such as a standing character, behind the events of the Project window and the notes of the Key Editor; it stays in place while you scroll, zoom or play (Settings > Mods > Custom > Import Picture…)
- Keep several pictures and switch between them with one click, each with its own size and place; set the opacity, and switch the picture on or off for each of the two windows

## 1.2.0 - 2026-12-19

Requires Cubays 1.2.0 or later.

### Changed
- Reach Cubase only through the Cubays core colour services (`cubays.exp.color`, `cubays.exp.color_popup`, `cubays.exp.skin`) instead of its own Cubase addresses, so the mod no longer names a Cubase build itself (internal change, nothing changes for users)

## 1.0.0 - 2026-12-18

### Changed
- Require Cubays 1.0.0 or later

### Added
- Add an intro page with short demos, opened from Introduction on Settings > Mods

## 0.2.0 - 2026-12-15

Requires Cubays 0.16.3 or later.

### Added
- Preview picked colours live on selected tracks and events (Colorize / toolbar, track colour, and event colour popups) as you drag the HSV picker or enter a valid Hex value, without modifying the project palette, Edit History, or project dirty state; Cancel, Esc, clicking outside, swatch/Default clicks, selection changes, key commands such as Ctrl+S or Ctrl+Z, switching to another app, errors, or unloading restore every target to its exact previous colour, so a save or undo never acts on preview colours (Add Track keeps the New Color swatch preview)
- Throttle arrange-view list refreshes when previewing four or more targets together and flush on drag settle so track header bands and the picker stay responsive

### Fixed
- Show the true default colour instead of the previous track colour in the picker when clicking Default in Project > Colorize while its index is already Default
- Show the direct colour when opening a colour popup on a track or event that already carries a direct colour attribute
- Detach colour-popup listeners and window subclasses immediately if the mod faults, and keep the popup window subclass safe across hot reload during nested modal clicks
- Walk layout-only nodes and verify native visibility flags when hit-testing swatches in both grid and scrolled color-name list modes

## 0.1.3 - 2026-12-14

### Changed
- Update Current Color, New Color, the HSV picker, and the Hex field to match each swatch or Default button clicked while a colour popup stays open, starting edit state fresh from that colour

### Fixed
- Show white instead of yellow in the picker when the Add Track colour selector is on Default
- Refresh the Delete / Replace row when the palette slot count changes while a colour popup is open

## 0.1.2 - 2026-12-14

### Fixed
- Update the Delete / Replace row's enabled state and target slot when selecting another swatch or clicking Default while a colour popup stays open

## 0.1.1 - 2026-12-13

### Changed
- Always show the Delete / Replace row below OK / Cancel so popup height stays consistent, disabling both buttons when the current target is not a white-framed custom slot (preset slots, uncoloured targets, and Project > Colorize)

## 0.1.0 - 2026-12-13

_Initial release._
