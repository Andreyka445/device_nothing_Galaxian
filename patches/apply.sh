#!/usr/bin/env bash
set -euo pipefail

TOP="${1:-$(pwd)}"
PATCH_ROOT="$TOP/device/nothing/Galaxian/patches"

apply_repo_patches() {
    local repo_rel="$1"
    local patch_dir="$2"
    local repo_dir="$TOP/$repo_rel"

    if [ ! -d "$repo_dir/.git" ] && [ ! -f "$repo_dir/.git" ]; then
        return 0
    fi

    shopt -s nullglob
    local patches=("$patch_dir"/*.patch)
    shopt -u nullglob

    for p in "${patches[@]}"; do
        local name
        name="$(basename "$p")"
        if git -C "$repo_dir" apply --reverse --check "$p" >/dev/null 2>&1; then
            continue
        fi
        echo "[Galaxian] Applying $repo_rel: $name"
        if git -C "$repo_dir" am --3way --keep-cr "$p" >/dev/null 2>&1; then
            continue
        fi
        git -C "$repo_dir" am --abort >/dev/null 2>&1 || true
        if git -C "$repo_dir" apply --check "$p" >/dev/null 2>&1; then
            git -C "$repo_dir" apply "$p"
        else
            echo "[Galaxian] WARNING: Failed to apply $p to $repo_rel" >&2
        fi
    done
}

apply_repo_patches "frameworks/base" "$PATCH_ROOT/frameworks_base"
apply_repo_patches "external/drm_hwcomposer-upstream" "$PATCH_ROOT/external_drm_hwcomposer-upstream"
