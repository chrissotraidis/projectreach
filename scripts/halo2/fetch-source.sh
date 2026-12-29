#!/usr/bin/env bash
# Fetches the pinned kirklandsig/halo2-decompiled revision into ignored ref/halo2-decompiled/.
# Safe to run repeatedly: two fetches always land on the exact commit in config/halo2-engine.lock.json.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
LOCK="${HALO2_LOCK_FILE:-$ROOT/config/halo2-engine.lock.json}"
DEST="${HALO2_SOURCE_DIR:-$ROOT/ref/halo2-decompiled}"

read -r URL REV <<EOF
$(python3 - "$LOCK" <<'PY'
import json, sys
data = json.load(open(sys.argv[1]))
url = data['url']
rev = data['revision']
if len(rev) != 40 or any(c not in '0123456789abcdef' for c in rev.lower()):
    raise SystemExit(f"invalid full commit SHA in {sys.argv[1]}: {rev}")
print(url, rev)
PY
)
EOF

if [ -n "${HALO2_REV:-}" ]; then
    REV="$HALO2_REV"
fi

mkdir -p "$(dirname "$DEST")"

if [ ! -d "$DEST/.git" ]; then
    git init -q "$DEST"
    git -C "$DEST" remote add origin "$URL"
else
    CURRENT_URL=$(git -C "$DEST" remote get-url origin 2>/dev/null || true)
    if [ "$CURRENT_URL" != "$URL" ]; then
        git -C "$DEST" remote set-url origin "$URL"
    fi
fi

if [ -n "$(git -C "$DEST" status --porcelain --untracked-files=no 2>/dev/null || true)" ]; then
    echo "Halo 2 upstream checkout at $DEST has local edits; preserve them before fetching" >&2
    exit 1
fi

HEAD_REV=$(git -C "$DEST" rev-parse HEAD 2>/dev/null || true)
if [ "$HEAD_REV" != "$REV" ]; then
    if ! git -C "$DEST" cat-file -e "${REV}^{commit}" 2>/dev/null; then
        git -C "$DEST" fetch --no-tags --depth 1 origin "$REV"
    fi
    git -C "$DEST" checkout --detach -q "$REV"
fi

ACTUAL=$(git -C "$DEST" rev-parse HEAD)
if [ "$ACTUAL" != "$REV" ]; then
    echo "Expected $REV in $DEST, got $ACTUAL" >&2
    exit 1
fi
echo "$ACTUAL"
