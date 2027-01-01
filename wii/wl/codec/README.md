# wl/codec: GX texture codec and DSP-ADPCM decoder

Target `wl_codec` (alias `WiiLibs::codec`) depends on `wl_base` only. Integer only, no allocation,
no platform calls; it builds everywhere and produces the same bytes on little- and big-endian CPUs
(its tests also run on the `ppc-be` build). Headers: `wl/codec/gx_tex.h`,
`wl/codec/dsp_adpcm.h`. (The Xbox's texture formats converted for GX are `xbox/gpu/xbox_tex.h`, with the
Xbox side: [../../xbox/gpu/README.md](../../xbox/gpu/README.md).)

It is the one implementation behind `wl/gfx`'s `tex_codec` (run-time textures), `wl/gxtex`'s
`WlGxTex` encoders and decoder, `wl/audio`'s DSP-ADPCM players and `wl/brstm`'s
`wl_brstm_dsp_decode`.

## GX textures (`gx_tex.h`)

- **Formats:** `WlGxcFormat` lists I4, I8, IA4, IA8, RGB565, RGB5A3, RGBA8, CMPR, then the
  colour-indexed C4 and C8. I4..RGBA8 have the GX_TF_* values; CMPR, C4 and C8 do not (callers
  map their own numbering). TLUT formats (`WlGxcTlutFormat`) are IA8, RGB565, RGB5A3 in GX_TL_*
  order.
- **Sizes:** `wl_gxc_tex_bytes` rounds up to whole tiles (8x8 for I4/C4/CMPR, 8x4 for I8/IA4/C8,
  4x4 for the rest; 32-byte tiles, 64 for RGBA8). 0 for a bad format or a dimension of 0 or above
  `WL_GXC_MAX_DIM` (16384).
- **Encoders:** `wl_gxc_encode` (RGBA8 pixels in) and `wl_gxc_encode_ci` (index bytes in; I4 data
  in 0..15 packs the same way as C4). They return the bytes written, 0 for bad arguments, a
  too-small `cap` or a format the call does not take. Tile padding repeats the image's last row
  and column, so a block on the edge sees no phantom colour; the indexed encoder pads with index 0.
- **Decoders:** `wl_gxc_decode` / `wl_gxc_decode_ci` take the source length and return the bytes
  read (0 when `src_len` is shorter than the image needs). They expand like the hardware: 565 and
  4-bit values replicate their top bits; I4/I8 put the intensity in all four channels, IA formats in
  RGB.
- **Colours:** `wl_gxc_rgb565_*` and `wl_gxc_rgb5a3_*` quantise with round to nearest, so exact
  values survive a round trip. RGB5A3 uses the opaque `1rrrrrgggggbbbbb` form when the alpha rounds
  to 7/7 (alpha >= 237), else `0aaarrrrggggbbbb`.
- **CMPR:** an 8x8 tile holds four 4x4 sub-blocks (`u16 c0, u16 c1` RGB565, then 2-bit indices,
  MSB first). When c0 > c1 the palette is c0, c1, `(5 c0 + 3 c1) >> 3` and `(3 c0 + 5 c1) >> 3`
  (the hardware's weights, not S3TC's 2/3 : 1/3); otherwise c0, c1, their mean and transparent
  black. `wl_gxc_cmpr_encode_block` is deterministic and integer only: the endpoints are the two
  most distant distinct 565 colours of the block, pixels with alpha < 128 select the transparent
  mode, so blocks of at most two colours are exact up to 565 rounding.
- **One texel:** `wl_gxc_texel_read` gives the RGBA `wl_gxc_decode` would for one texel of an encoded
  image (every format but C4 and C8), and `wl_gxc_texel_raw` the texel as it is stored (I4/C4 the nibble,
  I8/IA4/C8 the byte, IA8 `alpha << 8 | intensity`, RGB565 and RGB5A3 the 16-bit value, RGBA8
  `alpha << 24 | red << 16 | green << 8 | blue`, CMPR the 2-bit index into the sub-block's palette),
  for code that samples a few texels of a GX texture on the processor (a lightmap under an object)
  without decoding the image. Both check the position and the source's length; a mip level is passed
  as its own start and size. `wl_gxc_decode` uses the same texel code, so they cannot differ.
- **TLUTs:** `wl_gxc_tlut_encode` / `wl_gxc_tlut_decode` convert RGBA entries to big-endian 16-bit
  entries and back.

## DSP-ADPCM (`dsp_adpcm.h`)

The GameCube/Wii DSP format: 8-byte frames of 14 samples. Header byte: predictor pair index (high
nibble; taken & 7) and scale exponent (low nibble), then 14 signed 4-bit samples, high nibble
first: `s = clamp16((nibble * (2048 << scale) + 1024 + c0 * h1 + c1 * h2) >> 11)` with `h1`, `h2`
the previous two outputs and `(c0, c1)` the pair (8 pairs per channel, units of 1/2048), in 64-bit
arithmetic. `WlDspState` holds the coefficients and history. `wl_dsp_decode` decodes whole frames;
`wl_dsp_decode_frame_from` starts mid-frame with a caller-chosen header byte (loop restarts).
