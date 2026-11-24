#![no_main]
use libfuzzer_sys::fuzz_target;
fuzz_target!(|data: &[u8]| {
    if let Ok(env) = coop_proto::frame::decode_envelope(data) {
        if let Ok(m) = coop_proto::msg::Msg::from_envelope(&env) {
            let _ = coop_proto::validate::message(&m);
        }
    }
});
