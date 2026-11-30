# Third-party notices

The wsap_term distribution bundles the components listed below. Each
component keeps its own license terms. The license texts are in this directory.

## FiraCode Nerd Font Mono

`assets/fonts/FiraCodeNerdFontMono-Regular.ttf` and
`assets/fonts/FiraCodeNerdFontMono-Bold.ttf` are Fira Code, patched with the
Nerd Fonts glyph set.

- Fira Code is Copyright 2014-2021, The Fira Code Project Authors
  (https://github.com/tonsky/FiraCode). It is licensed under the SIL Open
  Font License 1.1. See `assets/fonts/LICENSE` and `OFL-1.1.txt`.
- The Nerd Fonts patcher is Copyright 2014, Ryan L McIntyre. It is licensed
  under the MIT License. See https://github.com/ryanoasis/nerd-fonts.

## wui_tk

The `wui_tk` subproject (`https://github.com/wenekar/wui_tk`) provides the base,
platform, input, scene, font, render, UI, theme, and YASL host libraries. It is
licensed under the MIT License. See `wui_tk-MIT.txt`.

Within `wui_tk`:

- `src/font/backends/freetype/cards_font.inc` holds an Adwaita Mono subset
  (Copyright 2015-2026, Renzhi Li, derived from Iosevka), licensed under the
  SIL Open Font License 1.1 (`OFL-1.1.txt`).
- `src/font/font5x7.h` contains a public-domain 5x7 dot-matrix glyph table with
  no copyright notice and no conditions on use.
- `src/base/unicode/unicode_data.inc` holds tables generated from Unicode
  Character Database 18.0.0 data, licensed under the Unicode License V3
  (`Unicode-3.0.txt`).

## yasl

`yasl` provides desktop windows, surfaces, and input events. It is licensed
under the MIT License. See `yasl-MIT.txt`.

## accesskit-c

The `accesskit-c` subproject provides accessibility support.

- The library is licensed under MIT OR Apache-2.0. See `accesskit-c-MIT.txt` and
  `accesskit-c-APACHE-2.0.txt`.
- `LICENSE.chromium` is the BSD-3-Clause license of the Chromium code that the
  crate uses. See `accesskit-c-BSD-3-Clause-chromium.txt`.
- The build scripts are licensed under LGPL-2.1. See `accesskit-c-LGPL-2.1.txt`.
