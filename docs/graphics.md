# Inline graphics

`wsap_term` displays SIXEL and direct Kitty graphics in the terminal grid on the CPU and GPU renderers.

| Protocol | Example |
|---|---|
| SIXEL | `chafa -f sixels image.png` |
| Kitty | `kitten icat --transfer-mode=stream image.png` |
| Kitty with Chafa | `chafa -f kitty image.png` |

SIXEL supports RGB and HLS palettes, transparency, repeats, pixel aspect ratios, and the xterm display and cursor modes. Kitty accepts inline RGB, RGBA, and PNG images, including chunked and zlib-compressed transfers; Kitty stores images by ID or number, places, replaces, and deletes images, and plays transmitted frame animations.

| Kitty feature | Limit |
|---|---|
| Frames per image | 64 |
| Frame data | Full frames only; composition modes rejected |
| Local file or shared-memory transfer | Unsupported |
| Unicode placeholders | Unsupported |

Images move into scrollback history with their rows and render when scrolled into view. Resize preserves placements on rows that retain their boundaries; reflow can discard bands on rows that split or join. Erasing text cells erases the overlapping portion of any image, and writing characters over SIXEL cells erases the overwritten portion of the SIXEL image. The alternate screen maintains a separate image set. Tab thumbnails omit inline images.

| Kitty z-index | Draw layer |
|---|---|
| Zero or greater | Over text |
| Negative | Behind text, over cell backgrounds |
| Less than −1,073,741,824 | Behind text and non-default cell backgrounds |

| Storage limit per terminal | Value |
|---|---|
| Decoded image data | 64 MiB |
| Stored images | 256 |
| Placements | 256 |

When adding an image would exceed the storage quota, `wsap_term` discards older images, starting with unplaced images. Individual image and transfer limits are documented in the [core API](../subprojects/term/docs/api.md#graphics).
