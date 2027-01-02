#!/bin/sh
# Copyright (c) Meta Platforms, Inc. and affiliates.
#
# Licensed under the Apache License, Version 2.0 (the "License");
# you may not use this file except in compliance with the License.
# You may obtain a copy of the License at
#
#     http://www.apache.org/licenses/LICENSE-2.0
#
# Unless required by applicable law or agreed to in writing, software
# distributed under the License is distributed on an "AS IS" BASIS,
# WITHOUT WARRANTIES OR CONDITIONS OF ANY KIND, either express or implied.
# See the License for the specific language governing permissions and
# limitations under the License.

# Regenerates components/muse/fonts/muse_font_done_{56,44,36}.c: the
# pam.done_card headline sizes, Montserrat Medium subset to the card charset
# (A-Z a-z 0-9, space, + - . , : and the apostrophe), 2 bpp to fit the 64 KB
# flash budget. Converted from the Montserrat-Medium.ttf LVGL ships with the
# options LVGL's own builds use. Needs npx (Node.js) and LVGL's source
# (LVGL_DIR, else the ESP-IDF component manager's copy).
set -eu

HERE="$(cd "$(dirname "$0")/../.." && pwd)"
if [ -z "${LVGL_DIR:-}" ]; then
    LVGL_DIR=$(ls -d "$HERE"/managed_components/lvgl__lvgl \
        "$HOME"/Library/Caches/Espressif/ComponentManager/*/lvgl__lvgl_9.6.0* \
        "$HOME"/.cache/Espressif/ComponentManager/*/lvgl__lvgl_9.6.0* 2>/dev/null | head -1)
fi
TTF="$LVGL_DIR/scripts/generators/built_in_font/Montserrat-Medium.ttf"
[ -f "$TTF" ] || TTF="$LVGL_DIR/scripts/built_in_font/Montserrat-Medium.ttf"
[ -f "$TTF" ] || { echo "no Montserrat-Medium.ttf under LVGL_DIR=$LVGL_DIR" >&2; exit 1; }
TMP="$(mktemp -d)"
trap 'rm -rf "$TMP"' EXIT
# space, ', + , - . then 0-9 and :, A-Z, a-z
RANGE="0x20,0x27,0x2B-0x2E,0x30-0x3A,0x41-0x5A,0x61-0x7A"
for size in 56 44 36; do
    OUT="$HERE/components/muse/fonts/muse_font_done_$size.c"
    npx -y lv_font_conv@1.5.3 --font "$TTF" --size "$size" --bpp 2 \
        --no-compress --no-prefilter --force-fast-kern-format \
        --format lvgl --lv-font-name "muse_font_done_$size" -r "$RANGE" -o "$TMP/font.c"
    {
        printf '/* Muse done-card font (tools/muse/gen_done_card_fonts.sh): Montserrat Medium %s px,\n' "$size"
        printf ' * 2 bpp, subset to A-Z a-z 0-9 space + - . , : and the apostrophe, for the\n'
        printf ' * pam.done_card headline (CONFIG_MUSE_PAM_DONE_CARD). Montserrat: SIL Open Font\n'
        printf " * License 1.1. Don't edit: regenerate. */\n"
        sed -e 's|#include "lvgl/lvgl.h"|#include "lvgl.h"|' -e "s|$TTF|Montserrat-Medium.ttf|g" \
            -e "s|$TMP/||g" "$TMP/font.c"
    } > "$OUT"
    echo "wrote $OUT"
done
