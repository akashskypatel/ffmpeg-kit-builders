#!/usr/bin/env bash

# shellcheck disable=SC2317,SC2129,SC1091,SC2120,SC2035,SC2016,SC2310,SC2155,SC2154,SC2034,2250,2249,2312,2292

if (( BASH_VERSINFO[0] < 4 )); then
    for bash in /opt/homebrew/bin/bash /usr/local/bin/bash; do
        if [[ -x "$bash" ]]; then
            exec "$bash" "$0" "$@"
        fi
    done

    echo "GNU Bash 4+ is required." >&2
    exit 1
fi

: "${LOG_FILE:=/dev/null}"

set -euo pipefail

script_dir="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
repo_root="$(cd "$script_dir/.." && pwd)"
SCRIPTDIR="${SCRIPTDIR:-$script_dir}"

if [[ $# -lt 3 || $# -gt 4 ]]; then
	echo "Usage: $0 <platform> <arch> <workflow_name|artifact_pattern> [--self|--artifact|--artifact-pattern|--batch]" >&2
	exit 2
fi

source "${SCRIPTDIR}/function.sh"

platform="$1"
arch="$2"
workflow_name="$3"
mode="${4:-}"
workspace="${GITHUB_WORKSPACE:-$repo_root}"
build_force="${WORKFLOW_FORCE_SELF:-false}"
requested_step="${WORKFLOW_REQUESTED_STEP:-}"
seen_steps_file="${WORKFLOW_SEEN_STEPS_FILE:-${GITHUB_WORKSPACE:-${repo_root}}/workflow-seen-steps.log}"
repo="${GITHUB_REPOSITORY:-"$(get_github_owner)/$(get_github_repo)"}"
if [[ -z "$repo" ]]; then
	repo="$(git -C "$repo_root" config --get remote.origin.url 2>/dev/null | gsed -E 's#^git@github.com:##; s#^https://github.com/##; s#\.git$##')"
fi
if [[ -z "$repo" ]]; then
	echo "GITHUB_REPOSITORY must be set or remote.origin.url must point to GitHub" >&2
	exit 1
fi

echo ""
echo "==================================="
echo "workflow-get-deps:"
echo "platform: $platform"
echo "arch: $arch"
echo "workflow_name: $workflow_name"
echo "mode: $mode"
echo "workspace: $workspace"
echo "build_force: $build_force"
echo "requested_step: $requested_step"
echo "seen_steps_file: $seen_steps_file"
echo "repo: $repo"
echo "==================================="

get_workflow_seen_steps() {
	local seen="${WORKFLOW_SEEN_STEPS:-}"
	if [[ -f "$seen_steps_file" ]]; then
		seen="${seen} $(tr '\n' ' ' < "$seen_steps_file")"
	fi
	seen="${seen//,/ }"
	printf '%s\n' "$seen"
}

workflow_step_seen() {
	local key="$1"
	local raw="${2:-$key}"
	local seen
	seen="$(get_workflow_seen_steps)"
	[[ " $seen " == *" $key "* || " $seen " == *" $raw "* ]]
}

mark_workflow_step_seen() {
	local key="$1"
	local seen
	mkdir -p "$(dirname "$seen_steps_file")"
	if [[ ! -f "$seen_steps_file" ]] || ! grep -Fxq "$key" "$seen_steps_file"; then
		printf '%s\n' "$key" >> "$seen_steps_file"
	fi
	seen="$(get_workflow_seen_steps | xargs)"
	export WORKFLOW_SEEN_STEPS="$seen"
	if [[ -n "${GITHUB_ENV:-}" ]]; then
		printf 'WORKFLOW_SEEN_STEPS=%s\n' "$seen" >> "$GITHUB_ENV"
	fi
}

# repo = owner/repo_name
repo_name="${repo#*/}"

case "$platform" in
	iphonesimulator)
		deps_platform="ios"
		;;
    appletvsimulator)
        deps_platform="appletvos"
        ;;
	*)
		deps_platform="$platform"
		;;
esac

deps_file="${script_dir}/deps-${deps_platform}.sh"
if [[ ! -f "$deps_file" ]]; then
	echo "Dependency declaration file not found for platform '${platform}': ${deps_file}" >&2
	exit 1
fi

# shellcheck source=/dev/null
source "$deps_file"

# Download the dependency ZIPs together. The existing self-artifact path
# extracts them in build order, including when a missing step must build locally.
if [[ "$mode" == "--batch" ]]; then
	batch_dir="${WORKFLOW_DEPENDENCY_DOWNLOAD_DIR:?Batch download directory is required}"
	read -r -a dependency_items <<< "$workflow_name"
	declare -a patterns=()
	declare -A queued=()
	for dependency in "${dependency_items[@]}"; do
		if [[ "$dependency" != build_* ]]; then
			echo "Invalid dependency build step: $dependency" >&2
			exit 2
		fi
		if [[ -n "${queued[$dependency]:-}" ]] || workflow_step_seen "${platform}-${arch}:${dependency}" "$dependency"; then
			continue
		fi
		queued["$dependency"]=1
		patterns+=(--pattern "${platform}-${arch}-${dependency#build_}.zip")
	done
	if [[ ${#patterns[@]} -gt 0 ]]; then
		echo "Downloading dependency assets for ${platform}-${arch} in one batch"
		if ! github_gh release download "${platform}-${arch}-deps" --repo "$repo" \
			"${patterns[@]}" --dir "$batch_dir" --clobber >>"$LOG_FILE" 2>&1; then
			echo "Failed to download dependency batch for ${platform}-${arch}" >&2
			exit 3
		fi
	fi
	exit 0
fi

if [[ "$mode" == "--artifact-pattern" ]] && truthy "$build_force"; then
	echo "Force rebuild requested; skipping self dependency release lookup for ${workflow_name} on ${platform}-${arch}"
	exit 4
fi

if [[ "$mode" == "--artifact" || "$mode" == "--artifact-pattern" ]]; then
	dependencies="$workflow_name"
elif [[ "$mode" == "--self" ]]; then
	if truthy "$build_force" && [[ -n "$requested_step" && "$workflow_name" == "$requested_step" ]]; then
		echo "Force rebuild requested; skipping self dependency release lookup for ${workflow_name} on ${platform}-${arch}"
		exit 4
	fi
	dependencies="$workflow_name"
else
	dependencies="${SUB_DEPENDENCIES[$workflow_name]-}"
fi

if [[ -z "$dependencies" ]]; then
	echo "No release dependencies declared for ${workflow_name} on ${platform}-${arch}"
	exit 0
fi

if [[ "$mode" == "--artifact-pattern" ]]; then
	dependency_items=("$workflow_name")
else
	read -r -a dependency_items <<< "$dependencies"
fi

libraries_dir="${workspace}/prebuilt/${platform}-${arch}/libraries"
release_tag="${platform}-${arch}-deps"
release_name="${platform}-${arch}-dependencies"
mkdir -p "$libraries_dir"

for dependency in "${dependency_items[@]}"; do
	if [[ "$mode" == "--artifact-pattern" ]]; then
		asset_pattern="${platform}-${arch}-${dependency}.zip"
	else
		dep="${dependency#build_}"
		asset_pattern="${platform}-${arch}-${dep}.zip"
		seen_key="${platform}-${arch}:${dependency}"

		if workflow_step_seen "$seen_key" "$dependency"; then
			echo "Skipping dependency ${dependency} for ${platform}-${arch}; already present in WORKFLOW_SEEN_STEPS"
			continue
		fi
	fi

	echo "Fetching from release '${release_name}' (${release_tag}) using asset pattern '${asset_pattern}'"

	download_dir="$(mktemp -d "${RUNNER_TEMP:-/tmp}/workflow-get-deps.XXXXXX")"
	if [[ "$mode" == "--self" && -n "${WORKFLOW_DEPENDENCY_DOWNLOAD_DIR:-}" ]]; then
		# Link just this asset into the existing per-step staging directory.
		# A missing asset returns the same status as an unsuccessful download.
		cached_archive="${WORKFLOW_DEPENDENCY_DOWNLOAD_DIR}/${asset_pattern}"
		if [[ ! -s "$cached_archive" ]]; then
			echo "Dependency artifact is not available in batch: ${asset_pattern}" >&2
			rm -rf "$download_dir"
			exit 3
		fi
		echo "Using cached dependency artifact: $asset_pattern"
		ln -s "$cached_archive" "$download_dir/$asset_pattern"
	elif ! github_gh release download "$release_tag" \
		--repo "$repo" \
		--pattern "$asset_pattern" \
		--dir "$download_dir" >>"$LOG_FILE" 2>&1; then
		echo "Failed to download dependency artifact pattern: ${asset_pattern}" >&2
		rm -rf "$download_dir"
		exit 3
	fi

	archive_found=false
	for archive_path in "$download_dir"/*.zip; do
		[[ -f "$archive_path" ]] || continue
		archive_found=true
		asset_name="$(basename "$archive_path")"
		dep="${asset_name#"${platform}-${arch}-"}"
		dep="${dep%.zip}"

		if [[ "$mode" == "--artifact-pattern" ]]; then
			dependency_name="$dep"
			seen_key="${platform}-${arch}:${dependency_name}"
			if workflow_step_seen "$seen_key" "$dependency_name"; then
				echo "Skipping dependency ${dependency_name} for ${platform}-${arch}; already present in WORKFLOW_SEEN_STEPS"
				continue
			fi
		else
			dependency_name="$dependency"
		fi

		if [[ ! -s "$archive_path" ]]; then
			echo "Downloaded dependency artifact is empty: ${asset_name}" >&2
			rm -rf "$download_dir"
			exit 3
		fi

		extract_dir="$libraries_dir"
		if [[ "$mode" == "--artifact" || "$mode" == "--artifact-pattern" ]]; then
			extract_dir="${workspace}/prebuilt/${platform}-${arch}/${dep}"
			rm -rf "$extract_dir"
			mkdir -p "$extract_dir"
		fi

		if [[ "$asset_name" == "${platform}-${arch}-ffmpeg-"*.zip ]]; then
			echo "Extracting ffmpeg archive detected: ${archive_path}"
			dir_name="${asset_name#"${platform}-${arch}-"}"
			dir_name="${dir_name%.zip}"
			extract_dir="${workspace}/prebuilt/${platform}-${arch}/${dir_name}"
			rm -rf "$extract_dir"
			mkdir -p "$extract_dir"
		fi

		staging_dir="$(mktemp -d)"
		echo "Unzipping archive: $archive_path to $staging_dir"
		# Use the native ZIP-capable libarchive extractor on macOS to
		# preserve symbolic links without disabling archive path checks.
		if [[ "$(uname -s)" == "Darwin" ]]; then
			extract_cmd=(/usr/bin/tar -xf "$archive_path" -C "$staging_dir")
		else
			extract_cmd=(unzip -oq "$archive_path" -d "$staging_dir")
		fi
		if ! "${extract_cmd[@]}"; then
			echo "Failed to extract dependency artifact: ${asset_name}" >&2
			rm -rf "$staging_dir" "$download_dir"
			if [[ "$mode" == "--self" && -n "${WORKFLOW_DEPENDENCY_DOWNLOAD_DIR:-}" ]]; then
				rm -f "$cached_archive"
			fi
			exit 3
		fi
		echo "Archive extracted successfully"

		if [[ "$repo_root" != "/__w/${repo_name}/${repo_name}" &&
			"$repo_root" != "/Users/runner/work/${repo_name}/${repo_name}" &&
			"$repo_root" != "/Users/runner/${repo_name}/${repo_name}" ]]; then

			repo_root_sed="$(
				printf '%s\n' "$repo_root" |
					gsed -e 's/[\/&|]/\\&/g'
			)"

			find "$staging_dir" -type f -exec grep -Iq . {} \; -exec gsed -i \
					-e "s|/__w/${repo_name}/${repo_name}|${repo_root_sed}|g" \
					-e "s|/Users/runner/work/${repo_name}/${repo_name}|${repo_root_sed}|g" \
					-e "s|/Users/runner/${repo_name}/${repo_name}|${repo_root_sed}|g" {} +
			
			find "$staging_dir" -type l -print0 | while IFS= read -r -d '' link; do
				old_target=$(readlink "$link")
				
				new_target=$(echo "$old_target" | gsed \
					-e "s|/__w/${repo_name}/${repo_name}|${repo_root_sed}|g" \
					-e "s|/Users/runner/work/${repo_name}/${repo_name}|${repo_root_sed}|g" \
					-e "s|/Users/runner/${repo_name}/${repo_name}|${repo_root_sed}|g")
				
				if [ "$old_target" != "$new_target" ]; then
					ln -sfn "$new_target" "$link"
				fi
			done
		fi

		cp -a "$staging_dir"/. "$extract_dir"/
		rm -rf "$staging_dir"
		chmod -R a+rwx "$extract_dir"

		mark_workflow_step_seen "$seen_key"
	done

	if [[ "$archive_found" != "true" ]]; then
		echo "No dependency artifacts downloaded for pattern: ${asset_pattern}" >&2
		rm -rf "$download_dir"
		exit 3
	fi

	rm -rf "$download_dir"
done

exit 0
