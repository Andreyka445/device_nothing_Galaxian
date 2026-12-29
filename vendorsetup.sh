# Automatically apply Galaxian out-of-tree UDFPS patches on envsetup
if [ -n "${ANDROID_BUILD_TOP:-}" ]; then
    _galaxian_top="$ANDROID_BUILD_TOP"
else
    _galaxian_top="$(gettop 2>/dev/null || pwd)"
fi
if [ -x "$_galaxian_top/device/nothing/Galaxian/patches/apply.sh" ]; then
    bash "$_galaxian_top/device/nothing/Galaxian/patches/apply.sh" "$_galaxian_top"
fi
unset _galaxian_top
