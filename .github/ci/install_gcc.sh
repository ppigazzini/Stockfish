#!/bin/bash
# install_gcc.sh <version> [multilib]: install g++-<version> from Ubuntu's
# toolchain PPA and make cc, gcc, c++ and g++ name it.
#
# The PPA answers 503 for long stretches -- half of a run of probes on one
# afternoon -- and egor-tensin/setup-gcc makes one apt attempt it does not check:
# apt failed, the step passed, and the job died at the link naming a compiler
# that was not there (refish run 45172214197). So the packages a successful
# install fetched are left in gcc<version>-debs/ for the workflow to cache, a
# later run installs from there, and only a cold cache goes to the PPA, with apt
# retrying each fetch and the whole install retried after a growing pause. The
# result is the one setup-gcc gives: no recommended packages, links in
# /usr/local/bin.
set -euo pipefail

version=${1:?usage: install_gcc.sh <version> [multilib]}
packages=("g++-$version")
[ "${2:-}" != multilib ] || packages+=("g++-$version-multilib")
debs=${GITHUB_WORKSPACE:-$PWD}/gcc$version-debs
apt_get=(sudo env DEBIAN_FRONTEND=noninteractive apt-get -o Acquire::Retries=10)

if compgen -G "$debs/*.deb" > /dev/null \
   && "${apt_get[@]}" install -yq --no-install-recommends "$debs"/*.deb; then
    echo "GCC $version installed from the cached packages"
else
    rm -rf "$debs"
    for attempt in 1 2 3 4 5 6; do
        if sudo add-apt-repository --yes --no-update ppa:ubuntu-toolchain-r/test \
           && "${apt_get[@]}" update \
           && "${apt_get[@]}" -o APT::Keep-Downloaded-Packages=true \
                install -yq --no-install-recommends "${packages[@]}"; then
            break
        fi
        if [ "$attempt" = 6 ]; then
            echo "::error::GCC $version did not install from the toolchain PPA in 6 attempts"
            exit 1
        fi
        sleep $((attempt * 45))
    done
    mkdir -p "$debs"
    cp /var/cache/apt/archives/*.deb "$debs"/
fi

for link in cc:gcc gcc:gcc c++:g++ g++:g++; do
    sudo ln -sf "$(command -v "${link#*:}-$version")" "/usr/local/bin/${link%%:*}"
done
hash -r
g++ --version | head -1
[ "$(g++ -dumpversion | cut -d. -f1)" = "$version" ]
