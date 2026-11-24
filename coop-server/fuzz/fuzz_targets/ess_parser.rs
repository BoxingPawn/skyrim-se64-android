#![no_main]
use libfuzzer_sys::fuzz_target;

fuzz_target!(|data: &[u8]| {
    // Cap at 16 MiB during fuzzing to keep allocations bounded and fast.
    if let Ok(ess) = coop_ess::parse_ess_with_limits(data, 16 * 1024 * 1024) {
        let _ = coop_ess::build_report(&ess, None);
        if let Ok(rec) = coop_ess::extract_character_record(&ess) {
            let _ = coop_proto::validate::character_record(&rec);
        }
    }
});
