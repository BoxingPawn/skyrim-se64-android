//! W^X executable code arena (Android 10-15 SELinux & 16 KiB page safe) +
//! lock-free compiled-function lookup table.

use crate::cpu::SeNtFn64;
use std::collections::HashMap;
use std::ptr;
use std::sync::atomic::{AtomicPtr, AtomicU64, Ordering};
use std::sync::Mutex;

const CACHE_SLOTS: usize = 1 << 18; // 262,144 slots (~4 MiB)
const CACHE_MASK: usize = CACHE_SLOTS - 1;
const CHUNK_SIZE: usize = 4 * 1024 * 1024; // 4 MiB W^X slabs

struct Slot {
    target: AtomicU64,
    fn_ptr: AtomicPtr<u8>,
}

pub struct CodeTable {
    slots: Box<[Slot]>,
    fallback: Mutex<HashMap<u64, SeNtFn64>>,
}

impl CodeTable {
    pub fn new() -> Self {
        let mut v = Vec::with_capacity(CACHE_SLOTS);
        for _ in 0..CACHE_SLOTS {
            v.push(Slot {
                target: AtomicU64::new(0),
                fn_ptr: AtomicPtr::new(ptr::null_mut()),
            });
        }
        Self {
            slots: v.into_boxed_slice(),
            fallback: Mutex::new(HashMap::new()),
        }
    }

    #[inline(always)]
    fn hash(target: u64) -> usize {
        ((target.wrapping_mul(0x9E37_79B9_7F4A_7C15)) >> 46) as usize & CACHE_MASK
    }

    #[inline(always)]
    pub fn get(&self, target: u64) -> Option<SeNtFn64> {
        let h = Self::hash(target);
        // Fast probe-0 hit (>99% of lookups hit on the very first slot).
        let slot0 = unsafe { self.slots.get_unchecked(h) };
        let k0 = slot0.target.load(Ordering::Relaxed);
        if k0 == target {
            let p = slot0.fn_ptr.load(Ordering::Acquire);
            if !p.is_null() {
                return Some(unsafe { core::mem::transmute::<*mut u8, SeNtFn64>(p) });
            }
        } else if k0 == 0 {
            return None;
        }
        self.get_slow(target, h)
    }

    #[cold]
    #[inline(never)]
    fn get_slow(&self, target: u64, h: usize) -> Option<SeNtFn64> {
        for probe in 1..8 {
            let slot = &self.slots[(h + probe) & CACHE_MASK];
            let k = slot.target.load(Ordering::Relaxed);
            if k == target {
                let p = slot.fn_ptr.load(Ordering::Acquire);
                if !p.is_null() {
                    return Some(unsafe { core::mem::transmute::<*mut u8, SeNtFn64>(p) });
                }
            } else if k == 0 {
                return None;
            }
        }
        self.fallback.lock().unwrap().get(&target).copied()
    }

    pub fn insert(&self, target: u64, func: SeNtFn64) {
        let ptr_val = func as *mut u8;
        let h = Self::hash(target);
        for probe in 0..8 {
            let slot = &self.slots[(h + probe) & CACHE_MASK];
            let cur = slot.target.load(Ordering::Relaxed);
            if cur == target {
                slot.fn_ptr.store(ptr_val, Ordering::Release);
                return;
            }
            if cur == 0
                && slot
                    .target
                    .compare_exchange(0, target, Ordering::AcqRel, Ordering::Relaxed)
                    .is_ok()
            {
                slot.fn_ptr.store(ptr_val, Ordering::Release);
                return;
            }
        }
        self.fallback.lock().unwrap().insert(target, func);
    }

    pub fn clear(&self) {
        for slot in self.slots.iter() {
            slot.fn_ptr.store(ptr::null_mut(), Ordering::Release);
            slot.target.store(0, Ordering::Release);
        }
        self.fallback.lock().unwrap().clear();
    }
}

struct Slab {
    /// Executable base address (always PROT_READ | PROT_EXEC for published pages).
    rx_base: *mut u8,
    /// Optional separate writable alias (dual-mapped memfd, always PROT_READ | PROT_WRITE).
    /// When null, this slab uses monotone one-way RW -> RX transitions (never RX -> RW!).
    rw_base: *mut u8,
    len: usize,
    used: usize,
    /// For one-way RW -> RX slabs: [0 .. rx_end) is permanently RX and NEVER flipped back to RW.
    /// Pages [rx_end .. len) remain RW until published.
    rx_end: usize,
}
unsafe impl Send for Slab {}

/// Strict W^X thread-safe code arena (Android 10-16 SELinux & 4K/16K page safe).
///
/// Never maps any page `PROT_WRITE | PROT_EXEC` simultaneously, and **never** flips an
/// already-published `PROT_EXEC` page back to `PROT_WRITE` (preventing concurrent
/// `SIGSEGV / SEGV_ACCERR` on multi-threaded ARM64 execution):
///   1. Primary: dual-mapped anonymous `memfd_create` (`rx_base` RX + `rw_base` RW) —
///      16-byte dense packing, zero `mprotect` calls after slab creation.
///   2. Automatic fallback (when SELinux blocks `PROT_EXEC` on `memfd`): monotone
///      one-way `RW -> RX` anonymous slabs where `emit()` always starts on a fresh
///      untouched RW page (`rx_end`) and `emit_batch()` packs disk-cache reloads
///      densely into one single `RW -> RX` flip per slab.
pub struct WxArena {
    slabs: Mutex<Vec<Slab>>,
    page_size: usize,
    use_memfd: std::sync::atomic::AtomicBool,
}

impl WxArena {
    pub fn new() -> Self {
        let ps = unsafe { libc::sysconf(libc::_SC_PAGESIZE) };
        let page_size = if ps > 0 { ps as usize } else { 4096 };
        Self {
            slabs: Mutex::new(Vec::new()),
            page_size,
            use_memfd: std::sync::atomic::AtomicBool::new(true),
        }
    }

    fn try_alloc_memfd_slab(&self, size: usize) -> Option<Slab> {
        #[cfg(any(target_os = "linux", target_os = "android"))]
        unsafe {
            let name = b"se64jit\0";
            let fd = libc::syscall(
                libc::SYS_memfd_create,
                name.as_ptr() as *const libc::c_char,
                libc::MFD_CLOEXEC as libc::c_uint,
            ) as libc::c_int;
            if fd < 0 {
                return None;
            }
            if libc::ftruncate(fd, size as libc::off_t) != 0 {
                libc::close(fd);
                return None;
            }
            let rx = libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_EXEC,
                libc::MAP_SHARED,
                fd,
                0,
            );
            if rx == libc::MAP_FAILED {
                libc::close(fd);
                return None;
            }
            let rw = libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_SHARED,
                fd,
                0,
            );
            libc::close(fd);
            if rw == libc::MAP_FAILED {
                libc::munmap(rx, size);
                return None;
            }
            return Some(Slab {
                rx_base: rx as *mut u8,
                rw_base: rw as *mut u8,
                len: size,
                used: 0,
                rx_end: size,
            });
        }
        #[cfg(not(any(target_os = "linux", target_os = "android")))]
        {
            let _ = size;
            None
        }
    }

    fn alloc_slab(&self, min_size: usize) -> Result<Slab, String> {
        let size = (min_size.max(CHUNK_SIZE) + self.page_size - 1) & !(self.page_size - 1);
        if self.use_memfd.load(Ordering::Relaxed) {
            if let Some(slab) = self.try_alloc_memfd_slab(size) {
                return Ok(slab);
            }
            // SELinux or kernel rejected memfd RX; stick to monotone one-way RW->RX slabs.
            self.use_memfd.store(false, Ordering::Relaxed);
            eprintln!("se64_jit arena: memfd dual-map unavailable, using monotone one-way RW->RX slabs");
        }
        let p = unsafe {
            libc::mmap(
                ptr::null_mut(),
                size,
                libc::PROT_READ | libc::PROT_WRITE,
                libc::MAP_PRIVATE | libc::MAP_ANONYMOUS,
                -1,
                0,
            )
        };
        if p == libc::MAP_FAILED {
            return Err(format!("mmap W^X slab failed (size={size})"));
        }
        Ok(Slab {
            rx_base: p as *mut u8,
            rw_base: ptr::null_mut(),
            len: size,
            used: 0,
            rx_end: 0,
        })
    }

    /// Emit machine code bytes aligned to 16 bytes into an executable W^X page.
    /// Safe to call concurrently while other threads execute previously emitted code.
    pub fn emit(&self, code: &[u8]) -> Result<*const u8, String> {
        if code.is_empty() {
            return Err("empty machine code".into());
        }
        let mut slabs = self.slabs.lock().unwrap();
        let need = (code.len() + 15) & !15;
        let has_room = slabs
            .last()
            .map(|s| {
                if !s.rw_base.is_null() {
                    s.used + need <= s.len
                } else {
                    // Always start on an untouched RW page (>= rx_end) so we NEVER
                    // flip an already-executing RX page back to RW.
                    let start = s.rx_end;
                    start + need <= s.len
                }
            })
            .unwrap_or(false);
        if !has_room {
            let slab = self.alloc_slab(need)?;
            slabs.push(slab);
        }
        let slab = slabs.last_mut().unwrap();

        if !slab.rw_base.is_null() {
            // Dual-mapped memfd fast-path: write via RW alias, execute via RX alias, 0 mprotect.
            let start_off = slab.used;
            let dst_rw = unsafe { slab.rw_base.add(start_off) };
            let dst_rx = unsafe { slab.rx_base.add(start_off) };
            unsafe {
                ptr::copy_nonoverlapping(code.as_ptr(), dst_rw, code.len());
                if need > code.len() {
                    ptr::write_bytes(dst_rw.add(code.len()), 0, need - code.len());
                }
            }
            clear_icache_dual(dst_rw, dst_rx, code.len());
            slab.used = start_off + need;
            Ok(dst_rx)
        } else {
            // Monotone one-way RW -> RX path: [0..rx_end) is never modified again.
            let start_off = slab.rx_end;
            let end_off = start_off + need;
            let new_rx_end = (end_off + self.page_size - 1) & !(self.page_size - 1);
            let dst = unsafe { slab.rx_base.add(start_off) };
            unsafe {
                ptr::copy_nonoverlapping(code.as_ptr(), dst, code.len());
                if need > code.len() {
                    ptr::write_bytes(dst.add(code.len()), 0, need - code.len());
                }
            }
            if unsafe {
                libc::mprotect(
                    dst as *mut _,
                    new_rx_end - start_off,
                    libc::PROT_READ | libc::PROT_EXEC,
                )
            } != 0
            {
                return Err("mprotect RX failed".into());
            }
            clear_icache_dual(dst, dst, code.len());
            slab.rx_end = new_rx_end;
            slab.used = new_rx_end;
            Ok(dst)
        }
    }

    /// Emit a batch of machine code blobs densely packed at 16-byte alignment.
    /// Used on warm-boot disk-cache preload so even fallback monotone slabs pack
    /// thousands of functions tightly into one `RW -> RX` `mprotect` per 4 MiB slab.
    pub fn emit_batch(&self, items: &[&[u8]]) -> Result<Vec<*const u8>, String> {
        if items.is_empty() {
            return Ok(Vec::new());
        }
        let mut slabs = self.slabs.lock().unwrap();
        let mut out = Vec::with_capacity(items.len());

        // Track pending RW region on current fallback slab so we seal it in one mprotect.
        let seal_fallback = |slab: &mut Slab, page_size: usize| -> Result<(), String> {
            if !slab.rw_base.is_null() || slab.used <= slab.rx_end {
                return Ok(());
            }
            let start_off = slab.rx_end;
            let new_rx_end = (slab.used + page_size - 1) & !(page_size - 1);
            let dst = unsafe { slab.rx_base.add(start_off) };
            if unsafe {
                libc::mprotect(
                    dst as *mut _,
                    new_rx_end - start_off,
                    libc::PROT_READ | libc::PROT_EXEC,
                )
            } != 0
            {
                return Err("mprotect RX batch failed".into());
            }
            clear_icache_dual(dst, dst, slab.used - start_off);
            slab.rx_end = new_rx_end;
            slab.used = new_rx_end;
            Ok(())
        };

        for code in items {
            if code.is_empty() {
                return Err("empty machine code".into());
            }
            let need = (code.len() + 15) & !15;
            let fits = slabs.last().map(|s| s.used + need <= s.len).unwrap_or(false);
            if !fits {
                if let Some(prev) = slabs.last_mut() {
                    seal_fallback(prev, self.page_size)?;
                }
                let slab = self.alloc_slab(need)?;
                slabs.push(slab);
            }
            let slab = slabs.last_mut().unwrap();
            let start_off = slab.used;
            if !slab.rw_base.is_null() {
                let dst_rw = unsafe { slab.rw_base.add(start_off) };
                let dst_rx = unsafe { slab.rx_base.add(start_off) };
                unsafe {
                    ptr::copy_nonoverlapping(code.as_ptr(), dst_rw, code.len());
                    if need > code.len() {
                        ptr::write_bytes(dst_rw.add(code.len()), 0, need - code.len());
                    }
                }
                clear_icache_dual(dst_rw, dst_rx, code.len());
                slab.used = start_off + need;
                out.push(dst_rx as *const u8);
            } else {
                let dst = unsafe { slab.rx_base.add(start_off) };
                unsafe {
                    ptr::copy_nonoverlapping(code.as_ptr(), dst, code.len());
                    if need > code.len() {
                        ptr::write_bytes(dst.add(code.len()), 0, need - code.len());
                    }
                }
                slab.used = start_off + need;
                out.push(dst as *const u8);
            }
        }

        if let Some(last) = slabs.last_mut() {
            seal_fallback(last, self.page_size)?;
        }
        Ok(out)
    }
}

#[inline]
fn clear_icache_dual(rw_start: *const u8, rx_start: *const u8, len: usize) {
    #[cfg(target_arch = "aarch64")]
    unsafe {
        // Explicit ARMv8 D-cache clean to PoU (on RW alias) + I-cache invalidate to PoU (on RX alias).
        // Works on all Android ARM64 kernels without needing libgcc __clear_cache.
        let mut ctr: u64;
        core::arch::asm!("mrs {}, ctr_el0", out(reg) ctr, options(nomem, nostack, preserves_flags));
        let dline = 4usize << ((ctr >> 16) & 0xf);
        let iline = 4usize << (ctr & 0xf);
        let ds = rw_start as usize;
        let de = ds + len;
        let mut p = ds & !(dline - 1);
        while p < de {
            core::arch::asm!("dc cvau, {}", in(reg) p, options(nostack, preserves_flags));
            p += dline;
        }
        core::arch::asm!("dsb ish", options(nostack, preserves_flags));
        let is = rx_start as usize;
        let ie = is + len;
        let mut q = is & !(iline - 1);
        while q < ie {
            core::arch::asm!("ic ivau, {}", in(reg) q, options(nostack, preserves_flags));
            q += iline;
        }
        core::arch::asm!("dsb ish; isb", options(nostack, preserves_flags));
    }
    #[cfg(not(target_arch = "aarch64"))]
    {
        let _ = (rw_start, rx_start, len);
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::Arc;

    #[test]
    fn concurrent_emit_and_execute_no_wx_race() {
        let arena = Arc::new(WxArena::new());
        // Tiny `ret` instruction on x86_64 (0xC3) or aarch64 (0xD65F03C0)
        #[cfg(target_arch = "x86_64")]
        let stub: &[u8] = &[0xC3];
        #[cfg(target_arch = "aarch64")]
        let stub: &[u8] = &[0xC0, 0x03, 0x5F, 0xD6];

        let first = arena.emit(stub).expect("emit first") as usize;
        let stop = Arc::new(std::sync::atomic::AtomicBool::new(false));
        let stop_r = stop.clone();
        let reader = std::thread::spawn(move || {
            let f: extern "C" fn() = unsafe { core::mem::transmute(first) };
            let mut n = 0u64;
            while !stop_r.load(Ordering::Relaxed) {
                f();
                n += 1;
            }
            n
        });

        for _ in 0..512 {
            let p = arena.emit(stub).expect("emit concurrent");
            let f: extern "C" fn() = unsafe { core::mem::transmute(p) };
            f();
        }
        stop.store(true, Ordering::Relaxed);
        assert!(reader.join().unwrap() > 0);
    }
}
