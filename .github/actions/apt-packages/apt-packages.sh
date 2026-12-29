#!/usr/bin/env bash
# Installs Ubuntu packages on a GitHub runner; action.yml calls it twice.
#
#   apt-packages.sh plan      which of $PACKAGES are missing, their cache key and
#                             the folder for their .debs
#   apt-packages.sh install   installs $MISSING from the .debs in $DIR, or
#                             downloads them first
#
# Ubuntu's servers sometimes send a few kB/s for many minutes. The runner's own
# apt settings (15 s without data, then the next server) don't catch that, so
# every try has a time limit here and the next try uses another server. Finished
# files are kept between tries.
set -euo pipefail

dir=${DIR:-}
limit=${APT_TRY_SECONDS:-90}
# The runner's apt sources all go through this list of servers
mirrors=/etc/apt/apt-mirrors.txt
ubuntu_sources=/etc/apt/sources.list.d/ubuntu.sources

plan() {
	local p packages hash missing=()
	read -ra packages <<<"${PACKAGES:?}"
	for p in $(printf '%s\n' "${packages[@]}" | sort -u); do
		if [ "$(dpkg-query -W -f='${db:Status-Status}' "$p" 2>/dev/null)" = installed ]; then
			echo "$p is already installed"
		else
			missing+=("$p")
		fi
	done
	echo "to install: ${missing[*]:-nothing}"
	# The image version is in the key because the .debs only fit the packages that
	# image came with. New images come about weekly, so the .debs stay fresh. This
	# script is in it because it decides what apt downloads.
	hash=$({ echo "${missing[*]:-}"; cat "${BASH_SOURCE[0]}"; } | sha256sum | cut -c1-16)
	{
		echo "missing=${missing[*]:-}"
		echo "dir=${RUNNER_TEMP:?}/apt-packages/$hash"
		echo "key=apt-${ImageOS:-unknown}-${ImageVersion:-unknown}-$(dpkg --print-architecture)-$hash"
	} >>"$GITHUB_OUTPUT"
}

# One time limit over both, so a slow package list counts too. Only Ubuntu's own
# list is fetched: the others on the runner have none of our packages. autoclean
# drops files from the last try that this server has in another version.
download() {
	local only=()
	[ ! -f "$ubuntu_sources" ] ||
		only=(-o "Dir::Etc::sourcelist=$ubuntu_sources" -o Dir::Etc::sourceparts=/dev/null)
	# shellcheck disable=SC2016
	sudo timeout -k 5 "$limit" bash -c '
		dir=$1 n=$2; shift 2
		apt-get update "${@:1:n}" &&
			apt-get autoclean -o "Dir::Cache::archives=$dir" &&
			apt-get install -y --download-only -o "Dir::Cache::archives=$dir" \
				-o APT::Sandbox::User=root "${@:n+1}"
	' apt-packages "$dir" "${#only[@]}" "${only[@]}" "$@"
}

# The .debs are the whole set apt chose, recommended packages included. Without
# package sources apt can't download anything here, where nothing limits the time.
# There are none when another package already provides what was asked for.
install_debs() {
	compgen -G "$dir/*.deb" >/dev/null || return 0
	sudo apt-get install -y --no-install-recommends -o APT::Sandbox::User=root \
		-o Dir::Etc::sourcelist=/dev/null -o Dir::Etc::sourceparts=/dev/null "$dir"/*.deb
}

install() {
	local server packages
	read -ra packages <<<"${MISSING:?}"
	mkdir -p "${dir:?}"
	if compgen -G "$dir/*.deb" >/dev/null; then
		if install_debs; then return; fi
		echo "::warning::The cached packages don't install, downloading them again"
		sudo rm -rf "$dir"
		mkdir -p "$dir"
	fi
	for server in '' https://archive.ubuntu.com/ubuntu/ https://mirrors.edge.kernel.org/ubuntu/; do
		if [ -n "$server" ]; then
			echo "::warning::Couldn't get Ubuntu's packages (the limit is $limit seconds), trying $server"
			echo "$server" | sudo tee "$mirrors" >/dev/null
		fi
		if download "${packages[@]}"; then
			# apt's lock and unfinished files don't belong in the cache
			sudo rm -rf "$dir/partial" "$dir/lock"
			install_debs
			return
		fi
	done
	echo "::error::No package server delivered in time"
	return 1
}

"${1:?plan or install}"
