#!/usr/bin/env bash
set -euo pipefail

script_dir="$(cd -- "$(dirname -- "${BASH_SOURCE[0]}")" && pwd)"
app_path="$script_dir/build/bin/OpenApoc.app"
data_path="$script_dir/data"
cd_path="$data_path/cd.iso"
save_path="$script_dir/saves"

if [[ ! -f "$cd_path" ]]; then
	cd_path="$script_dir/../OpenApoc/data/cd.iso"
fi

if [[ ! -d "$app_path" ]]; then
	printf 'OpenApoc app not found: %s\n' "$app_path" >&2
	exit 1
fi

if [[ ! -f "$cd_path" ]]; then
	printf 'X-COM: Apocalypse CD image not found. Expected one of:\n' >&2
	printf '  %s\n' "$data_path/cd.iso" "$script_dir/../OpenApoc/data/cd.iso" >&2
	exit 1
fi

cd "$script_dir"
mkdir -p "$save_path"

SDL_VIDEO_HIGHDPI_DISABLED=1 open -n "$app_path" --args \
	--Framework.Data="$data_path" \
	--Framework.CD="$cd_path" \
	--Game.Save.Directory="$save_path" \
	--Logger.FileLevel=3 \
	--Logger.dialogLevel=0 \
	--Framework.Screen.Width=1728 \
	--Framework.Screen.Height=1117 \
	--Framework.Screen.Mode=fullscreen \
	--Framework.Screen.AutoScale=1 \
	"$@"
