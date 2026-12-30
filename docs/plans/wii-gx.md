# Mii Plaza on the Wii's GPU (GX/TEV)

The plaza draws with 29 vertex/pixel shader pairs (harness, `SCENEBIG=1 SHADERLOG=1`, first frames).
`wii/tools/shaderdump` translates each pair to GLSL with `runtime/gx2_shader.cpp`, the same
translator the Linux runtime uses. The Wii has no programmable shaders: every pair maps to a TEV
setup (up to 16 stages, 8 textures, vertex colours, GX lights, fog).

## Full-screen passes (vertex shader FBA33D95, 9 pairs)

Blur, bloom and depth-of-field passes: 300-2000 lines of GLSL, up to 35 texture reads per pixel.
On the Wii: left out, or a plain copy of the source picture.

## Material shaders (20 pairs)

| pair | textures | VS outputs read | uniforms | ALU ops | notes |
|---|---|---|---|---|---|
| 01 70E6191F/5438AC92 | 1 | 1 | 2 | 2 | texture x constant colour |
| 10 53F8FDCD/D2FFAE8A | 1 | 1 | 0 | 0 | texture only |
| 11 8AFDB5B6/E221D24A | 1 | 4 | 0 | 8 | |
| 12 20C8AB64/FD57BCD9 | 1 | 1 | 0 | 3 | |
| 13 20C8AB64/5524E0FC | 1 | 1 | 1 | 6 | |
| 14 89620B65/9BB8A5DB | 3 | 1 | 4 | 8 | texture LOD from a uniform |
| 16 3F5BF345/13ACCC47 | 1 | 1 | 1 | 2 | |
| 17 3F5BF345/0E1D6266 | 2 | 1 | 4 | 16 | |
| 18/19 E2A12EC9/B61A9BB7 | 1 | 2 | 0 | 7 | |
| 20 BAD80DD0/999324BC | 1 | 2 | 3 | 2 | |
| 21 F2BE87C4/9FC84BCE | 0 | 1 | 1 | 26 | colour only (gradient/sky?) |
| 22 A98893C4/1EFD7B71 | 2 | 1 | 1 | 1 | |
| 23 84D8DCFB/0DE4BBC0 | 1 | 1 | 0 | 3 | |
| 24 9DB476AE/EC41D144 | 1 | 1 | 0 | 3 | |
| 25 89620B65/1712DC61 | 2 | 1 | 4 | 8 | |
| 26 F56E4E8D/9E0F48E5 | 8 | 8 | 0 | 28 | biggest: likely Mii body / lit model |
| 27 9C9B21FA/F4D323CD | 3 | 4 | 0 | 18 | |
| 29 AA8D83ED/D1061BAA | 1 | 2 | 2 | 3 | |

Most need one or two TEV stages (texture, texture x colour, texture x vertex colour). Pairs 26
and 27 need a closer read.

## Testing

The harness (unicorn) has no GPU: the GX path needs Dolphin or the console. The software renderer
stays as the harness reference.
