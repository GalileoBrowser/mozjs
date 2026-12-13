/* This Source Code Form is subject to the terms of the Mozilla Public
 * License, v. 2.0. If a copy of the MPL was not distributed with this
 * file, You can obtain one at http://mozilla.org/MPL/2.0/. */

//! Hash the original script text for CallSite.getScriptHash(). The native
//! engine pins its source for the duration of this call.
use sha2::{Digest, Sha256};
use std::slice;

fn update_utf16(digest: &mut Sha256, units: &[u16]) {
    // Stream the UTF-8 representation without allocating a second copy of
    // a potentially large script. JS strings can contain isolated surrogates.
    let mut bytes = [0; 4096];
    let mut used = 0;
    for ch in char::decode_utf16(units.iter().copied()) {
        if bytes.len() - used < 4 {
            digest.update(&bytes[..used]);
            used = 0;
        }
        used += ch
            .unwrap_or(char::REPLACEMENT_CHARACTER)
            .encode_utf8(&mut bytes[used..])
            .len();
    }
    digest.update(&bytes[..used]);
}

/// # Safety
/// `source` points to `len` pinned, initialized code units, aligned for
/// u16 when `utf16` is true, and bytes otherwise. `out` must point to
/// a disjoint writable buffer of at least 32 bytes.
#[no_mangle]
unsafe extern "C" fn mozjs_callsite_script_hash(
    source: *const u8,
    len: usize,
    utf16: bool,
    parenthesized: bool,
    out: *mut [u8; 32],
) {
    // Dynamic functions are compiled as expressions. Stream the delimiters
    // around the retained source so even large scripts need no extra copy.
    let mut digest = Sha256::new();
    if parenthesized {
        digest.update(b"(");
    }
    if utf16 {
        update_utf16(&mut digest, unsafe {
            slice::from_raw_parts(source.cast::<u16>(), len)
        });
    } else {
        digest.update(unsafe { slice::from_raw_parts(source, len) });
    }
    if parenthesized {
        digest.update(b")");
    }
    unsafe { out.write(digest.finalize().into()) };
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn script_hash_uses_utf8_across_chunk_and_surrogate_boundaries() {
        let mut units: Vec<_> = "x".repeat(4094).encode_utf16().collect();
        units.extend("🚀λ\r\n".encode_utf16());
        units.extend([0xD800, 0, 0xDC00]);
        let text = String::from_utf16_lossy(&units);
        for parenthesized in [false, true] {
            let mut utf16 = [0; 32];
            let mut utf8 = [0; 32];
            unsafe {
                mozjs_callsite_script_hash(
                    units.as_ptr().cast(),
                    units.len(),
                    true,
                    parenthesized,
                    &mut utf16,
                );
                mozjs_callsite_script_hash(
                    text.as_ptr(),
                    text.len(),
                    false,
                    parenthesized,
                    &mut utf8,
                );
            }
            let script = if parenthesized {
                format!("({text})")
            } else {
                text.clone()
            };
            assert_eq!(utf16, <[u8; 32]>::from(Sha256::digest(script)));
            assert_eq!(utf16, utf8);
        }
    }
}
