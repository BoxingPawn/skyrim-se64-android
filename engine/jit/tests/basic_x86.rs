//! Clean-room unit tests for `se64-jit` using hand-assembled x86-64 machine code
//! (zero game bytes). Verifies ALU, loops, flags, CALL/RET, SIMD FP/Int, atomics,
//! prefix stop, and persistent ASLR-safe relocatable disk cache roundtrip.

use se64jit::cpu::*;
use se64jit::*;
use std::ffi::CString;
use std::sync::Mutex;

static TEST_LOCK: Mutex<()> = Mutex::new(());

extern "C" fn test_dispatch(c: *mut SeCpu, target: u64) -> i32 {
    unsafe { se64_jit_call_prefix64(c, target) }
}

fn make_pe_image(code: &[u8]) -> Vec<u8> {
    let mut img = vec![0u8; 0x2000];
    img[0x1000..0x1000 + code.len()].copy_from_slice(code);
    img
}

fn init_cpu(img: &mut [u8], stack: &mut [u8], base: u64, stack_base: u64) -> (SeCpu, [SeRegion; 2]) {
    let regions = [
        SeRegion {
            base,
            size: img.len() as u64,
            data: img.as_mut_ptr(),
            writable: 1,
            _pad: 0,
        },
        SeRegion {
            base: stack_base,
            size: stack.len() as u64,
            data: stack.as_mut_ptr(),
            writable: 1,
            _pad: 0,
        },
    ];
    let mut cpu: SeCpu = unsafe { core::mem::zeroed() };
    cpu.flags = 2;
    cpu.defined_flags = FLAG_ARITH;
    cpu.dispatch = Some(test_dispatch);
    cpu.call_limit = 64;
    cpu.step_limit = 100_000;
    cpu.mxcsr = 0x1f80;
    cpu.r[4] = stack_base + (stack.len() as u64) - 0x100;
    (cpu, regions)
}

#[test]
fn jit_sum_loop_and_ret() {
    let _g = TEST_LOCK.lock().unwrap();
    let code: &[u8] = &[
        0x31, 0xc0,             // xor eax, eax
        0x48, 0x85, 0xc9,       // test rcx, rcx
        0x74, 0x08,             // jz +8
        0x48, 0x01, 0xc8,       // add rax, rcx
        0x48, 0xff, 0xc9,       // dec rcx
        0x75, 0xf8,             // jnz -8
        0xc3,                   // ret
    ];
    let base = 0x1_4000_0000u64;
    let stack_base = 0x3_0000_0000u64;
    let mut img = make_pe_image(code);
    let mut stack = vec![0u8; 0x4000];
    let (mut cpu, mut regions) = init_cpu(&mut img, &mut stack, base, stack_base);
    cpu.regions = regions.as_mut_ptr();
    cpu.region_count = regions.len();
    cpu.r[1] = 100;
    let rsp_off = (cpu.r[4] - stack_base) as usize;
    stack[rsp_off..rsp_off + 8].copy_from_slice(&0x70_0000_0000u64.to_le_bytes());

    unsafe {
        assert_eq!(se64_jit_init64(base, img.as_ptr(), img.len(), core::ptr::null()), 0);
        se64_jit_set_prefix_stop64(0);
        let rc = se64_jit_call_prefix64(&mut cpu, base + 0x1000);
        assert_eq!(rc, SE_OK);
    }
    assert_eq!(cpu.r[0], 5050);
    assert_eq!(cpu.r[1], 0);
    assert_eq!(cpu.rip, 0x70_0000_0000);
}

#[test]
fn jit_prefix_stop_checkpoint() {
    let _g = TEST_LOCK.lock().unwrap();
    let code: &[u8] = &[
        0xb8, 0x2a, 0x00, 0x00, 0x00, // mov eax, 42
        0x83, 0xc0, 0x01,             // add eax, 1 <- stop here
        0xc3,                         // ret
    ];
    let base = 0x1_4000_0000u64;
    let stack_base = 0x3_0000_0000u64;
    let mut img = make_pe_image(code);
    let mut stack = vec![0u8; 0x4000];
    let (mut cpu, mut regions) = init_cpu(&mut img, &mut stack, base, stack_base);
    cpu.regions = regions.as_mut_ptr();
    cpu.region_count = regions.len();

    unsafe {
        assert_eq!(se64_jit_init64(base, img.as_ptr(), img.len(), core::ptr::null()), 0);
        se64_jit_set_prefix_stop64(base + 0x1005);
        let rc = se64_jit_call_prefix64(&mut cpu, base + 0x1000);
        assert_eq!(rc, SE_TARGET);
        assert_eq!(cpu.rip, base + 0x1005);
        assert_eq!(cpu.r[0], 42);
    }
}

#[test]
fn jit_disk_cache_roundtrip() {
    let _g = TEST_LOCK.lock().unwrap();
    let code: &[u8] = &[
        0x31, 0xc0,             // xor eax, eax
        0x48, 0x85, 0xc9,       // test rcx, rcx
        0x74, 0x08,             // jz +8
        0x48, 0x01, 0xc8,       // add rax, rcx
        0x48, 0xff, 0xc9,       // dec rcx
        0x75, 0xf8,             // jnz -8
        0xc3,                   // ret
    ];
    let base = 0x1_4000_0000u64;
    let stack_base = 0x3_0000_0000u64;
    let mut img = make_pe_image(code);
    let cache_dir = std::env::temp_dir().join("se64jit_test_cache_rt");
    let _ = std::fs::remove_dir_all(&cache_dir);
    let c_dir = CString::new(cache_dir.to_str().unwrap()).unwrap();

    // Pass 1: cold compile & persist to disk cache
    {
        let mut stack = vec![0u8; 0x4000];
        let (mut cpu, mut regions) = init_cpu(&mut img, &mut stack, base, stack_base);
        cpu.regions = regions.as_mut_ptr();
        cpu.region_count = regions.len();
        cpu.r[1] = 10;
        let rsp_off = (cpu.r[4] - stack_base) as usize;
        stack[rsp_off..rsp_off + 8].copy_from_slice(&0x70_0000_0000u64.to_le_bytes());
        unsafe {
            assert_eq!(se64_jit_init64(base, img.as_ptr(), img.len(), c_dir.as_ptr()), 0);
            se64_jit_set_prefix_stop64(0);
            assert_eq!(se64_jit_call_prefix64(&mut cpu, base + 0x1000), SE_OK);
        }
        assert_eq!(cpu.r[0], 55);
    }

    // Pass 2: re-initialize engine from same disk cache & verify cached machine code runs identically
    {
        let mut stack = vec![0u8; 0x4000];
        let (mut cpu, mut regions) = init_cpu(&mut img, &mut stack, base, stack_base);
        cpu.regions = regions.as_mut_ptr();
        cpu.region_count = regions.len();
        cpu.r[1] = 20;
        let rsp_off = (cpu.r[4] - stack_base) as usize;
        stack[rsp_off..rsp_off + 8].copy_from_slice(&0x70_0000_0000u64.to_le_bytes());
        unsafe {
            assert_eq!(se64_jit_init64(base, img.as_ptr(), img.len(), c_dir.as_ptr()), 0);
            se64_jit_set_prefix_stop64(0);
            assert_eq!(se64_jit_call_prefix64(&mut cpu, base + 0x1000), SE_OK);
        }
        assert_eq!(cpu.r[0], 210);
    }

    let _ = std::fs::remove_dir_all(&cache_dir);
}

#[test]
fn jit_simd_and_atomics() {
    let _g = TEST_LOCK.lock().unwrap();
    // Test minps, maxps, pmulld, lock inc [rsi], shld eax, ecx, 4, ret
    let code: &[u8] = &[
        0x0f, 0x5d, 0xc1,             // minps xmm0, xmm1
        0x0f, 0x5f, 0xd1,             // maxps xmm2, xmm1
        0x66, 0x0f, 0x38, 0x40, 0xdc, // pmulld xmm3, xmm4
        0xf0, 0xff, 0x06,             // lock inc dword ptr [rsi]
        0x0f, 0xa4, 0xc8, 0x04,       // shld eax, ecx, 4
        0xc3,                         // ret
    ];
    let base = 0x1_4000_0000u64;
    let stack_base = 0x3_0000_0000u64;
    let mut img = make_pe_image(code);
    let mut stack = vec![0u8; 0x4000];
    let (mut cpu, mut regions) = init_cpu(&mut img, &mut stack, base, stack_base);
    cpu.regions = regions.as_mut_ptr();
    cpu.region_count = regions.len();

    // xmm0 = [1.0, 5.0, -2.0, 4.0], xmm1 = [2.0, 3.0, -5.0, 4.0], xmm2 = xmm0
    let a: [f32; 4] = [1.0, 5.0, -2.0, 4.0];
    let b: [f32; 4] = [2.0, 3.0, -5.0, 4.0];
    for i in 0..4 {
        cpu.xmm[0][i * 4..i * 4 + 4].copy_from_slice(&a[i].to_le_bytes());
        cpu.xmm[1][i * 4..i * 4 + 4].copy_from_slice(&b[i].to_le_bytes());
        cpu.xmm[2][i * 4..i * 4 + 4].copy_from_slice(&a[i].to_le_bytes());
    }
    // xmm3 = [2, -3, 7, 10], xmm4 = [5, 4, -2, 3]
    let p0: [i32; 4] = [2, -3, 7, 10];
    let p1: [i32; 4] = [5, 4, -2, 3];
    for i in 0..4 {
        cpu.xmm[3][i * 4..i * 4 + 4].copy_from_slice(&p0[i].to_le_bytes());
        cpu.xmm[4][i * 4..i * 4 + 4].copy_from_slice(&p1[i].to_le_bytes());
    }
    // [rsi] = 41 at stack_base + 0x100
    let mem_off = 0x100usize;
    stack[mem_off..mem_off + 4].copy_from_slice(&41u32.to_le_bytes());
    cpu.r[6] = stack_base + mem_off as u64; // RSI
    cpu.r[0] = 0x1234_5678;                 // EAX
    cpu.r[1] = 0xabcd_0000;                 // ECX
    let rsp_off = (cpu.r[4] - stack_base) as usize;
    stack[rsp_off..rsp_off + 8].copy_from_slice(&0x70_0000_0000u64.to_le_bytes());

    unsafe {
        assert_eq!(se64_jit_init64(base, img.as_ptr(), img.len(), core::ptr::null()), 0);
        se64_jit_set_prefix_stop64(0);
        assert_eq!(se64_jit_call_prefix64(&mut cpu, base + 0x1000), SE_OK);
    }

    let mut min_out = [0.0f32; 4];
    let mut max_out = [0.0f32; 4];
    let mut mul_out = [0i32; 4];
    for i in 0..4 {
        min_out[i] = f32::from_le_bytes(cpu.xmm[0][i * 4..i * 4 + 4].try_into().unwrap());
        max_out[i] = f32::from_le_bytes(cpu.xmm[2][i * 4..i * 4 + 4].try_into().unwrap());
        mul_out[i] = i32::from_le_bytes(cpu.xmm[3][i * 4..i * 4 + 4].try_into().unwrap());
    }
    assert_eq!(min_out, [1.0, 3.0, -5.0, 4.0]);
    assert_eq!(max_out, [2.0, 5.0, -2.0, 4.0]);
    assert_eq!(mul_out, [10, -12, -14, 30]);
    assert_eq!(u32::from_le_bytes(stack[mem_off..mem_off + 4].try_into().unwrap()), 42);
    assert_eq!(cpu.r[0], 0x2345_678a);
}

#[test]
fn jit_v128_packed_simd() {
    let _g = TEST_LOCK.lock().unwrap();
    // Exercise native 128-bit vector lowering:
    // addps xmm0, xmm1; mulps xmm0, xmm2; xorps xmm2, xmm2;
    // paddd xmm3, xmm4; pcmpeqd xmm5, xmm6; pcmpgtd xmm6, xmm4; ret
    let code: &[u8] = &[
        0x0f, 0x58, 0xc1,             // addps xmm0, xmm1
        0x0f, 0x59, 0xc2,             // mulps xmm0, xmm2
        0x0f, 0x57, 0xd2,             // xorps xmm2, xmm2
        0x66, 0x0f, 0xfe, 0xdc,       // paddd xmm3, xmm4
        0x66, 0x0f, 0x76, 0xee,       // pcmpeqd xmm5, xmm6
        0x66, 0x0f, 0x66, 0xf4,       // pcmpgtd xmm6, xmm4
        0xc3,                         // ret
    ];
    let base = 0x1_4000_0000u64;
    let stack_base = 0x3_0000_0000u64;
    let mut img = make_pe_image(code);
    let mut stack = vec![0u8; 0x4000];
    let (mut cpu, mut regions) = init_cpu(&mut img, &mut stack, base, stack_base);
    cpu.regions = regions.as_mut_ptr();
    cpu.region_count = regions.len();

    let f0: [f32; 4] = [1.0, 2.0, 3.0, 4.0];
    let f1: [f32; 4] = [0.5, -1.0, 2.0, 6.0];
    let f2: [f32; 4] = [2.0, 3.0, 4.0, 0.5];
    let i3: [i32; 4] = [10, -5, 100, 0];
    let i4: [i32; 4] = [5, 5, -20, 7];
    let i5: [i32; 4] = [5, 9, -20, 7];
    let i6: [i32; 4] = [5, 8, -20, 10];
    for i in 0..4 {
        cpu.xmm[0][i * 4..i * 4 + 4].copy_from_slice(&f0[i].to_le_bytes());
        cpu.xmm[1][i * 4..i * 4 + 4].copy_from_slice(&f1[i].to_le_bytes());
        cpu.xmm[2][i * 4..i * 4 + 4].copy_from_slice(&f2[i].to_le_bytes());
        cpu.xmm[3][i * 4..i * 4 + 4].copy_from_slice(&i3[i].to_le_bytes());
        cpu.xmm[4][i * 4..i * 4 + 4].copy_from_slice(&i4[i].to_le_bytes());
        cpu.xmm[5][i * 4..i * 4 + 4].copy_from_slice(&i5[i].to_le_bytes());
        cpu.xmm[6][i * 4..i * 4 + 4].copy_from_slice(&i6[i].to_le_bytes());
    }
    let rsp_off = (cpu.r[4] - stack_base) as usize;
    stack[rsp_off..rsp_off + 8].copy_from_slice(&0x70_0000_0000u64.to_le_bytes());

    unsafe {
        assert_eq!(se64_jit_init64(base, img.as_ptr(), img.len(), core::ptr::null()), 0);
        se64_jit_set_prefix_stop64(0);
        assert_eq!(se64_jit_call_prefix64(&mut cpu, base + 0x1000), SE_OK);
    }

    let mut out_f = [0.0f32; 4];
    let mut out_z = [0u32; 4];
    let mut out_add = [0i32; 4];
    let mut out_eq = [0i32; 4];
    let mut out_gt = [0i32; 4];
    for i in 0..4 {
        out_f[i] = f32::from_le_bytes(cpu.xmm[0][i * 4..i * 4 + 4].try_into().unwrap());
        out_z[i] = u32::from_le_bytes(cpu.xmm[2][i * 4..i * 4 + 4].try_into().unwrap());
        out_add[i] = i32::from_le_bytes(cpu.xmm[3][i * 4..i * 4 + 4].try_into().unwrap());
        out_eq[i] = i32::from_le_bytes(cpu.xmm[5][i * 4..i * 4 + 4].try_into().unwrap());
        out_gt[i] = i32::from_le_bytes(cpu.xmm[6][i * 4..i * 4 + 4].try_into().unwrap());
    }
    assert_eq!(out_f, [3.0, 3.0, 20.0, 5.0]);
    assert_eq!(out_z, [0, 0, 0, 0]);
    assert_eq!(out_add, [15, 0, 80, 7]);
    assert_eq!(out_eq, [-1, 0, -1, 0]);
    assert_eq!(out_gt, [0, -1, 0, -1]);
}

#[test]
fn jit_aarch64_cross_compile_relocs() {
    let _g = TEST_LOCK.lock().unwrap();
    // Exercise ARM64 TSO loads/stores, SIMD, LOCK atomic, CALL, and RET in identity_mem mode.
    let code: &[u8] = &[
        0x48, 0x8b, 0x06,             // mov rax, [rsi]        (ARM64 TSO ordered load)
        0x48, 0x89, 0x07,             // mov [rdi], rax        (ARM64 TSO ordered store)
        0x0f, 0x5d, 0xc1,             // minps xmm0, xmm1
        0x66, 0x0f, 0x38, 0x40, 0xdc, // pmulld xmm3, xmm4
        0xf0, 0xff, 0x06,             // lock inc dword ptr [rsi]
        0xe8, 0x01, 0x00, 0x00, 0x00, // call +1
        0xc3,                         // ret
        0xc3,                         // ret (callee)
    ];
    let base = 0x1_4000_0000u64;
    let img = make_pe_image(code);
    let pe = unsafe { se64jit::decoder::MappedPe::from_memory(base, img.as_ptr(), img.len()) };
    let dec = se64jit::decoder::decode_function(&pe, base + 0x1000, 0).expect("decode failed");
    let isa = se64jit::lower::aarch64_android_isa();
    let mut compiled = se64jit::lower::compile_function_for_isa(&dec, 0, true, isa)
        .expect("aarch64 cross-compile failed");
    assert!(!compiled.bytes.is_empty());
    assert_eq!(compiled.bytes.len() % 4, 0, "AArch64 code must be 4-byte aligned");
    assert!(!compiled.relocs.is_empty(), "expected Reloc::Abs8 helper slots");
    se64jit::lower::patch_relocs(&mut compiled.bytes, &compiled.relocs)
        .expect("Reloc::Abs8 patch failed");
}

#[test]
#[ignore]
fn jit_aarch64_sweep_pe() {
    use std::sync::atomic::{AtomicUsize, Ordering};
    use std::sync::{Arc, Mutex};

    let pe_path = std::env::var("SE64_SWEEP_PE")
        .expect("set SE64_SWEEP_PE=/path/to/mapped-or-raw-pe");
    let raw = std::fs::read(&pe_path).expect("read PE");
    let base = 0x1_4000_0000u64;
    let pe = Arc::new(unsafe { se64jit::decoder::MappedPe::from_memory(base, raw.as_ptr(), raw.len()) });
    let entries: Vec<u64> = pe.pdata.iter().map(|&(s, _)| s).collect();
    let total = entries.len();
    let limit = std::env::var("SE64_SWEEP_LIMIT")
        .ok()
        .and_then(|s| s.parse::<usize>().ok())
        .unwrap_or(total)
        .min(total);
    let isa = se64jit::lower::aarch64_android_isa();
    let ok = Arc::new(AtomicUsize::new(0));
    let dec_skip = Arc::new(AtomicUsize::new(0));
    let total_bytes = Arc::new(AtomicUsize::new(0));
    let total_relocs = Arc::new(AtomicUsize::new(0));
    let errs: Arc<Mutex<Vec<(u64, String)>>> = Arc::new(Mutex::new(Vec::new()));
    let next_idx = Arc::new(AtomicUsize::new(0));
    let n_threads = std::thread::available_parallelism().map(|n| n.get()).unwrap_or(4).min(16);

    let t0 = std::time::Instant::now();
    std::thread::scope(|s| {
        for _ in 0..n_threads {
            let pe = Arc::clone(&pe);
            let entries = &entries[..limit];
            let ok = Arc::clone(&ok);
            let dec_skip = Arc::clone(&dec_skip);
            let total_bytes = Arc::clone(&total_bytes);
            let total_relocs = Arc::clone(&total_relocs);
            let errs = Arc::clone(&errs);
            let next_idx = Arc::clone(&next_idx);
            s.spawn(move || {
                loop {
                    let i = next_idx.fetch_add(1, Ordering::Relaxed);
                    if i >= entries.len() {
                        break;
                    }
                    let entry = entries[i];
                    let Ok(dec) = se64jit::decoder::decode_function(&pe, entry, 0) else {
                        dec_skip.fetch_add(1, Ordering::Relaxed);
                        continue;
                    };
                    match se64jit::lower::compile_function_for_isa(&dec, 0, true, isa) {
                        Ok(mut cc) => {
                            let blen = cc.bytes.len();
                            let rlen = cc.relocs.len();
                            if let Err(e) = se64jit::lower::patch_relocs(&mut cc.bytes, &cc.relocs) {
                                let mut g = errs.lock().unwrap();
                                if g.len() < 64 { g.push((entry, e)); }
                            } else {
                                ok.fetch_add(1, Ordering::Relaxed);
                                total_bytes.fetch_add(blen, Ordering::Relaxed);
                                total_relocs.fetch_add(rlen, Ordering::Relaxed);
                            }
                        }
                        Err(e) => {
                            let mut g = errs.lock().unwrap();
                            if g.len() < 64 { g.push((entry, e)); }
                        }
                    }
                }
            });
        }
    });
    let elapsed = t0.elapsed();
    let ok_n = ok.load(Ordering::Relaxed);
    let skip_n = dec_skip.load(Ordering::Relaxed);
    let bytes_n = total_bytes.load(Ordering::Relaxed);
    let relocs_n = total_relocs.load(Ordering::Relaxed);
    let err_list = errs.lock().unwrap();
    eprintln!(
        "AARCH64_SWEEP total={limit}/{total} compiled_ok={ok_n} decode_skip={skip_n} compile_errors={} bytes={} ({:.1} MiB) relocs={} elapsed={:.2}s",
        err_list.len(),
        bytes_n,
        (bytes_n as f64) / (1024.0 * 1024.0),
        relocs_n,
        elapsed.as_secs_f64()
    );
    for (addr, msg) in err_list.iter().take(20) {
        eprintln!("  ERR 0x{addr:x}: {msg}");
    }
    assert!(err_list.is_empty(), "AArch64 compile errors encountered: {}", err_list.len());
}
