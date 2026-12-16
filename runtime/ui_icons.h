// Button prompt images for Pokemon Legends Z-A: replaces the game's small button textures (the icon_key_* images of its
// UI layout archives) with the PC, PlayStation or Xbox ones when the texture is uploaded (runtime/vk_texture.c upload),
// and again when the style changes (prompts = auto follows the pad in use).
// The game's UI archives are packed in arc/data.trpfs, which the RomFS overlay cannot patch in parts, and every one of
// ~270 layout archives carries a byte-identical copy of each image, so the images are matched by content instead.
// tools/make_za_icons.py writes the table next to romfs-index.bin (ui-icons-<style>.bin); see ui_icons.c.
#pragma once
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The replacement bytes (same block-linear layout and size as the game's texture) for a texture of nvn_format w x h
// whose storage mem (size bytes) holds one of the game's button images, NULL for any other texture. Loads the table at
// the first call. TOTK_ICON_LOG=1 logs every small BC4/BC5 texture seen (format, size, hash, replaced or not).
// The table file name for the prompts setting: "pc", "ps" / "xbox" (PlayStation / Xbox by position, the Nintendo pad
// layout: the Switch A on the east button) or "ps-label" / "xbox-label" (by label: xbox and auto layouts), NULL when the
// setting asks for the game's own prompts. prompts = auto takes the gamepad connected now (input_prompts_resolve): the
// table loads once, at the first button texture, so the pad connected then decides until the next start.
const char *ui_icons_style_for(const char *prompts, const char *pad_layout);
int ui_icons_ready(const char *style);      // the table file of style exists next to romfs-index.bin
int ui_icons_failed(void);                  // the table at start was damaged or empty
const char *ui_icons_active(void);          // the style in effect now (NULL: the game's own; "custom": TOTK_UI_ICONS)
// The replacement bytes (same block-linear layout and size as the game's texture) for a texture of nvn_format w x h
// whose storage mem (size bytes) holds one of the game's button images in the style in effect, NULL for any other
// texture. *gen: ui_icons_generation when the texture is a button image of any table (so it is uploaded again when the
// style changes), 0 for other textures. Loads the tables at the first call. TOTK_ICON_LOG=1 logs every small BC4/BC5
// texture seen (format, size, hash, replaced or not).
const uint8_t *ui_icons_replace(int nvn_format, uint32_t w, uint32_t h, const uint8_t *mem, uint64_t size,
                                uint32_t *gen);
// Changes whenever the style in effect changes (the prompts setting, the pad layout, or with prompts = auto the pad).
// Cheap: no file or SDL access.
uint32_t ui_icons_generation(void);

#ifdef __cplusplus
}
#endif
