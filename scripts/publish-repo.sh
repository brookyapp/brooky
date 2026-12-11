#!/bin/bash
# publish-repo.sh REPO SOURCE MESSAGE — makes the main branch of the GitHub
# repository REPO (owner/name) hold exactly the files in the folder SOURCE, in
# one commit with MESSAGE. `make publish` uses it for the site and the
# Homebrew tap, which are published from here and never edited by hand.
#
# Pushes with gh's credentials, so it needs only `gh auth login`.

set -euo pipefail

repo=${1:?usage: publish-repo.sh REPO SOURCE MESSAGE}
source=${2:?usage: publish-repo.sh REPO SOURCE MESSAGE}
message=${3:?usage: publish-repo.sh REPO SOURCE MESSAGE}
[ -d "$source" ] || { echo "No folder $source." >&2; exit 1; }

checkout="build/publish/${repo#*/}"
rm -rf "${checkout:?}"
mkdir -p "$(dirname "$checkout")"

git_gh() { git -c credential.helper= -c 'credential.helper=!gh auth git-credential' "$@"; }

# A new repository has no commits yet, and cloning it says so; that is fine.
git_gh clone --quiet --depth 1 "https://github.com/$repo.git" "$checkout" 2>/dev/null
find "$checkout" -mindepth 1 -maxdepth 1 ! -name .git -exec rm -rf {} +
ditto "$source" "$checkout"

cd "$checkout"
git add --all
if git rev-parse --verify --quiet HEAD >/dev/null && git diff --cached --quiet; then
    echo "$repo: nothing changed."
    exit 0
fi
git commit --quiet -m "$message"
git_gh push --quiet origin HEAD:main
echo "$repo: published $(git rev-parse --short HEAD)."
