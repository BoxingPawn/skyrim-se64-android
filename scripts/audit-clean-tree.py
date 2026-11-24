#!/usr/bin/env python3
"""Pre-release IP, binary, and privacy audit for the public GitHub repository.

Fails with exit code 1 if any copyrighted game binary/asset, compiled artifact,
private host path, internal infrastructure name, or private LAN IP is found.
"""
import re
import sys
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent

FORBIDDEN_EXTS = {
    ".exe", ".dll", ".so", ".apk", ".idsig", ".bsa", ".esm", ".esp", ".esl",
    ".ess", ".skse", ".dxbc", ".keystore", ".jks", ".pem", ".key", ".o", ".a",
    ".jpg", ".jpeg", ".png", ".webp", ".bmp", ".dds", ".nif", ".hkx", ".fuz",
    ".xwm", ".wav", ".bik",
}

FORBIDDEN_PATTERNS = [
    (re.compile(r"/mnt/cache|/mnt/user|/srv/plum"), "internal mount path"),
    (re.compile(r"Zwischenspeicher|zwaetschgebox", re.I), "internal host/share name"),
    (re.compile(r"skyrim-agents|skyrim-hostengine|android-app-creator-app"), "internal build infra"),
    (re.compile(r"192\.168\.1\.(104|124|177)|10\.10\.10\."), "private LAN IP"),
    (re.compile(r"-----BEGIN (RSA |EC |OPENSSH )?PRIVATE KEY-----"), "private key material"),
]

SKIP_DIRS = {".git", "work", "out", "build", "gog", "target", "__pycache__"}

# Self-exemption: this audit script defines the forbidden regexes themselves.
SELF_REL = Path("scripts/audit-clean-tree.py")

# Explicitly allowlisted project-owned launcher icons & curated README screenshots.
ALLOWED_ICON_PATTERNS = (
    re.compile(r"^engine/android/app/src/main/res/mipmap-[a-z0-9-]+/ic_launcher[a-z0-9_]*\.png$"),
    re.compile(r"^docs/icon\.png$"),
    re.compile(r"^docs/screenshots/[0-9]{2}-[a-z0-9-]+\.jpg$"),
)


def is_allowed_icon(rel: Path) -> bool:
    s = rel.as_posix()
    return any(p.match(s) for p in ALLOWED_ICON_PATTERNS)


def main() -> int:
    errors = []
    file_count = 0
    for p in sorted(REPO.rglob("*")):
        if not p.is_file():
            continue
        rel = p.relative_to(REPO)
        if any(part in SKIP_DIRS for part in rel.parts):
            continue
        file_count += 1
        if is_allowed_icon(rel):
            continue
        if p.suffix.lower() in FORBIDDEN_EXTS:
            errors.append(f"FORBIDDEN_EXT: {rel}")
            continue
        if rel == SELF_REL:
            continue
        try:
            text = p.read_text(encoding="utf-8", errors="ignore")
        except OSError as exc:
            errors.append(f"READ_ERR: {rel}: {exc}")
            continue
        for pat, label in FORBIDDEN_PATTERNS:
            m = pat.search(text)
            if m:
                errors.append(f"FORBIDDEN_{label.upper().replace(' ', '_')}: {rel} ({m.group(0)!r})")

    if errors:
        print(f"AUDIT FAILED ({len(errors)} findings across {file_count} files):", file=sys.stderr)
        for e in errors[:100]:
            print("  -", e, file=sys.stderr)
        return 1

    print(f"AUDIT PASS: {file_count} files verified clean (0 forbidden binaries, 0 private paths/IPs/keys)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
