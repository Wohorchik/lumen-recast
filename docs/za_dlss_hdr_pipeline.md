# Z-A pass chain with DLSS Balanced, and what a full-size HDR input to the tonemap needs

Stage A of the "HDR input for DLSS" task: diagnosis only, no change to game behaviour. Built from `origin/master` 88b6c67 plus
one diagnostic change (see the end). Scene frame 3000 of the standard route, `TOTK_DLSS=balanced TOTK_DLAA=1 TOTK_HDR=0`
(the game's HDR output off), 1920x1080 output, scene rectangle 1112x624 (0.579 x 0.578 of the targets).

## Short answer

* In Balanced, DLSS gets the **tonemapped, not yet anti-aliased LDR RGBA8** picture (the tonemap's target, pass 0068, rectangle
  1112x624), at the game's upscale draw (pass 0070, fragment shader `b297d676851e9465`, skipped, DLSS writes its picture into the same
  target). In DLAA the input is the HDR light target R11G11B10F.
* The HDR picture that would be the DLSS input is the output of the bloom composite, pass 0065 (R11G11B10F, 1920x1080 image, content in
  the top-left 1112x624 rectangle, 3.6 % of the rectangle's pixels have a channel above 1.0, maximum 3.9). The tonemap does **not**
  sample the bloom itself: the bloom is already in that image.
* **A full-size DLSS output can be fed to the game's tonemap and AA shaders without editing either shader**, but not by swapping the
  texture alone. Both shaders map the sampling position into the top-left rectangle through the UBO `c3[1].xy`, and both draws run with
  a 1112x624 viewport and scissor. For the tonemap draw (0068) three things have to change, all of them data, none of them code: its
  slot 0 texture (the DLSS output image), its viewport and scissor (1920x1080) and `c3[1].xy` (1.0, 1.0). The AA draw (0069) is not
  needed: with the upscale draw skipped nothing reads its output (see below). Details and risks in the last section.

## Pass chain, frame 3000 (Balanced)

Serial is `ex->pass_serial` (`TOTK_DLAA_SEQFRAME=3000` log); dump numbers count compute dispatches as well. The mapping serial = 186447 +
dump number - dispatches before it holds for this frame; the serials move from run to run, the order does not. Viewport and scissor are
those of the first draw of the pass. Formats are VkFormat numbers (37 R8G8B8A8_UNORM, 43 R8G8B8A8_SRGB, 64 A2B10G10R10_UNORM, 97
R16G16B16A16_SFLOAT, 109 R32G32B32A32_SFLOAT, 122 B10G11R11_UFLOAT, 130 D32_SFLOAT_S8_UINT). All textures listed are sampled by the
fragment stage. Pass 0070's draw was skipped by DLSS before it reached the dump, so its row has no content; that it is the game's upscale draw
(fragment shader `b297d676851e9465`, reads T2, writes T1) comes from `vk_dlaa.c` (`ZA_UPSCALE_FS`) and the 2026-12-12 measurement, not
from this dump.

Key passes of the end of the frame:

* 0065 bloom composite: reads the scene HDR (0x92640e400, written by 0006/0026/0027/0030/0033/0034/0041, the last one 0041) and two 480x270 bloom
  images (0x9200c5c00, end of the bloom chain 0062/0064; 0x9204eb400, written by 0036, 0038, 0040), writes R11G11B10F 1920x1080
  (0x928e4e400). Viewport 1920x1080, scissor 1112x624.
* 0066 exposure: 1x1 RGBA32F (0.0046 in this frame), reads a 7x4 luminance image and its own previous value (slot 1 is the same address,
  0x920024200). Nothing else in the frame samples that 1x1 (grep of `passes.txt`): the tonemap does not, so the exposure is a
  temporal feedback value whose consumer is not in 0065..0072 (not found here).
* 0067 colour-grade LUT 32x32x32, A2B10G10R10.
* 0068 tonemap (T1 = 0x91ea8a200, RGBA8 1920x1080): reads 0065's output and the LUT only. Viewport and scissor 1112x624.
* 0069 AA (T2 = 0x91e21a200): reads T1 only. Viewport and scissor 1112x624. In Balanced its output is unused: 0071 samples T1
  (tex 355 at 0x91ea8a200), and nothing reads T2 once 0070's draw is skipped.
* 0070 the game's upscale draw: reads T2, writes T1 over the whole 1920x1080. Skipped; DLSS reads T1 (the tonemap's picture, before
  AA) as input and writes the full-size picture into T1.
* 0071 (`b677a4f5dfe2048c`, reads T1, writes the HUD target 0x92a187000): texel fetches with weights 0.25 / -0.1875, which looks like a
  sharpen. It reads `c16[4].y` (0.00142) and `c16[5].zw` (as integers 1919 and 1079: the size minus one), `c1[0].xy`, nothing from `c3`. The 0x60-byte
  block `c16` (0x93a0ac900) also holds, in `c16[0..3]`, (0.579167, 0.577778, -0.2104, -0.2111) / (1/1920, 1/1080, ...) /
  ..., which has the layout of the FSR 1 EASU constants (scale, 0.5 * scale - 0.5, 1/size, 2/size, 4/size); this shader does not read
  them, so they belong to the skipped 0070 draw (inferred, that draw is not in the dump). Only a smaller scene has this pass: the DLAA
  frame has none (its HUD pass follows the AA pass). So the game **does** have a sharpening pass in the scaled modes, which stays after
  DLSS; the task text's "no game sharpen pass" holds for DLAA only.
* 0072 HUD: 84 draws into 0x92a187000.

DLAA, for comparison (run 3): 0062 bloom composite (1920x1080 viewport and scissor), 0063 exposure, 0064 LUT, 0065 tonemap, 0066 AA,
0067 HUD. Same shaders `39d27ff460436dff`, `28957f0e74123d06`, `93235814e34cbb2c`.

### Full table (run 1)

| dump # | serial | draws | targets | fragment shader (hash) | viewport / scissor (first draw) | sampled textures |
|---|---|---|---|---|---|---|
| 0000 | 186447 | 83 | t0 rgba8(37) 1920x1080 | 0000000000000000 | 1920x1080 / 1920x1080 |  |
| 0001 | 186448 | 1 | t0 r16f(76) 64x64 | 6c4459fae81de663 | 64x64 / 64x64 |  |
| 0002 | - | compute cs | 9740b0c6b43a5283 |  |  |  |
| 0003 | 186449 | 224 | t1 r8ui(13) 1024x1024; td d32f(126) 1024x1024 | 2373ac37d5c3b31f, e96f291bce1a56b4 | 1024x1024 / 1024x1024 | s0 vk146 64x64; s0 vk146 64x32; s0 vk146 64x64; s0 vk146 32x32 |
| 0004 | 186450 | 231 | t1 r8ui(13) 1024x1024; td d32f(126) 1024x1024 | 2373ac37d5c3b31f, e96f291bce1a56b4 | 1024x1024 / 1024x1024 | s0 vk146 64x64; s0 vk146 64x32; s0 vk146 64x64; s0 vk146 32x32 |
| 0005 | - | compute cs | c80f4960876dfb26 |  |  |  |
| 0006 | 186451 | 0 | t0 r11g11b10f(122) 1920x1080; td d32fs8(130) 1920x1080 |  |  |  |
| 0007 | 186452 | 48 | td d32fs8(130) 1920x1080 | 7e501cb0d42fbb9a | 1112x624 / 1112x624 |  |
| 0008 | 186453 | 1 | td d32fs8(130) 960x540 | 7d6154b9c9bbea6f | 557x313 / 557x313 | s17 d32fs8 1920x1080 |
| 0009 | 186454 | 1 | td d32fs8(130) 480x270 | 7d6154b9c9bbea6f | 279x157 / 279x157 | s17 d32fs8 1920x1080 |
| 0010 | 186455 | 1 | td d32fs8(130) 240x135 | 7d6154b9c9bbea6f | 140x79 / 140x79 | s17 d32fs8 1920x1080 |
| 0011 | 186456 | 1 | td d32fs8(130) 120x67 | 7d6154b9c9bbea6f | 70x40 / 70x40 | s17 d32fs8 1920x1080 |
| 0012 | 186457 | 1 | td d32fs8(130) 60x33 | 7d6154b9c9bbea6f | 35x20 / 35x20 | s17 d32fs8 1920x1080 |
| 0013 | 186458 | 1 | td d32fs8(130) 30x16 | 7d6154b9c9bbea6f | 18x10 / 18x10 | s17 d32fs8 1920x1080 |
| 0014 | 186459 | 1 | td d32fs8(130) 15x8 | 7d6154b9c9bbea6f | 9x5 / 9x5 | s17 d32fs8 1920x1080 |
| 0015 | 186460 | 1 | td d32fs8(130) 7x4 | 7d6154b9c9bbea6f | 5x3 / 5x3 | s17 d32fs8 1920x1080 |
| 0016 | 186461 | 1 | td d32fs8(130) 3x2 | 7d6154b9c9bbea6f | 3x2 / 3x2 | s17 d32fs8 1920x1080 |
| 0017 | 186462 | 1 | td d32fs8(130) 1x1 | 7d6154b9c9bbea6f | 2x1 / 2x1 | s17 d32fs8 1920x1080 |
| 0018 | 186463 | 212 | td d32fs8(130) 480x270 | 561438a91df39bd3 | 278x156 / 1112x624 |  |
| 0019 | - | compute cs | 5b4924bb259a9c2b |  |  |  |
| 0020 | 186464 | 637 | t1 rgba8srgb(43) 1920x1080; t2 rgba8(37) 1920x1080 | 16d6bddb185994ba, 2ff7dfda575b0c6e +39 | 1112x624 / 1112x624 | s2 vk141 512x512; s0 vk146 256x256; s0 vk146 128x128; s0 vk146 128x64 |
| 0021 | 186465 | 10 | t0 rgba8srgb(43) 1920x1080; td d32fs8(130) 1920x1080 | a12568ad2c4f5c89 | 1112x624 / 1112x624 | s28 d32fs8 1920x1080; s21 d32fs8 1920x1080; s0 vk134 256x256; s28 d32fs8 1920x1080 |
| 0022 | 186466 | 1 | td d32fs8(130) 960x540 | 07584e2d4df98c92 | 960x540 / 556x312 | s17 d32fs8 1920x1080 |
| 0023 | 186467 | 0 | t0 r11g11b10f(122) 960x540; td d32fs8(130) 960x540 |  |  |  |
| 0024 | 186468 | 9 | t0 rgba16f(97) 1920x1080; t1 rgba16f(97) 1920x1080 | 8788b3aac178a71b | 556x312 / 556x312 | s21 d32fs8 1920x1080; s18 rgba8 1920x1080; s28 d32fs8 1920x1080; s0 rgba16f 10x10 |
| 0025 | 186469 | 1 | t0 r8(9) 960x540; td d32fs8(130) 960x540 | 488268e70b7c70cc | 556x312 / 556x312 | s21 d32fs8 960x540; s18 rgba8 1920x1080; s19 rgba8 1920x1080; s28 d32fs8 1920x1080 |
| 0026 | 186470 | 1 | t0 r11g11b10f(122) 1920x1080; td d32fs8(130) 1920x1080 | 3513525f4b44f8ff | 1112x624 / 1112x624 | s28 d32fs8 1920x1080; s21 d32fs8 1920x1080; s18 rgba8 1920x1080; s20 r11g11b10f 1920x1080 |
| 0027 | 186471 | 2 | t0 r11g11b10f(122) 1920x1080; td d32fs8(130) 1920x1080 | cc48fe1e1a647295, dba01d366ce3753f | 1112x624 / 1112x624 | s6 vk139 128x128; s1 vk139 128x128; s3 vk139 128x128; s5 vk139 256x256 |
| 0028 | 186472 | 2 | t0 r11g11b10f(122) 480x270 | 5fb08fd417eba3cf, 3e2fffdcf92e47b9 | 480x270 / 480x270 | s0 d32fs8 480x270 |
| 0029 | 186473 | 1 | t0 r11g11b10f(122) 480x270 | b73a342607bdcb09 | 480x270 / 480x270 | s1 r11g11b10f 480x270; s0 r32ui 480x270 |
| 0030 | 186474 | 19 | t0 r11g11b10f(122) 1920x1080; td d32fs8(130) 1920x1080 | d9d7101756df464c, 5ee9df73afff7c40 +2 | 1112x624 / 1112x624 | s13 vk141 8x8; s10 vk141 256x256; s2 vk141 512x512; s17 d32fs8 1920x1080 |
| 0031 | 186475 | 1 | t0 r11g11b10f(122) 960x540 | 568aa50c65850aeb | 556x312 / 1112x624 | s17 rgba16f 960x540; s16 r11g11b10f 1920x1080 |
| 0032 | 186476 | 0 | t0 rgba16f(97) 960x540; td d32fs8(130) 960x540 |  |  |  |
| 0033 | 186477 | 29 | t0 r11g11b10f(122) 1920x1080; td d32fs8(130) 1920x1080 | c0ba6e63f20a4248, 849bcf83c7197bc0 +5 | 1112x624 / 1112x624 | s2 vk141 4x4; s0 vk146 256x256; s1 vk139 256x256; s6 vk139 2x2 |
| 0034 | 186478 | 1 | t0 r11g11b10f(122) 1920x1080 | 0085764e1bc0e67c | 1920x1080 / 1112x624 | s0 rgba16f 960x540 |
| 0035 | 186479 | 1 | td d32fs8(130) 1920x1080 | 7e501cb0d42fbb9a | 1112x624 / 1920x1080 |  |
| 0036 | 186480 | 1 | t0 r11g11b10f(122) 480x270 | e723d3074dc81992 | 480x270 / 278x156 | s0 r11g11b10f 1920x1080 |
| 0037 | 186481 | 1 | t0 r11g11b10f(122) 480x270 | aada10b0abc7c4e3 | 480x270 / 278x156 | s0 r11g11b10f 480x270 |
| 0038 | 186482 | 1 | t0 r11g11b10f(122) 480x270 | cd940163083754a9 | 480x270 / 278x156 | s0 r11g11b10f 480x270 |
| 0039 | 186483 | 1 | t0 r11g11b10f(122) 480x270 | 770e9a02b9794522 | 480x270 / 278x156 | s0 r11g11b10f 480x270 |
| 0040 | 186484 | 1 | t0 r11g11b10f(122) 480x270 | eb5ff688e371592d | 480x270 / 278x156 | s0 r11g11b10f 480x270 |
| 0041 | 186485 | 16 | t0 r11g11b10f(122) 1920x1080; td d32fs8(130) 1920x1080 | 55e3a502905c66de, cc9b92019525d17c +5 | 1112x624 / 1112x624 | s1 r8 512x512; s0 vk139 256x256; s4 d32fs8 1920x1080; s2 vk139 256x256 |
| 0042 | 186486 | 1 | t0 r11g11b10f(122) 480x270 | 0c5e5dbd3634e34a | 480x270 / 278x156 | s0 r11g11b10f 1920x1080 |
| 0043 | 186487 | 1 | t0 r11g11b10f(122) 240x135 | 217257f3e174ac32 | 240x135 / 139x78 | s0 r11g11b10f 480x270 |
| 0044 | 186488 | 1 | t0 r11g11b10f(122) 120x67 | 217257f3e174ac32 | 120x67 / 69x39 | s0 r11g11b10f 240x135 |
| 0045 | 186489 | 1 | t0 r11g11b10f(122) 60x33 | 217257f3e174ac32 | 60x33 / 34x19 | s0 r11g11b10f 120x67 |
| 0046 | 186490 | 1 | t0 r11g11b10f(122) 30x16 | 217257f3e174ac32 | 30x16 / 17x9 | s0 r11g11b10f 60x33 |
| 0047 | 186491 | 1 | t0 r11g11b10f(122) 15x8 | 217257f3e174ac32 | 15x8 / 8x4 | s0 r11g11b10f 30x16 |
| 0048 | 186492 | 1 | t0 r11g11b10f(122) 7x4 | 217257f3e174ac32 | 7x4 / 4x2 | s0 r11g11b10f 15x8 |
| 0049 | 186493 | 1 | t0 r11g11b10f(122) 7x4 | 5cc506200ca57207 | 7x4 / 4x2 | s0 r11g11b10f 7x4 |
| 0050 | 186494 | 1 | t0 r11g11b10f(122) 15x8 | 5cc506200ca57207 | 15x8 / 8x4 | s0 r11g11b10f 15x8 |
| 0051 | 186495 | 1 | t0 r11g11b10f(122) 30x16 | 5cc506200ca57207 | 30x16 / 17x9 | s0 r11g11b10f 30x16 |
| 0052 | 186496 | 1 | t0 r11g11b10f(122) 60x33 | 5cc506200ca57207 | 60x33 / 34x19 | s0 r11g11b10f 60x33 |
| 0053 | 186497 | 1 | t0 r11g11b10f(122) 120x67 | 5cc506200ca57207 | 120x67 / 69x39 | s0 r11g11b10f 120x67 |
| 0054 | 186498 | 1 | t0 r11g11b10f(122) 240x135 | 5cc506200ca57207 | 240x135 / 139x78 | s0 r11g11b10f 240x135 |
| 0055 | 186499 | 1 | t0 r11g11b10f(122) 480x270 | 5cc506200ca57207 | 480x270 / 278x156 | s0 r11g11b10f 480x270 |
| 0056 | 186500 | 1 | t0 r11g11b10f(122) 7x4; t2 r11g11b10f(122) 7x4 | bd346a11e130c3e7 | 7x4 / 4x2 | s0 r11g11b10f 7x4 |
| 0057 | 186501 | 1 | t0 r11g11b10f(122) 15x8; t2 r11g11b10f(122) 15x8 | bd346a11e130c3e7 | 15x8 / 8x4 | s0 r11g11b10f 15x8 |
| 0058 | 186502 | 1 | t0 r11g11b10f(122) 30x16; t2 r11g11b10f(122) 30x16 | bd346a11e130c3e7 | 30x16 / 17x9 | s0 r11g11b10f 30x16; s1 r11g11b10f 15x8; s2 r11g11b10f 15x8 |
| 0059 | 186503 | 1 | t0 r11g11b10f(122) 60x33; t2 r11g11b10f(122) 60x33 | bd346a11e130c3e7 | 60x33 / 34x19 | s0 r11g11b10f 60x33; s1 r11g11b10f 30x16; s2 r11g11b10f 30x16 |
| 0060 | 186504 | 1 | t0 r11g11b10f(122) 120x67; t2 r11g11b10f(122) 120x67 | bd346a11e130c3e7 | 120x67 / 69x39 | s0 r11g11b10f 120x67; s1 r11g11b10f 60x33; s2 r11g11b10f 60x33 |
| 0061 | 186505 | 1 | t0 r11g11b10f(122) 240x135; t2 r11g11b10f(122) 240x135 | bd346a11e130c3e7 | 240x135 / 139x78 | s0 r11g11b10f 240x135; s1 r11g11b10f 120x67; s2 r11g11b10f 120x67 |
| 0062 | 186506 | 1 | t0 r11g11b10f(122) 480x270; t2 r11g11b10f(122) 480x270 | bd346a11e130c3e7 | 480x270 / 278x156 | s0 r11g11b10f 480x270; s1 r11g11b10f 240x135; s2 r11g11b10f 240x135 |
| 0063 | 186507 | 1 | t0 r11g11b10f(122) 240x135 | b38acfd2a4e512fd | 139x78 / 139x78 | s0 rgba8 64x64 |
| 0064 | 186508 | 1 | t0 r11g11b10f(122) 480x270 | b21115f8f39622a8 | 278x156 / 278x156 | s16 r11g11b10f 240x135 |
| 0065 | 186509 | 1 | t0 r11g11b10f(122) 1920x1080 | 39d27ff460436dff | 1920x1080 / 1112x624 | s0 r11g11b10f 1920x1080; s3 r11g11b10f 480x270; s6 r11g11b10f 480x270 |
| 0066 | 186510 | 1 | t0 rgba32f(109) 1x1 | 736d27075342685c | 1x1 / 1112x624 | s1 rgba32f 1x1; s0 r11g11b10f 7x4 |
| 0067 | 186511 | 1 | t0 rgb10a2(64) 32x32 | 0141b79a7a532ed3 | 32x32 / 32x32 |  |
| 0068 | 186512 | 1 | t0 rgba8(37) 1920x1080 | 28957f0e74123d06 | 1112x624 / 1112x624 | s0 r11g11b10f 1920x1080; s1 rgb10a2 32x32 |
| 0069 | 186513 | 1 | t0 rgba8(37) 1920x1080 | 93235814e34cbb2c | 1112x624 / 1112x624 | s0 rgba8 1920x1080 |
| 0070 | 186514 | 0 | t0 rgba8(37) 1920x1080 |  |  |  |
| 0071 | 186515 | 1 | t0 rgba8(37) 1920x1080 | b677a4f5dfe2048c | 1920x1080 / 1920x1080 | s0 rgba8 1920x1080 |
| 0072 | 186516 | 84 | t0 rgba8(37) 1920x1080 | c6ea59b96b127a4a, 680cc8a0e7e68d9c +15 | 1920x1080 / 1920x1080 | s0 vk145 80x80; s0 vk141 38x22; s0 vk141 256x256; s0 vk139 64x84 |

## HDR image: values above 1.0

`images.txt` reports channel minimum and maximum of every target decoded to float. Pass 0065's output (R11G11B10F): maximum 2.81 /
1.80 / 3.88 (R / G / B) over the whole image; the part outside the 1112x624 rectangle is exactly 0, so all of it is scene. The `_tm.png`
(x / (1 + x)) decoded back: in the rectangle 3.6 % of pixels have a channel above 1.0 and 0.044 % above 2.0. The scene light target
before bloom (last written by 0041) has maximum 2.78 / 1.77 / 3.88 and 0.75 % above 1.0; the bloom raises R to 2.81. The tonemap's output (0068) fills the
whole 0..1 range, so the curve maps 0..~4 into LDR and a feed of the LDR picture to DLSS loses everything above about 1.0 before it can
filter it.

## How the tonemap chooses its input

Vertex shader `b10b74cbd9629d06` builds a full-screen triangle from the vertex and instance index (bit operations, no UBO, no
texture); its outputs are the position and a 0..1 coordinate over the viewport.

* **Tonemap `28957f0e74123d06`**: textures: slot 0 2D (the HDR image), slot 1 3D (the LUT). It does not read the bloom. Sampling
  position = `clamp(uv * S, 0, S - 0.5 / textureSize(slot0))` with `S = c3[1].xy` (0.579167, 0.577778 in this frame), per component
  (SPIR-V: `FMax(0, FMin(Fma(1 / size, -0.5, S), uv * S))`). So with the 1112x624 viewport the draw reads exactly the top-left
  rectangle of the full-size image.
* **AA `93235814e34cbb2c`**: one texture (T1), reads `c3[0]` (1920, 1080, 1/1920, 1/1080) and `c3[1].xy`, the same clamp.
* **Bloom composite `39d27ff460436dff`**: three 2D textures (scene, two bloom images) sampled with the raw coordinate, no `c3[1]`; it
  runs with viewport 1920x1080 and scissor 1112x624, so the bloom images, which are also drawn into top-left rectangles (278x156 of
  480x270 = the same 0.579 / 0.578), are read in the same normalised space. Reads `c3[49].w`, `c3[251]`, `c3[283].x`.
* `c3[0]` is the target size; `c3[1]`, `c3[2]`, `c3[3]` are all (0.579167, 0.577778, 1.72662, 1.73077) in this frame: the scale and its
  inverse.

### UBOs read by the tonemap

One user block, `c3` at 0x93a13a600, size 0x11b8 (283.5 vec4), the same block for every post pass 0065..0069. The tonemap reads from it:

| `c3[n]` | components | value in frame 3000 | meaning (a guess from the values, except row 1) |
|---|---|---|---|
| 1 | x, y | 0.579167, 0.577778 | scene rectangle / target (the only resolution-dependent value) |
| 24..27 | x, y, z | 1.135 -0.0148 -0.0155 / -0.0299 1.121 -0.0288 / -0.0052 -0.0059 1.144 / 0 0 0 | 3x3 colour matrix (near identity) |
| 28 | y | 1.1 | gain |
| 50, 51 | x..w | 1e-6 1e-6 1e-6 1 / 0 0 0 0.239 | curve constants |
| 52 | x | 1.2 | curve constant |
| 114 | w | 0 | |
| 283 | x | (inside the block, but the dumper prints whole vec4 only, so the value was not captured) | texture bias |

Plus `c1` (the shader's own compile-time constants, stored after the code, not game data) and `support_buffer[5]` (the runtime's own
block). None of these is a size. The AA reads `c3[0]` and `c3[1].xy` only. The bloom composite reads `c3[49].w` = 1, `c3[251]` = (1, 1, 1, 1).

## Conclusion: a full-size DLSS output as tonemap input

No shader change is needed. What has to change, for the draws of 0068 and 0069 only (0065 does not read `c3[1]`):

1. **Texture:** slot 0 of 0068 gets the DLSS output image (full-size, float). It cannot be 0065's own image: DLSS reads its rectangle
   and writes the whole image, so input and output must be different images (a new RGBA16F or R11G11B10F 1920x1080 image; R11G11B10F
   has no sign, DLSS may produce small negatives).
2. **Viewport and scissor:** 1920x1080 at 0068 (now 1112x624). T1 is already a 1920x1080 image.
3. **`c3[1].xy` = (1, 1)** at 0068. Set `c3[2]` and `c3[3]` too to be safe; the shader does not read them. `c3` is a guest buffer the
   game rewrites every frame and shared with 0065 and the passes before, so the override has to be a per-draw copy (the replay's UBO
   snapshot, `vk_usnap.c`, is the existing place; whether it can hold a per-draw override was not checked here).
4. 0069 can stay as it is (its output is unused, a wasted pass; skipping it saves its cost). If the game's AA is wanted after DLSS,
   0070 would have to become a T2 to T1 copy, and 0069 would then need the same viewport, scissor and `c3[1].xy` change as 0068. 0070
   otherwise stays skipped. 0071 and the HUD already run full-size and read T1, which the full-size tonemap fills.

Why DLSS goes after 0065 and not at the DLAA point (the light target before bloom): every draw from the light target on, including
the bloom chain and the composite, uses raw coordinates and 0.579 scissors, so a full-size DLSS picture at that point would need every one
of those draws changed. After 0065 the only sizes left are those of 0068 above.

Risks, not tested here: the DLSS input and output are then HDR with the bloom already mixed in, and what DLSS should take as exposure is
open (nothing in the frame feeds the tonemap an exposure; DLAA today uses DLSS's AutoExposure flag); the depth and motion data stay at the
rectangle as they are now; the tonemap curve runs after DLSS, which is what DLSS expects of an HDR input. The 3x3 matrix and the other
`c3` values do not depend on the size.

## How this was produced

* Build: `build\lumen-hdrdiag` from the branch `diag/dlss-hdr`.
* Runs (slotq + `launch-test-shared.py`): `TOTK_DLSS=balanced TOTK_DLAA=1 TOTK_HDR=0 TOTK_DUMP=3000 TOTK_DUMP_UBO=64
  TOTK_DLAA_SEQFRAME=3000` (run 1), same with `TOTK_DUMP_UBO=290` without SEQFRAME (run 2, UBO values), `TOTK_DLSS=dlaa
  TOTK_DUMP=3000` (run 3, the native chain). Dump files: `passes.txt` (per pass: targets, shaders, textures, UBO), `images.txt`
  (channel ranges), `sh_<hash>.spv`.
* No SPIR-V tools were installed. The access chains above were read with a small throwaway text dumper (`za-work\\tmp\\hdrdiag\\spvdis.py`,
  not in the repository; its opcode names are partly approximate, the constants and access-chain indices were checked by hand).
  The generated C of the build comes from the integration lift (`za-work\\tmp\\integ\\gen`), not from a fresh lift of 88b6c67; the runtime is 88b6c67.
* Code change, diagnostic only: `runtime/vk_dump.c` writes the first viewport and scissor of each listed draw into `passes.txt`
  (they are part of the entry's key, so draws that differ in them are listed apart). Nothing else.
