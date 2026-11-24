package com.plum.se64;

import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.nio.charset.StandardCharsets;
import java.util.Arrays;
import java.util.concurrent.TimeUnit;

/**
 * Android 10+ W^X-compliant co-op sidecar process manager & {@code se64.coop} config helper.
 *
 * <p>100% opt-in: when {@code <runDir>/se64.coop} is absent, {@link #start()} returns immediately
 * with zero spawned processes, zero threads, and zero I/O beyond the single file check.
 *
 * <p>When enabled, executes the packaged static ARM64 musl binary
 * {@code <nativeLibraryDir>/libse64_coop_sidecar.so} via {@link ProcessBuilder} so Android's
 * W^X policy permits {@code execve} with zero root privileges.
 *
 * <p>Pure Java (zero {@code android.*} dependencies) so config validation and process lifecycle
 * contracts run directly on HOST JDK as well as Android ART.
 */
public final class CoopSidecarManager {
    public static final String COOP_CONFIG_FILE = "se64.coop";
    public static final String COOP_STATE_DIR = "coop-state";
    public static final String COOP_SOCKET_FILE = "coop-client.sock";
    public static final String COOP_SIDECAR_LOG = "coop-sidecar.log";
    public static final String COOP_SIDECAR_LIB = "libse64_coop_sidecar.so";
    public static final String INVITE_SCHEME = "se64coop://";

    private static final int URI_MAX_LEN = 512;
    private static final int HOST_MAX = 127;
    private static final int TOKEN_MAX = 64;
    private static final int WORLD_MAX = 63;
    private static final int NAME_MAX_BYTES = 24;
    private static final int SOCKET_MAX_BYTES = 107;

    public interface Logger {
        void info(String msg);
        void warn(String msg);
        void error(String msg, Throwable t);
    }

    public static final class CoopConfig {
        public String inviteUri = "";
        public String displayName = "";
        public boolean activeActors = true;
    }

    public static final class ParsedInvite {
        public String host = "";
        public int port;
        public String token = "";
        public String world = "";
        public String fp = "";
    }

    private final File runDir;
    private final File socketDir;
    private final String nativeLibDir;
    private final Logger logger;
    private Process process;

    public CoopSidecarManager(File runDir, String nativeLibDir, Logger logger) {
        this(runDir, runDir, nativeLibDir, logger);
    }

    public CoopSidecarManager(File runDir, File socketDir, String nativeLibDir, Logger logger) {
        this.runDir = runDir;
        this.socketDir = socketDir != null ? socketDir : runDir;
        this.nativeLibDir = nativeLibDir;
        this.logger = logger;
    }

    /** Fast opt-in check: true iff {@code <runDir>/se64.coop} exists as a regular file. */
    public static boolean isCoopEnabled(File runDir) {
        return runDir != null && new File(runDir, COOP_CONFIG_FILE).isFile();
    }

    /**
     * Strictly validates a {@code se64coop://} invite URI matching {@code coop_invite_uri64.h}
     * and {@code coop-client-sidecar/src/invite.rs}.
     *
     * @return {@code null} if valid, or a human-readable validation error string.
     */
    public static String validateInviteUri(String raw) {
        return parseInviteInternal(raw, null);
    }

    /** Parses a valid {@code se64coop://} invite URI, or returns {@code null} if invalid. */
    public static ParsedInvite parseInviteUri(String raw) {
        ParsedInvite out = new ParsedInvite();
        return parseInviteInternal(raw, out) == null ? out : null;
    }

    private static String parseInviteInternal(String raw, ParsedInvite out) {
        if (raw == null) return "Invite URI fehlt";
        String uri = raw.trim();
        if (uri.isEmpty()) return "Invite URI fehlt";
        if (uri.length() > URI_MAX_LEN) return "Invite URI zu lang (max 512 Zeichen)";
        for (int i = 0; i < uri.length(); i++) {
            char c = uri.charAt(i);
            if (c <= 0x20 || c == 0x7F) {
                return "Invite URI darf keine Leer- oder Steuerzeichen enthalten";
            }
        }
        if (!uri.startsWith(INVITE_SCHEME)) {
            return "Invite URI muss mit se64coop:// beginnen";
        }
        String rest = uri.substring(INVITE_SCHEME.length());
        int slash = rest.indexOf('/');
        if (slash <= 0) return "Invite URI: '/' vor Token fehlt";
        String authority = rest.substring(0, slash);
        String afterSlash = rest.substring(slash + 1);
        if (authority.indexOf('@') >= 0 || authority.indexOf('?') >= 0 || authority.indexOf('#') >= 0) {
            return "Invite URI: ungueltige Host-Angabe";
        }

        String host;
        String portStr;
        boolean ipv6;
        if (authority.startsWith("[")) {
            int rb = authority.indexOf(']');
            if (rb < 0 || rb + 2 > authority.length() || authority.charAt(rb + 1) != ':') {
                return "Invite URI: IPv6 muss [host]:port sein";
            }
            host = authority.substring(1, rb);
            portStr = authority.substring(rb + 2);
            ipv6 = true;
        } else {
            int colon = authority.indexOf(':');
            if (colon <= 0 || authority.indexOf(':', colon + 1) >= 0) {
                return "Invite URI: host:port erwartet";
            }
            host = authority.substring(0, colon);
            portStr = authority.substring(colon + 1);
            ipv6 = false;
        }
        if (!isValidHost(host, ipv6)) return "Invite URI: ungueltiger Host";
        if (!isValidPort(portStr)) return "Invite URI: ungueltiger Port (1..65535)";

        int hash = afterSlash.indexOf('#');
        String preHash = hash >= 0 ? afterSlash.substring(0, hash) : afterSlash;
        String frag = hash >= 0 ? afterSlash.substring(hash + 1) : null;

        int qmark = preHash.indexOf('?');
        String token = qmark >= 0 ? preHash.substring(0, qmark) : preHash;
        String query = qmark >= 0 ? preHash.substring(qmark + 1) : null;
        if (!isValidToken(token)) return "Invite URI: ungueltiges Invite-Token";

        String fp = null;
        String world = "";
        boolean seenWorld = false;
        if (query != null) {
            if (query.isEmpty()) return "Invite URI: leerer Query-String";
            String[] parts = query.split("&", -1);
            for (String kv : parts) {
                int eq = kv.indexOf('=');
                if (eq <= 0) return "Invite URI: ungueltiger Query-Parameter";
                String k = kv.substring(0, eq);
                String v = kv.substring(eq + 1);
                if ("fp".equals(k)) {
                    if (!isHex64(v)) return "Invite URI: fp muss 64 Hex-Zeichen sein";
                    String lower = v.toLowerCase();
                    if (fp != null && !fp.equals(lower)) return "Invite URI: widerspruechliche fp-Werte";
                    fp = lower;
                } else if ("w".equals(k)) {
                    if (!isValidWorld(v)) return "Invite URI: ungueltiger Weltname";
                    if (seenWorld) return "Invite URI: doppelter Welt-Parameter";
                    seenWorld = true;
                    world = v;
                } else {
                    return "Invite URI: unbekannter Parameter '" + k + "'";
                }
            }
        }

        if (frag != null) {
            if (!frag.startsWith("certsha=")) return "Invite URI: Fragment muss #certsha=<64-hex> sein";
            String v = frag.substring("certsha=".length());
            if (!isHex64(v)) return "Invite URI: certsha muss 64 Hex-Zeichen sein";
            String lower = v.toLowerCase();
            if (fp != null && !fp.equals(lower)) return "Invite URI: fp und certsha stimmen nicht ueberein";
            fp = lower;
        }

        if (fp == null) return "Invite URI: ?fp=<64-hex> oder #certsha=<64-hex> fehlt";
        if (out != null) {
            out.host = host;
            out.port = Integer.parseInt(portStr);
            out.token = token;
            out.world = world;
            out.fp = fp;
        }
        return null;
    }

    /**
     * Atomically writes {@code <runDir>/se64.coop} after strictly validating {@code se64coop://} URI.
     *
     * <p>Writes only keys accepted by both {@code coop-client-sidecar} and {@code coop_invite_uri64.h}.
     */
    public static void writeCoopConfig(File runDir, String inviteUri, String displayName, boolean activeActors)
            throws IOException {
        writeCoopConfig(runDir, runDir, inviteUri, displayName, activeActors);
    }

    public static void writeCoopConfig(File runDir, File socketDir, String inviteUri, String displayName,
                                       boolean activeActors) throws IOException {
        if (runDir == null) throw new IllegalArgumentException("runDir is null");
        String err = validateInviteUri(inviteUri);
        if (err != null) throw new IllegalArgumentException(err);

        String cleanUri = inviteUri.trim();
        String cleanName = sanitizeDisplayName(displayName);
        if (!runDir.isDirectory() && !runDir.mkdirs()) {
            throw new IOException("Cannot create runDir: " + runDir);
        }

        File effectiveSockDir = socketDir != null ? socketDir : runDir;
        StringBuilder sb = new StringBuilder(512);
        sb.append("# SE64 Co-op configuration (managed by Se64Activity)\n");
        sb.append("# active_actors = ").append(activeActors ? "1" : "0").append('\n');
        sb.append("invite = ").append(cleanUri).append('\n');
        if (!cleanName.isEmpty()) {
            sb.append("name = ").append(cleanName).append('\n');
        }
        String sockPath = new File(effectiveSockDir, COOP_SOCKET_FILE).getAbsolutePath();
        if (sockPath.getBytes(StandardCharsets.UTF_8).length <= SOCKET_MAX_BYTES) {
            sb.append("socket = ").append(sockPath).append('\n');
        }
        sb.append("hud = 1\n");
        sb.append("retroid_lod = ").append(activeActors ? "0" : "1").append('\n');

        File dest = new File(runDir, COOP_CONFIG_FILE);
        File part = new File(runDir, COOP_CONFIG_FILE + ".part");
        byte[] bytes = sb.toString().getBytes(StandardCharsets.UTF_8);
        try (FileOutputStream out = new FileOutputStream(part)) {
            out.write(bytes);
            out.getFD().sync();
        } catch (IOException e) {
            part.delete();
            throw e;
        }
        if (!part.renameTo(dest)) {
            part.delete();
            throw new IOException("Atomic rename failed for " + dest);
        }
    }

    /** Convenience overload accepting an active-actors budget count (<=16 enables compact Retroid LOD). */
    public static void writeCoopConfig(File runDir, String inviteUri, String displayName, int activeActors)
            throws IOException {
        writeCoopConfig(runDir, inviteUri, displayName, activeActors <= 0 || activeActors > 16);
    }

    /** Reads existing {@code <runDir>/se64.coop} values for pre-filling the setup dialog. */
    public static CoopConfig readCoopConfig(File runDir) {
        CoopConfig cfg = new CoopConfig();
        if (runDir == null) return cfg;
        File file = new File(runDir, COOP_CONFIG_FILE);
        if (!file.isFile()) return cfg;
        try {
            byte[] buf = new byte[(int) Math.min(file.length(), 4096)];
            int used = 0;
            try (FileInputStream in = new FileInputStream(file)) {
                int n;
                while (used < buf.length && (n = in.read(buf, used, buf.length - used)) > 0) {
                    used += n;
                }
            }
            String text = new String(buf, 0, used, StandardCharsets.UTF_8);
            for (String rawLine : text.split("\\r?\\n")) {
                String line = rawLine.trim();
                if (line.isEmpty() || line.startsWith("#")) continue;
                int eq = line.indexOf('=');
                if (eq <= 0) continue;
                String k = line.substring(0, eq).trim();
                String v = line.substring(eq + 1).trim();
                if ("invite".equals(k)) cfg.inviteUri = v;
                else if ("name".equals(k)) cfg.displayName = v;
                else if ("retroid_lod".equals(k)) cfg.activeActors = !"1".equals(v);
            }
        } catch (IOException ignore) {
            /* Return defaults on read failure */
        }
        return cfg;
    }

    /** Disables opt-in co-op by deleting {@code <runDir>/se64.coop}. Returns true if removed or absent. */
    public static boolean disableCoop(File runDir) {
        if (runDir == null) return true;
        File file = new File(runDir, COOP_CONFIG_FILE);
        return !file.exists() || file.delete();
    }

    /**
     * Starts {@code libse64_coop_sidecar.so} if {@code <runDir>/se64.coop} exists.
     * Returns {@code false} immediately (zero overhead) when solo / disabled.
     */
    public synchronized boolean start() {
        if (!isCoopEnabled(runDir)) return false;
        if (process != null && process.isAlive()) return true;

        if (nativeLibDir == null || nativeLibDir.isEmpty()) {
            logWarn("coop sidecar: nativeLibDir unavailable");
            return false;
        }
        File sidecarBin = new File(nativeLibDir, COOP_SIDECAR_LIB);
        if (!sidecarBin.isFile()) {
            logWarn("coop sidecar binary missing (optional): " + sidecarBin.getAbsolutePath());
            return false;
        }
        if (!sidecarBin.canExecute()) {
            logWarn("coop sidecar not executable: " + sidecarBin.getAbsolutePath());
            return false;
        }

        File configFile = new File(runDir, COOP_CONFIG_FILE);
        File stateDir = new File(socketDir, COOP_STATE_DIR);
        if (!stateDir.isDirectory() && !stateDir.mkdirs()) {
            logWarn("coop sidecar: cannot create state dir " + stateDir);
            return false;
        }
        File logFile = new File(runDir, COOP_SIDECAR_LOG);
        File sockFile = new File(socketDir, COOP_SOCKET_FILE);

        File pluginsFile = new File(runDir, "se64.plugins");
        java.util.List<String> cmd = new java.util.ArrayList<String>();
        cmd.add(sidecarBin.getAbsolutePath());
        cmd.add("--config");
        cmd.add(configFile.getAbsolutePath());
        cmd.add("--state-dir");
        cmd.add(stateDir.getAbsolutePath());
        if (pluginsFile.isFile() && pluginsFile.length() > 0) {
            cmd.add("--plugins-file");
            cmd.add(pluginsFile.getAbsolutePath());
        }
        ProcessBuilder pb = new ProcessBuilder(cmd);
        pb.directory(runDir);
        pb.environment().put("COOP_CLIENT_IPC_SOCKET", sockFile.getAbsolutePath());
        pb.redirectErrorStream(true);
        pb.redirectOutput(ProcessBuilder.Redirect.appendTo(logFile));

        try {
            process = pb.start();
            logInfo("coop sidecar started: bin=" + sidecarBin.getAbsolutePath()
                    + " config=" + configFile.getAbsolutePath()
                    + " stateDir=" + stateDir.getAbsolutePath()
                    + " log=" + logFile.getAbsolutePath());
            return true;
        } catch (IOException e) {
            logError("coop sidecar launch failed", e);
            process = null;
            return false;
        }
    }

    /** Restarts sidecar on Activity resume if {@code se64.coop} is still present and process is not running. */
    public synchronized boolean ensureRunning() {
        if (!isCoopEnabled(runDir)) {
            stop();
            return false;
        }
        return start();
    }

    public synchronized boolean isRunning() {
        return process != null && process.isAlive();
    }

    /** Cleanly terminates the sidecar process (SIGTERM -> short grace -> SIGKILL fallback). */
    public synchronized void stop() {
        Process p = process;
        process = null;
        if (p == null) return;
        try {
            if (p.isAlive()) {
                p.destroy();
                if (!p.waitFor(1500, TimeUnit.MILLISECONDS)) {
                    p.destroyForcibly();
                    p.waitFor(500, TimeUnit.MILLISECONDS);
                }
            }
            logInfo("coop sidecar stopped");
        } catch (InterruptedException e) {
            Thread.currentThread().interrupt();
            p.destroyForcibly();
        } catch (Throwable t) {
            logWarn("coop sidecar stop error: " + t.getMessage());
        }
    }

    private void logInfo(String msg) { if (logger != null) logger.info(msg); }
    private void logWarn(String msg) { if (logger != null) logger.warn(msg); }
    private void logError(String msg, Throwable t) { if (logger != null) logger.error(msg, t); }

    private static String sanitizeDisplayName(String raw) {
        if (raw == null) return "";
        StringBuilder sb = new StringBuilder();
        for (int i = 0; i < raw.length(); i++) {
            char c = raw.charAt(i);
            if (c < 0x20 || c == 0x7F) continue;
            sb.append(c);
        }
        String s = sb.toString().trim();
        byte[] utf8 = s.getBytes(StandardCharsets.UTF_8);
        if (utf8.length <= NAME_MAX_BYTES) return s;
        int len = NAME_MAX_BYTES;
        while (len > 0 && (utf8[len] & 0xC0) == 0x80) len--;
        return new String(Arrays.copyOf(utf8, len), StandardCharsets.UTF_8).trim();
    }

    private static boolean isValidHost(String s, boolean ipv6) {
        if (s.isEmpty() || s.length() > HOST_MAX) return false;
        if (ipv6) {
            boolean hasColon = false;
            for (int i = 0; i < s.length(); i++) {
                char c = s.charAt(i);
                boolean ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f')
                        || (c >= 'A' && c <= 'F') || c == ':' || c == '.';
                if (!ok) return false;
                if (c == ':') hasColon = true;
            }
            return hasColon;
        }
        char first = s.charAt(0), last = s.charAt(s.length() - 1);
        if (first == '.' || first == '-' || last == '.' || last == '-') return false;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            boolean ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
                    || (c >= 'A' && c <= 'Z') || c == '.' || c == '-';
            if (!ok) return false;
            if (c == '.' && i > 0 && s.charAt(i - 1) == '.') return false;
        }
        return true;
    }

    private static boolean isValidPort(String s) {
        if (s.isEmpty() || s.length() > 5 || s.charAt(0) == '0') return false;
        int port = 0;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            if (c < '0' || c > '9') return false;
            port = port * 10 + (c - '0');
        }
        return port >= 1 && port <= 65535;
    }

    private static boolean isValidToken(String s) {
        if (s.isEmpty() || s.length() > TOKEN_MAX) return false;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            boolean ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
                    || (c >= 'A' && c <= 'Z') || c == '-' || c == '_';
            if (!ok) return false;
        }
        return true;
    }

    private static boolean isValidWorld(String s) {
        if (s.isEmpty() || s.length() > WORLD_MAX) return false;
        if (s.charAt(0) == '.' || s.charAt(s.length() - 1) == '.') return false;
        for (int i = 0; i < s.length(); i++) {
            char c = s.charAt(i);
            boolean ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'z')
                    || (c >= 'A' && c <= 'Z') || c == '_' || c == '-' || c == '.';
            if (!ok) return false;
        }
        return true;
    }

    private static boolean isHex64(String s) {
        if (s == null || s.length() != 64) return false;
        for (int i = 0; i < 64; i++) {
            char c = s.charAt(i);
            boolean ok = (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F');
            if (!ok) return false;
        }
        return true;
    }
}
