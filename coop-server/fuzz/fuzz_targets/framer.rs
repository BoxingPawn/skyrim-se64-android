#![no_main]
use libfuzzer_sys::fuzz_target;
fuzz_target!(|data: &[u8]| {
    let mut d = coop_proto::frame::FrameDecoder::new();
    for c in data.chunks(7) {
        d.push(c);
        while let Ok(Some(_)) = d.next_frame() {}
    }
});
