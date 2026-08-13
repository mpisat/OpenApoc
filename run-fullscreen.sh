#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
app_path="$script_dir/build/bin/OpenApoc.app"

if [[ ! -d "$app_path" ]]; then
	printf 'OpenApoc app not found: %s\n' "$app_path" >&2
	exit 1
fi

SDL_VIDEO_HIGHDPI_DISABLED=1 open -n "$app_path" --args \
	--Framework.Screen.Width=1728 \
	--Framework.Screen.Height=1117 \
	--Framework.Screen.Mode=fullscreen \
	--Framework.Screen.AutoScale=1 \
	"$@"
