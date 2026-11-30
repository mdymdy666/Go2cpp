#!/usr/bin/env bash
# 备份 data/ 到 data/backup-<ts>/，然后清空 data/（保留所有 backup-* 目录）。
# 用法：bash scripts/reset_data.sh [--dry-run]
set -euo pipefail

ROOT="$(cd "$(dirname "${BASH_SOURCE[0]}")/.." && pwd)"
DATA="$ROOT/data"
TS="$(date +%Y%m%d-%H%M%S)"
DRY_RUN=0
[ "${1:-}" = "--dry-run" ] && DRY_RUN=1

mkdir -p "$DATA"

if [ -z "$(find "$DATA" -mindepth 1 -maxdepth 1 ! -name 'backup-*' -print -quit)" ]; then
    echo "data/ 已是空目录（仅有 backup-*），无需备份"
else
    BK="$DATA/backup-$TS"
    if [ "$DRY_RUN" -eq 1 ]; then
        echo "[dry-run] 将备份以下内容到 $BK:"
        find "$DATA" -mindepth 1 -maxdepth 1 ! -name 'backup-*' -printf '  %f\n'
    else
        mkdir -p "$BK"
        find "$DATA" -mindepth 1 -maxdepth 1 ! -name 'backup-*' \
            -exec mv -t "$BK" {} +
        echo "已备份到 $BK"
    fi
fi

# 先统计再建目录，避免把刚 mkdir 的 media/ 算进「剩余条目」。
REMAIN="$(find "$DATA" -mindepth 1 -maxdepth 1 ! -name 'backup-*' | wc -l)"
if [ "$DRY_RUN" -eq 0 ]; then
    mkdir -p "$DATA/media/videos" "$DATA/media/covers" "$DATA/media/avatars"
fi
echo "data/ 已清空：剩余非备份条目 ${REMAIN} 个（仅保留 backup-*）"
