# Multi-stage build: one builder, four small distroless runtime targets (server, bot, wh-sidecar, client-sidecar).
# Static musl binaries on distroless/static: ~13-16 MB images (the glibc cc base alone is ~36 MB).
FROM rust:1-bookworm AS build
RUN apt-get update && apt-get install -y --no-install-recommends musl-tools && rm -rf /var/lib/apt/lists/* \
 && rustup target add x86_64-unknown-linux-musl
WORKDIR /src
COPY . .
# Classic builder compatible (no BuildKit cache mounts needed).
RUN cargo build --release --locked --target x86_64-unknown-linux-musl -p coop-server -p coop-bot -p coop-wh-sidecar -p coop-client-sidecar \
 && mkdir -p /out /empty \
 && cp target/x86_64-unknown-linux-musl/release/coop-server \
       target/x86_64-unknown-linux-musl/release/coop-bot \
       target/x86_64-unknown-linux-musl/release/coop-wh-sidecar \
       target/x86_64-unknown-linux-musl/release/coop-client-sidecar /out/

# ---- server: non-root, read-only root fs friendly, no shell, no game data, no secrets
FROM gcr.io/distroless/static-debian12:nonroot AS server
COPY --from=build /out/coop-server /usr/local/bin/coop-server
# /data must exist and belong to nonroot so a fresh volume is writable.
COPY --from=build --chown=65532:65532 /empty /data
USER nonroot
EXPOSE 27500/udp
VOLUME ["/data"]
HEALTHCHECK --interval=10s --timeout=3s --start-period=5s --retries=3 \
  CMD ["/usr/local/bin/coop-server", "healthcheck"]
ENTRYPOINT ["/usr/local/bin/coop-server", "--config", "/data/config.toml"]
CMD ["serve"]

# ---- bot: test client image
FROM gcr.io/distroless/static-debian12:nonroot AS bot
COPY --from=build /out/coop-bot /usr/local/bin/coop-bot
USER nonroot
ENTRYPOINT ["/usr/local/bin/coop-bot"]

# ---- wh-sidecar: world-host QUIC <-> local Unix IPC sidecar
FROM gcr.io/distroless/static-debian12:nonroot AS wh-sidecar
COPY --from=build /out/coop-wh-sidecar /usr/local/bin/coop-wh-sidecar
USER nonroot
ENTRYPOINT ["/usr/local/bin/coop-wh-sidecar"]

# ---- client-sidecar: player client QUIC <-> local Unix IPC sidecar
FROM gcr.io/distroless/static-debian12:nonroot AS client-sidecar
COPY --from=build /out/coop-client-sidecar /usr/local/bin/coop-client-sidecar
USER nonroot
ENTRYPOINT ["/usr/local/bin/coop-client-sidecar"]
