//! Runtime SHA-256 verification and registration of our Clang `-O2` NEON hot kernels
//! (`nt_engfixes64.h`, `nt_lz4zlib64.h`, `nt_mnfix64.h`).
//! Zero copyrighted bytes in binary; every kernel activates ONLY if all pinned byte spans
//! in the user's loaded PE image match their SHA-256 digests byte-for-byte.

use crate::arena::CodeTable;
use crate::cpu::{SeCpu, SeNtFn64};
use crate::decoder::MappedPe;
use crate::sha256::sha256;

pub struct PinSpan {
    pub va: u64,
    pub len: usize,
    pub sha256: [u8; 32],
}

pub struct HotKernelSpec {
    pub va: u64,
    pub name: &'static str,
    pub func: unsafe extern "C" fn(*mut SeCpu) -> i32,
    pub pins: &'static [PinSpan],
}

include!(concat!(env!("OUT_DIR"), "/hot_kernels_table.rs"));

/// Verify every hot kernel whose VA falls inside `pe` and install verified Clang `-O2`
/// kernels directly into `nt_table`. Returns the number of installed hot kernels.
pub fn install_verified_kernels(pe: &MappedPe, nt_table: &CodeTable) -> usize {
    let mut installed = 0usize;
    for spec in HOT_KERNELS {
        if !pe.contains_code(spec.va) {
            continue;
        }
        let mut all_ok = true;
        for pin in spec.pins {
            let Some(slice) = pe.slice_from(pin.va, pin.len) else {
                all_ok = false;
                break;
            };
            if slice.len() != pin.len || sha256(slice) != pin.sha256 {
                all_ok = false;
                break;
            }
        }
        if all_ok {
            let f: SeNtFn64 = unsafe { core::mem::transmute(spec.func) };
            nt_table.insert(spec.va, f);
            installed += 1;
        }
    }
    installed
}
