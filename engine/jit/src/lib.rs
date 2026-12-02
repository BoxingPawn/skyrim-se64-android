//! Clean-room `libse64jit.so` entrypoint: exports both the clean-room JIT ABI
//! (`engine/se64_jit_abi64.h`) and the drop-in Native-Tier ABI (`engine/nt_driver64.h`).

pub mod arena;
pub mod cache;
pub mod cpu;
pub mod decoder;
pub mod kernels;
pub mod lower;
pub mod lower_ext;
pub mod memory;
pub mod sha256;

use crate::arena::{CodeTable, WxArena};
use crate::cache::{DiskCache, FLAG_ORIG, FLAG_PREFIX};
use crate::cpu::*;
use crate::decoder::MappedPe;
use core::ffi::{c_char, c_void, CStr};
use std::sync::atomic::{AtomicU64, Ordering};
use std::sync::{Mutex, OnceLock, RwLock};

struct JitEngine {
    images: RwLock<Vec<MappedPe>>,
    prefix_table: CodeTable,
    nt_table: CodeTable,
    /// Original JIT-compiled bodies for functions shadowed by Clang `-O2` hot kernels
    /// (invoked only if a hot kernel is toggled off or declines an edge case).
    orig_table: CodeTable,
    arena: WxArena,
    compile_lock: Mutex<()>,
    cache: RwLock<Option<DiskCache>>,
    prefix_stop_pc: AtomicU64,
    compiled_count: AtomicU64,
}

impl JitEngine {
    fn new() -> Self {
        memory::NT_DIRECT_LOOKUP.store(
            se64_nt_lookup64 as *const () as *mut c_void,
            Ordering::Release,
        );
        Self {
            images: RwLock::new(Vec::new()),
            prefix_table: CodeTable::new(),
            nt_table: CodeTable::new(),
            orig_table: CodeTable::new(),
            arena: WxArena::new(),
            compile_lock: Mutex::new(()),
            cache: RwLock::new(None),
            prefix_stop_pc: AtomicU64::new(0),
            compiled_count: AtomicU64::new(0),
        }
    }

    #[inline(always)]
    pub(crate) fn nt_fast_lookup(&self, target: u64) -> Option<SeNtFn64> {
        if let Some(f) = self.nt_table.get(target) {
            return Some(f);
        }
        self.find_or_compile(target, false, false)
    }

    fn find_or_compile(&self, target: u64, prefix_mode: bool, orig_only: bool) -> Option<SeNtFn64> {
        let table = if prefix_mode {
            &self.prefix_table
        } else if orig_only {
            &self.orig_table
        } else {
            &self.nt_table
        };
        if let Some(f) = table.get(target) {
            return Some(f);
        }

        let _guard = self.compile_lock.lock().unwrap();
        if let Some(f) = table.get(target) {
            return Some(f);
        }

        let imgs = self.images.read().unwrap();
        let pe = imgs.iter().find(|p| p.contains_code(target))?;
        let stop_pc = if prefix_mode {
            self.prefix_stop_pc.load(Ordering::Acquire)
        } else {
            0
        };

        let decoded = match decoder::decode_function(pe, target, stop_pc) {
            Ok(d) => d,
            Err(e) => {
                eprintln!("se64_jit decode_err target=0x{target:x} prefix={prefix_mode} err={e}");
                return None;
            }
        };

        let compiled = match lower::compile_function(&decoded, stop_pc, !prefix_mode) {
            Ok(c) => c,
            Err(e) => {
                eprintln!("se64_jit compile_err target=0x{target:x} prefix={prefix_mode} err={e}");
                return None;
            }
        };

        // Persist unpatched template bytes + relocs to on-device cache before patching.
        if let Ok(cache_guard) = self.cache.read() {
            if let Some(ref dc) = *cache_guard {
                let flags = if prefix_mode {
                    FLAG_PREFIX
                } else if orig_only {
                    FLAG_ORIG
                } else {
                    0
                };
                dc.append(target, flags, &compiled);
            }
        }

        let mut patched = compiled.bytes;
        if let Err(e) = lower::patch_relocs(&mut patched, &compiled.relocs) {
            eprintln!("se64_jit reloc_err target=0x{target:x} err={e}");
            return None;
        }

        let ptr = match self.arena.emit(&patched) {
            Ok(p) => p,
            Err(e) => {
                eprintln!("se64_jit arena_err target=0x{target:x} err={e}");
                return None;
            }
        };

        let func: SeNtFn64 = unsafe { core::mem::transmute(ptr) };
        table.insert(target, func);
        let n = self.compiled_count.fetch_add(1, Ordering::Relaxed) + 1;
        if n <= 16 || (n & (n - 1)) == 0 {
            eprintln!(
                "se64_jit compiled count={n} target=0x{target:x} insns={} bytes={} relocs={} prefix={prefix_mode}",
                decoded.instructions.len(),
                patched.len(),
                compiled.relocs.len()
            );
        }
        Some(func)
    }
}

static ENGINE: OnceLock<JitEngine> = OnceLock::new();

fn engine() -> &'static JitEngine {
    ENGINE.get_or_init(JitEngine::new)
}

/// Fallback invoked by Clang `-O2` hot-kernel wrappers (`hot_kernels_glue.c`) when a
/// kernel is disabled or declines an edge case (e.g. NaN / misaligned pointer).
#[no_mangle]
pub unsafe extern "C" fn se64_jit_call_orig64(c: *mut SeCpu, va: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let Some(func) = engine().find_or_compile(va, false, true) else {
        (*c).rip = va;
        (*c).error = SE_TARGET;
        return SE_TARGET;
    };
    func(c)
}

// ============================================================================
// Clean-room JIT C ABI (engine/se64_jit_abi64.h)
// ============================================================================

#[no_mangle]
pub unsafe extern "C" fn se64_jit_init64(
    image_base: u64,
    image_bytes: *const u8,
    image_size: usize,
    cache_dir: *const c_char,
) -> i32 {
    if image_bytes.is_null() || image_size == 0 {
        return -1;
    }
    let eng = engine();
    let pe = MappedPe::from_memory(image_base, image_bytes, image_size);
    let pe_slice = core::slice::from_raw_parts(image_bytes, image_size);
    let pe_sha16 = sha256::sha256_hex_prefix(pe_slice, 8);

    eng.prefix_table.clear();
    eng.nt_table.clear();
    eng.orig_table.clear();

    // Verify & install Clang -O2 NEON hot kernels BEFORE loading disk cache so hot kernels
    // always take priority over JIT-compiled code for those exact SHA-256-verified targets.
    let hk_count = kernels::install_verified_kernels(&pe, &eng.nt_table);

    let cache_dir_str = if !cache_dir.is_null() {
        CStr::from_ptr(cache_dir).to_str().unwrap_or("")
    } else {
        ""
    };
    let dc = DiskCache::open_and_load(
        cache_dir_str,
        &pe_sha16,
        image_size as u64,
        &eng.arena,
        &eng.prefix_table,
        &eng.nt_table,
        &eng.orig_table,
    );
    *eng.cache.write().unwrap() = dc;

    eprintln!(
        "se64_jit_init64 base=0x{:x} size=0x{:x} code=0x{:x}..0x{:x} pdata_entries={} hot_kernels={} sha16={}",
        pe.base,
        pe.size,
        pe.code_lo,
        pe.code_hi,
        pe.pdata.len(),
        hk_count,
        pe_sha16
    );
    let mut imgs = eng.images.write().unwrap();
    imgs.clear();
    imgs.push(pe);
    0
}

#[no_mangle]
pub unsafe extern "C" fn se64_jit_add_image64(
    image_base: u64,
    image_bytes: *const u8,
    image_size: usize,
    _exc_rva: u32,
    _exc_size: u32,
) -> i32 {
    if image_bytes.is_null() || image_size == 0 {
        return -1;
    }
    let eng = engine();
    let pe = MappedPe::from_memory(image_base, image_bytes, image_size);
    let hk_count = kernels::install_verified_kernels(&pe, &eng.nt_table);
    eprintln!(
        "se64_jit_add_image64 base=0x{:x} size=0x{:x} code=0x{:x}..0x{:x} pdata_entries={} hot_kernels={}",
        pe.base,
        pe.size,
        pe.code_lo,
        pe.code_hi,
        pe.pdata.len(),
        hk_count
    );
    eng.images.write().unwrap().push(pe);
    0
}

#[no_mangle]
pub extern "C" fn se64_jit_set_prefix_stop64(stop_pc: u64) {
    engine().prefix_stop_pc.store(stop_pc, Ordering::Release);
}

#[no_mangle]
pub unsafe extern "C" fn se64_jit_call_prefix64(c: *mut SeCpu, mut target: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let eng = engine();
    loop {
        let Some(func) = eng.find_or_compile(target, true, false) else {
            if target >= 0x7000_000000 {
                if let Some(disp) = (*c).dispatch {
                    return disp(c, target);
                }
            }
            (*c).rip = target;
            (*c).error = SE_TARGET;
            return SE_TARGET;
        };
        let rc = func(c);
        if rc == SE_TAIL_PENDING && (*c).error == SE_OK {
            target = (*c).rip;
            continue;
        }
        return rc;
    }
}

#[no_mangle]
pub unsafe extern "C" fn se64_jit_call64(c: *mut SeCpu, mut target: u64) -> i32 {
    if c.is_null() {
        return SE_TARGET;
    }
    let eng = engine();
    // Safe-region fallback path (used by body_driver64.py when NT / identity-memory is inactive).
    // Must use `prefix_mode = false` so the cold-prefix stop checkpoint (`0x140d02bd7`) never
    // re-triggers during post-prefix continuation. Fast identity-memory NT execution goes through
    // `se64_nt_lookup64`, which is only armed after `nt_driver64.h` verifies `se_identity_active64() == 1`.
    loop {
        let Some(func) = eng.find_or_compile(target, false, false) else {
            if target >= 0x7000_000000 {
                if let Some(disp) = (*c).dispatch {
                    return disp(c, target);
                }
            }
            (*c).rip = target;
            (*c).error = SE_TARGET;
            return SE_TARGET;
        };
        let rc = func(c);
        if rc == SE_TAIL_PENDING && (*c).error == SE_OK {
            target = (*c).rip;
            continue;
        }
        return rc;
    }
}

// ============================================================================
// Drop-in Native-Tier C ABI (engine/nt_driver64.h)
// ============================================================================

/// Sentinel range covering GOG SkyrimSE.exe `.text` (`0x140001000..0x14174f868`)
/// so `nt_driver64.h` routes every code entry to `se64_nt_lookup64`.
#[no_mangle]
pub static se_nt_entries64: [SeNtEntry64; 2] = [
    SeNtEntry64 { entry: 0x14000_1000, fn_ptr: None },
    SeNtEntry64 { entry: 0x14174_f867, fn_ptr: None },
];

#[no_mangle]
pub static se_nt_entry_count64: u32 = 2;

#[no_mangle]
pub extern "C" fn se64_nt_lookup64(entry: u64) -> Option<SeNtFn64> {
    engine().nt_fast_lookup(entry)
}

#[inline(always)]
pub(crate) fn nt_fast_lookup_global(entry: u64) -> Option<SeNtFn64> {
    engine().nt_fast_lookup(entry)
}

#[no_mangle]
pub static se_nt_extra_images64: [SeNtImage64; 2] = [
    SeNtImage64 {
        lo: 0x0000_0040_10d0,
        hi: 0x0000_0040_4651,
        lookup: Some(se64_nt_lookup64),
    },
    SeNtImage64 {
        lo: 0x0000_0180_001000,
        hi: 0x0000_0180_23eee6,
        lookup: Some(se64_nt_lookup64),
    },
];

#[no_mangle]
pub static se_nt_extra_image_count64: u32 = 2;

#[no_mangle]
pub extern "C" fn se64_nt_set_turn_hooks64(
    enter: *mut c_void,
    leave: *mut c_void,
    quantum: *mut c_void,
) {
    memory::NT_TURN_QUANTUM.store(quantum, Ordering::Release);
    memory::NT_TURN_LEAVE.store(leave, Ordering::Release);
    memory::NT_TURN_ENTER.store(enter, Ordering::Release);
}

#[no_mangle]
pub unsafe extern "C" fn se64_nt_set_imports64(
    entries: *const SeImportEntry64,
    count: u32,
) -> i32 {
    if entries.is_null() || count == 0 {
        return 0;
    }
    let mut callable = 0i32;
    for i in 0..count as usize {
        let e = &*entries.add(i);
        if e.thunk != 0x7001_000000 + ((i as u64) << 4) {
            return -1;
        }
        if e.fn_ptr.is_some() && (e.flags & SE_IMP_DIRECT64) != 0 {
            callable += 1;
        }
    }
    memory::NT_IMPORT_TABLE.store(entries as *mut SeImportEntry64, Ordering::Release);
    memory::NT_IMPORT_COUNT.store(count, Ordering::Release);
    callable
}

#[no_mangle]
pub extern "C" fn se64_nt_set_exit_poll64(pending: *mut c_void) {
    memory::NT_EXIT_POLL.store(pending, Ordering::Release);
}

#[no_mangle]
pub extern "C" fn se64_nt_set_bridge_call64(fn_ptr: *mut c_void) -> i32 {
    if fn_ptr.is_null() {
        return 0;
    }
    memory::NT_BRIDGE_FN.store(fn_ptr, Ordering::Release);
    1
}
