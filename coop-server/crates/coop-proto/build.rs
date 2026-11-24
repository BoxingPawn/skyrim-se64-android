// Compile proto/coop.proto with the pure-Rust protox compiler (no protoc needed).
fn main() {
    println!("cargo:rerun-if-changed=proto/coop.proto");
    let fds = protox::compile(["proto/coop.proto"], ["proto"]).expect("protox compile");
    prost_build::Config::new()
        .compile_fds(fds)
        .expect("prost compile");
}
