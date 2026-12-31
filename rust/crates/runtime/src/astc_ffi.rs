//! The ASTC functions of runtime/tex.h over lumen_core::astc. No state: tex_astc_mt.c calls astc_decode_block from
//! several threads.

use std::slice::{from_raw_parts, from_raw_parts_mut};

use lumen_core::astc;

use crate::guard;

#[unsafe(no_mangle)]
unsafe extern "C" fn astc_decode_block(block: *const [u8; 16], bw: u32, bh: u32, srgb: bool, out: *mut u8) -> bool {
    if !astc::is_footprint(bw, bh) {
        return false;
    }
    guard(false, || unsafe {
        astc::decode_block(&*block, bw, bh, srgb, from_raw_parts_mut(out, bw as usize * bh as usize * 4))
    })
}

#[unsafe(no_mangle)]
unsafe extern "C" fn astc_decode_ldr(
    blocks: *const u8,
    width: u32,
    height: u32,
    bw: u32,
    bh: u32,
    srgb: bool,
    rgba_out: *mut u8,
) {
    let Some((bx, by)) = astc::block_counts(width, height, bw, bh) else { return };
    if bx * by == 0 {
        return;
    }
    guard((), || unsafe {
        let out = from_raw_parts_mut(rgba_out, width as usize * height as usize * 4);
        astc::decode_ldr(from_raw_parts(blocks, bx * by * 16), width, height, bw, bh, srgb, out);
    });
}
