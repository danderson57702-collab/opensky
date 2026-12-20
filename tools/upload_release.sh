#!/bin/bash
# Puts a beta's files on its GitHub release page (the tag's release, made by the data-tool workflow with the Windows
# installer on it): the programs, the Mac installer, the sums, and the release notes as its description. Files already
# there with the same name are replaced. Uses GitHub's own command-line tool (gh); the first time, it is installed with
# Homebrew and you sign in to GitHub in your browser (your sign-in stays with gh, not here).
#   tools/upload_release.sh beta-3
set -e
cd "$(dirname "$0")/.."
TAG="${1:?usage: tools/upload_release.sh beta-3}"
REPO_DIR="$HOME/code/opensky"   # (the public copy: its GitHub repository is the one uploaded to)
NOTES="docs/releases/$TAG.md"
FILES=(dist/OpenSKY_Native.vpk dist/OpenSKY-mac.zip dist/SHA256SUMS.txt) # (the native program only: the vitaGL one, opensky.vpk, is built but not shipped)
(cd dist && shasum -a 256 OpenSKY_Native.vpk OpenSKY-mac.zip > SHA256SUMS.txt) # (the sums of what is shipped)
for f in "${FILES[@]}" "$NOTES"; do
	[ -f "$f" ] || { echo "missing: $f"; exit 1; }
done
if ! command -v gh > /dev/null; then
	echo "Installing GitHub's command-line tool (gh) with Homebrew..."
	brew install gh
fi
if ! gh auth status > /dev/null 2>&1; then
	echo "Sign in to GitHub (choose GitHub.com, HTTPS, and log in with a web browser):"
	gh auth login --hostname github.com --git-protocol https --web
fi
REPO=$(cd "$REPO_DIR" && gh repo view --json nameWithOwner -q .nameWithOwner)
echo "Uploading to $REPO, release $TAG..."
gh release upload "$TAG" "${FILES[@]}" --clobber --repo "$REPO"
gh release edit "$TAG" --notes-file "$NOTES" --title "OpenSKY $TAG" --prerelease --repo "$REPO"
echo
gh release view "$TAG" --repo "$REPO" --json assets -q '.assets[] | "  " + .name + "  (" + (.size / 1048576 | floor | tostring) + " MB)"'
echo "Done: https://github.com/$REPO/releases/tag/$TAG"
