#![no_main]
use libfuzzer_sys::fuzz_target;
use prost::Message;
fuzz_target!(|data: &[u8]| {
    if let Ok(u) = coop_proto::pb::CharacterUpload::decode(data) {
        let _ = coop_proto::validate::message(&coop_proto::msg::Msg::CharacterUpload(u));
    }
});
