#![no_main]
use libfuzzer_sys::fuzz_target;
fuzz_target!(|data: &[u8]| {
    if let Ok(d) = coop_proto::datagram::Datagram::decode(data) {
        assert_eq!(d.encode(), data);
        let _ = coop_proto::validate::datagram(&d);
    }
});
