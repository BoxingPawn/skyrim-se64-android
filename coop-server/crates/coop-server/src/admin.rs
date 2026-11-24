//! Admin HTTP API on a loopback address inside the container (never published).
//!
//! Open: `GET /healthz`, `GET /readyz`, `GET /metrics`.
//! Bearer token (Docker secret): `GET /worlds`, `GET /worlds/{name}`, `GET /worlds/{name}/snapshot-info`,
//! `GET /worlds/{name}/characters`, `POST /worlds/{name}/characters/{pid}/unlock`,
//! `POST /worlds/{name}/characters/{pid}/import-ess`, `POST /worlds`, `POST /invite`, `POST /kick`,
//! `POST /authority`, `POST /lock`, `GET /players`, `POST /players/{id}`.

use crate::server::Server;
use axum::body::Bytes;
use axum::extract::{DefaultBodyLimit, Path, State};
use axum::http::{HeaderMap, StatusCode};
use axum::response::{IntoResponse, Response};
use axum::routing::{get, post};
use axum::{Json, Router};
use serde::Deserialize;
use std::sync::Arc;

type S = State<Arc<Server>>;

fn authed(s: &Server, h: &HeaderMap) -> Result<(), Response> {
    if !s.sh.admin.enabled() {
        return Err((StatusCode::SERVICE_UNAVAILABLE, "admin token not configured\n").into_response());
    }
    let tok = h
        .get("authorization")
        .and_then(|v| v.to_str().ok())
        .and_then(|v| v.strip_prefix("Bearer "))
        .unwrap_or("");
    if s.sh.admin.verify(tok) {
        Ok(())
    } else {
        Err((StatusCode::UNAUTHORIZED, "unauthorized\n").into_response())
    }
}

pub async fn serve(server: Arc<Server>, l: tokio::net::TcpListener, mut stop: tokio::sync::watch::Receiver<bool>) {
    let app = Router::new()
        .route("/healthz", get(healthz))
        .route("/readyz", get(readyz))
        .route("/metrics", get(metrics))
        .route("/worlds", get(worlds).post(create_world))
        .route("/worlds/:name", get(world))
        .route("/worlds/:name/worldhost-status", get(world_worldhost_status))
        .route("/worlds/:name/settings", get(world_settings_get).post(world_settings_post))
        .route("/worlds/:name/snapshot-info", get(world_snapshot_info))
        .route("/worlds/:name/characters", get(world_characters))
        .route("/worlds/:name/characters/:pid/unlock", post(world_character_unlock))
        .route(
            "/worlds/:name/characters/:pid/import-ess",
            post(world_character_import_ess)
                .layer(DefaultBodyLimit::max(crate::world::MAX_IMPORT_ESS_BYTES)),
        )
        .route("/worlds/:name/backup", post(world_backup))
        .route("/worlds/:name/backups", get(world_backups))
        .route("/worlds/:name/rollback", post(world_rollback))
        .route("/worlds/:name/grants", get(world_grants).post(world_grant_add))
        .route("/invite", post(invite))
        .route("/kick", post(kick))
        .route("/authority", post(authority))
        .route("/lock", post(lock))
        .route("/players", get(players))
        .route("/players/:id", post(player_update))
        .with_state(server);
    let _ = axum::serve(l, app)
        .with_graceful_shutdown(async move {
            let _ = stop.changed().await;
        })
        .await;
}

async fn healthz(State(s): S) -> Response {
    if s.stopping.load(std::sync::atomic::Ordering::Relaxed) {
        (StatusCode::SERVICE_UNAVAILABLE, "stopping\n").into_response()
    } else {
        (StatusCode::OK, "ok\n").into_response()
    }
}

async fn readyz(State(s): S) -> Response {
    let ok = !s.worlds.lock().unwrap().is_empty() && s.endpoint.local_addr().is_ok();
    if ok { (StatusCode::OK, "ready\n").into_response() } else { (StatusCode::SERVICE_UNAVAILABLE, "not ready\n").into_response() }
}

async fn metrics(State(s): S) -> Response {
    let ws = s.worlds.lock().unwrap().len() as u64;
    let p99 = s.sh.metrics.relay_quantile_us(0.99).unwrap_or(0);
    let body = s.sh.metrics.render(&[("worlds_total", ws), ("relay_latency_p99_bucket_us", p99)]);
    (StatusCode::OK, [("content-type", "text/plain; version=0.0.4")], body).into_response()
}

async fn worlds(State(s): S, h: HeaderMap) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let ws: Vec<_> = s.worlds.lock().unwrap().values().cloned().collect();
    let v: Vec<_> = ws
        .iter()
        .map(|w| {
            let i = w.info_now();
            serde_json::json!({"name": w.name, "online": i.online.len(), "authority": i.authority_player_id,
                "lease_epoch": i.lease_epoch, "snapshot_rev": i.snapshot_rev, "delta_seq": i.delta_seq,
                "state": coop_proto::pb::WorldState::try_from(i.state).map(|x| x.as_str_name()).unwrap_or("?")})
        })
        .collect();
    Json(v).into_response()
}

async fn world(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let w = s.worlds.lock().unwrap().get(&name).cloned();
    match w {
        Some(w) => {
            let mut j = w.admin_json();
            j["relay_latency_p99_bucket_us"] = s.sh.metrics.relay_quantile_us(0.99).into();
            j["relay_share_above_5ms"] = s.sh.metrics.relay_share_above(5000).into();
            j["relay_count"] = s.sh.metrics.relay_count().into();
            Json(j).into_response()
        }
        None => (StatusCode::NOT_FOUND, "no such world\n").into_response(),
    }
}

async fn world_worldhost_status(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    Json(w.admin_worldhost_status()).into_response()
}

async fn world_settings_get(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    Json(w.admin_get_settings()).into_response()
}

async fn world_settings_post(
    State(s): S,
    h: HeaderMap,
    Path(name): Path<String>,
    Json(patch): Json<crate::config::WorldSettingsPatch>,
) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match w.admin_update_settings(&patch) {
        Ok(settings) => Json(settings).into_response(),
        Err(e) => (
            StatusCode::BAD_REQUEST,
            Json(serde_json::json!({"ok": false, "error": e.to_string()})),
        )
            .into_response(),
    }
}

async fn world_snapshot_info(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match tokio::task::spawn_blocking(move || w.admin_snapshot_info()).await {
        Ok(Ok(info)) => Json(info).into_response(),
        Ok(Err(crate::world::SnapshotInfoErr::NoSnapshot)) => (
            StatusCode::NOT_FOUND,
            Json(serde_json::json!({"error": "no committed snapshot"})),
        )
            .into_response(),
        Ok(Err(crate::world::SnapshotInfoErr::Corrupt(msg))) => (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(serde_json::json!({"error": msg})),
        )
            .into_response(),
        Ok(Err(crate::world::SnapshotInfoErr::Io(msg))) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(serde_json::json!({"error": msg})),
        )
            .into_response(),
        Err(e) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(serde_json::json!({"error": e.to_string()})),
        )
            .into_response(),
    }
}

async fn world_characters(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    Json(w.admin_list_characters()).into_response()
}

async fn world_character_unlock(
    State(s): S,
    h: HeaderMap,
    Path((name, pid)): Path<(String, u32)>,
) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match w.admin_unlock_character(pid) {
        Ok(b) => Json(serde_json::json!({
            "ok": true,
            "player_id": b.player_id,
            "character_name": b.character_name,
            "locked": b.locked,
        }))
        .into_response(),
        Err(crate::world::CharacterUnlockErr::InvalidPlayer) => (
            StatusCode::BAD_REQUEST,
            Json(serde_json::json!({"ok": false, "error": "invalid player_id"})),
        )
            .into_response(),
        Err(crate::world::CharacterUnlockErr::NotFound(pid)) => (
            StatusCode::NOT_FOUND,
            Json(serde_json::json!({"ok": false, "error": format!("no bound character for player {pid}")})),
        )
            .into_response(),
        Err(e) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(serde_json::json!({"ok": false, "error": e.to_string()})),
        )
            .into_response(),
    }
}

async fn world_character_import_ess(
    State(s): S,
    h: HeaderMap,
    Path((name, pid)): Path<(String, u32)>,
    body: Bytes,
) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match tokio::task::spawn_blocking(move || w.admin_import_ess(pid, &body)).await {
        Ok(Ok(summary)) => Json(summary).into_response(),
        Ok(Err(crate::world::ImportEssErr::InvalidPlayer)) => (
            StatusCode::BAD_REQUEST,
            Json(serde_json::json!({"ok": false, "error": "invalid player_id"})),
        )
            .into_response(),
        Ok(Err(crate::world::ImportEssErr::EmptyBody)) => (
            StatusCode::BAD_REQUEST,
            Json(serde_json::json!({"ok": false, "error": "empty .ess body"})),
        )
            .into_response(),
        Ok(Err(crate::world::ImportEssErr::TooLarge(limit))) => (
            StatusCode::PAYLOAD_TOO_LARGE,
            Json(serde_json::json!({"ok": false, "error": format!(".ess body exceeds {limit} byte limit")})),
        )
            .into_response(),
        Ok(Err(crate::world::ImportEssErr::InvalidEss(msg)))
        | Ok(Err(crate::world::ImportEssErr::NotCoopReady(msg))) => (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(serde_json::json!({"ok": false, "error": msg})),
        )
            .into_response(),
        Ok(Err(crate::world::ImportEssErr::CharacterLocked)) => (
            StatusCode::CONFLICT,
            Json(serde_json::json!({"ok": false, "error": "character locked to world"})),
        )
            .into_response(),
        Ok(Err(crate::world::ImportEssErr::CompatMismatch(msg))) => (
            StatusCode::CONFLICT,
            Json(serde_json::json!({"ok": false, "error": msg})),
        )
            .into_response(),
        Ok(Err(crate::world::ImportEssErr::Io(e))) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(serde_json::json!({"ok": false, "error": e.to_string()})),
        )
            .into_response(),
        Err(e) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(serde_json::json!({"ok": false, "error": e.to_string()})),
        )
            .into_response(),
    }
}

#[derive(Deserialize)]
struct CreateWorld {
    name: String,
}
async fn create_world(State(s): S, h: HeaderMap, Json(b): Json<CreateWorld>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    match s.create_world(&b.name) {
        Ok(w) => Json(w.admin_json()).into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, format!("{e}\n")).into_response(),
    }
}

async fn world_backup(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match w.admin_backup() {
        Ok(sum) => Json(serde_json::json!({
            "backup_id": sum.backup_id,
            "created_at": sum.created_at,
            "sha256": sum.sha256,
            "bytes": sum.bytes,
        }))
        .into_response(),
        Err(e) => (StatusCode::INTERNAL_SERVER_ERROR, format!("{e}\n")).into_response(),
    }
}

async fn world_backups(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match w.admin_list_backups() {
        Ok(list) => Json(list).into_response(),
        Err(e) => (StatusCode::INTERNAL_SERVER_ERROR, format!("{e}\n")).into_response(),
    }
}

#[derive(Deserialize)]
struct RollbackReq {
    backup_id: String,
}
async fn world_rollback(State(s): S, h: HeaderMap, Path(name): Path<String>, Json(b): Json<RollbackReq>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    match w.admin_rollback(&b.backup_id) {
        Ok(new_epoch) => Json(serde_json::json!({
            "ok": true,
            "backup_id": b.backup_id,
            "new_epoch": new_epoch,
        }))
        .into_response(),
        Err(crate::world::RollbackErr::NotLocked) | Err(crate::world::RollbackErr::NotEmpty) => (
            StatusCode::CONFLICT,
            Json(serde_json::json!({"ok": false, "error": "world must be maintenance-locked before rollback"})),
        )
            .into_response(),
        Err(crate::world::RollbackErr::Backup(crate::backup::BackupError::InvalidId)) => (
            StatusCode::BAD_REQUEST,
            Json(serde_json::json!({"ok": false, "error": "invalid backup_id"})),
        )
            .into_response(),
        Err(crate::world::RollbackErr::Backup(crate::backup::BackupError::NotFound(id))) => (
            StatusCode::NOT_FOUND,
            Json(serde_json::json!({"ok": false, "error": format!("backup not found: {id}")})),
        )
            .into_response(),
        Err(crate::world::RollbackErr::Backup(crate::backup::BackupError::Corrupt(msg))) => (
            StatusCode::UNPROCESSABLE_ENTITY,
            Json(serde_json::json!({"ok": false, "error": msg})),
        )
            .into_response(),
        Err(e) => (
            StatusCode::INTERNAL_SERVER_ERROR,
            Json(serde_json::json!({"ok": false, "error": e.to_string()})),
        )
            .into_response(),
    }
}

async fn world_grants(State(s): S, h: HeaderMap, Path(name): Path<String>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    Json(w.admin_list_grants()).into_response()
}

#[derive(Deserialize)]
struct AdminGrantReq {
    player_id: u32,
    form_id: u32,
    #[serde(default)]
    plugin_index: u32,
    count: i32,
    #[serde(default)]
    extra_hex: String,
    #[serde(default)]
    source: Option<i32>,
    #[serde(default)]
    client_grant_key: u64,
}
async fn world_grant_add(State(s): S, h: HeaderMap, Path(name): Path<String>, Json(b): Json<AdminGrantReq>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let Some(w) = s.worlds.lock().unwrap().get(&name).cloned() else {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    };
    let extra = match hex::decode(&b.extra_hex) {
        Ok(e) => e,
        Err(_) => return (StatusCode::BAD_REQUEST, "invalid extra_hex\n").into_response(),
    };
    let grant = coop_proto::pb::ItemGrant {
        grant_id: 0,
        target_player_id: b.player_id,
        item: Some(coop_proto::pb::FormRef { form_id: b.form_id, plugin_index: b.plugin_index }),
        count: b.count,
        extra,
        source: b.source.unwrap_or(coop_proto::pb::GrantSource::GrantAdmin as i32),
        quest: None,
        client_grant_key: b.client_grant_key,
    };
    match w.admin_enqueue_grant(b.player_id, grant) {
        Ok((grant_id, delivered_now, status)) => Json(serde_json::json!({
            "grant_id": grant_id,
            "player_id": b.player_id,
            "delivered_now": delivered_now,
            "status": status,
        }))
        .into_response(),
        Err(e) => (StatusCode::BAD_REQUEST, format!("{e}\n")).into_response(),
    }
}

#[derive(Deserialize)]
struct InviteReq {
    world: Option<String>,
    uses: Option<u32>,
    ttl_s: Option<u64>,
}
async fn invite(State(s): S, h: HeaderMap, Json(b): Json<InviteReq>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let world = b.world.unwrap_or_else(|| s.sh.cfg.default_world.clone());
    if !s.worlds.lock().unwrap().contains_key(&world) {
        return (StatusCode::NOT_FOUND, "no such world\n").into_response();
    }
    let ttl = b.ttl_s.unwrap_or(72 * 3600).min(30 * 86400);
    let uses = b.uses.unwrap_or(1).clamp(1, 1000);
    let (token, uri) = s.create_invite(&world, uses, ttl);
    tracing::info!(world = %world, uses, ttl, "invite created");
    Json(serde_json::json!({"token": token, "uri": uri, "world": world, "uses": uses, "ttl_s": ttl, "fingerprint": s.sh.fingerprint}))
        .into_response()
}

#[derive(Deserialize)]
struct PlayerReq {
    world: Option<String>,
    player_id: u32,
}
async fn kick(State(s): S, h: HeaderMap, Json(b): Json<PlayerReq>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let w = s.worlds.lock().unwrap().get(b.world.as_deref().unwrap_or(&s.sh.cfg.default_world)).cloned();
    match w.map(|w| w.admin_kick(b.player_id)) {
        Some(true) => (StatusCode::OK, "kicked\n").into_response(),
        _ => (StatusCode::NOT_FOUND, "not online\n").into_response(),
    }
}
async fn authority(State(s): S, h: HeaderMap, Json(b): Json<PlayerReq>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let w = s.worlds.lock().unwrap().get(b.world.as_deref().unwrap_or(&s.sh.cfg.default_world)).cloned();
    match w.map(|w| w.admin_force_authority(b.player_id)) {
        Some(true) => (StatusCode::OK, "granted\n").into_response(),
        _ => (StatusCode::NOT_FOUND, "not online\n").into_response(),
    }
}

#[derive(Deserialize)]
struct LockReq {
    world: Option<String>,
    locked: bool,
}
async fn lock(State(s): S, h: HeaderMap, Json(b): Json<LockReq>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let w = s.worlds.lock().unwrap().get(b.world.as_deref().unwrap_or(&s.sh.cfg.default_world)).cloned();
    match w {
        Some(w) => {
            w.admin_lock(b.locked);
            (StatusCode::OK, "ok\n").into_response()
        }
        None => (StatusCode::NOT_FOUND, "no such world\n").into_response(),
    }
}

async fn players(State(s): S, h: HeaderMap) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let p = s.sh.players.lock().unwrap();
    let v: Vec<_> = p
        .players
        .iter()
        .map(|(id, r)| serde_json::json!({"id": id, "name": r.name, "platform": r.platform, "banned": r.banned,
            "revoked": r.revoked, "preferred_authority": r.preferred_authority, "last_seen_unix": r.last_seen_unix}))
        .collect();
    Json(v).into_response()
}

#[derive(Deserialize)]
struct PlayerUpdate {
    banned: Option<bool>,
    revoked: Option<bool>,
    preferred_authority: Option<bool>,
    name: Option<String>,
}
async fn player_update(State(s): S, h: HeaderMap, Path(id): Path<u32>, Json(b): Json<PlayerUpdate>) -> Response {
    if let Err(r) = authed(&s, &h) {
        return r;
    }
    let mut p = s.sh.players.lock().unwrap();
    let Some(r) = p.players.get_mut(&id) else { return (StatusCode::NOT_FOUND, "no such player\n").into_response() };
    if let Some(v) = b.banned {
        r.banned = v;
    }
    if let Some(v) = b.revoked {
        r.revoked = v;
    }
    if let Some(v) = b.preferred_authority {
        r.preferred_authority = v;
    }
    if let Some(n) = b.name {
        if coop_proto::validate::display_name(&n).is_ok() {
            r.name = n;
        }
    }
    let _ = p.save();
    (StatusCode::OK, "ok\n").into_response()
}

/// Minimal HTTP/1.1 client for the CLI and the container health check (no curl in distroless).
pub async fn http(addr: &str, method: &str, path: &str, token: Option<&str>, body: Option<&str>) -> anyhow::Result<(u16, String)> {
    let bytes = body.unwrap_or("").as_bytes();
    let ct = if bytes.is_empty() { None } else { Some("application/json") };
    http_bytes(addr, method, path, token, ct, bytes).await
}

/// Binary-capable HTTP/1.1 loopback client (used for JSON admin calls and raw `.ess` imports).
pub async fn http_bytes(
    addr: &str,
    method: &str,
    path: &str,
    token: Option<&str>,
    content_type: Option<&str>,
    body: &[u8],
) -> anyhow::Result<(u16, String)> {
    use tokio::io::{AsyncReadExt, AsyncWriteExt};
    let mut s = tokio::time::timeout(std::time::Duration::from_secs(3), tokio::net::TcpStream::connect(addr)).await??;
    let mut req = format!("{method} {path} HTTP/1.1\r\nHost: localhost\r\nConnection: close\r\nContent-Length: {}\r\n", body.len());
    if let Some(ct) = content_type {
        req.push_str(&format!("Content-Type: {ct}\r\n"));
    }
    if let Some(t) = token {
        req.push_str(&format!("Authorization: Bearer {t}\r\n"));
    }
    req.push_str("\r\n");
    tokio::time::timeout(std::time::Duration::from_secs(15), async {
        s.write_all(req.as_bytes()).await?;
        if !body.is_empty() {
            s.write_all(body).await?;
        }
        Ok::<(), std::io::Error>(())
    })
    .await??;
    let mut buf = Vec::new();
    tokio::time::timeout(std::time::Duration::from_secs(15), s.read_to_end(&mut buf)).await??;
    let text = String::from_utf8_lossy(&buf).to_string();
    let status = text.split_whitespace().nth(1).and_then(|c| c.parse().ok()).unwrap_or(0);
    let body = text.split_once("\r\n\r\n").map(|x| x.1.to_string()).unwrap_or_default();
    Ok((status, body))
}
