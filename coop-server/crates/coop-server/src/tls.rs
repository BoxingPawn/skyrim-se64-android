//! Self-signed server certificate: generated on first start, pinned by clients via the
//! SHA-256 fingerprint of its DER encoding (carried in the invite URI as `fp=`).

use anyhow::{Context, Result};
use rustls::pki_types::pem::PemObject;
use rustls::pki_types::{CertificateDer, PrivateKeyDer};
use std::path::Path;

pub struct ServerCert {
    pub chain: Vec<CertificateDer<'static>>,
    pub key: PrivateKeyDer<'static>,
    pub fingerprint: String,
}

pub fn fingerprint(der: &[u8]) -> String {
    hex::encode(crate::auth::sha256(der))
}

pub fn load_or_generate(cert: &Path, key: &Path) -> Result<ServerCert> {
    if !cert.exists() || !key.exists() {
        let ck = rcgen::generate_simple_self_signed(vec!["se64coop".to_string()]).context("generate cert")?;
        if let Some(d) = cert.parent() {
            std::fs::create_dir_all(d)?;
        }
        if let Some(d) = key.parent() {
            std::fs::create_dir_all(d)?;
        }
        crate::store::atomic_write_mode(key, ck.key_pair.serialize_pem().as_bytes(), 0o600)?;
        crate::store::atomic_write_mode(cert, ck.cert.pem().as_bytes(), 0o644)?;
        tracing::info!(cert = %cert.display(), "generated self-signed certificate");
    }
    let chain: Vec<CertificateDer<'static>> = CertificateDer::pem_file_iter(cert)
        .with_context(|| format!("read {}", cert.display()))?
        .collect::<Result<_, _>>()
        .context("parse cert pem")?;
    anyhow::ensure!(!chain.is_empty(), "no certificate in {}", cert.display());
    let key = PrivateKeyDer::from_pem_file(key).with_context(|| format!("read key {}", key.display()))?;
    let fingerprint = fingerprint(&chain[0]);
    Ok(ServerCert { chain, key, fingerprint })
}
