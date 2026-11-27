#!/bin/sh
# Publishes a release on Gitea through its API (called by .gitea/workflows/release.yml; the Windows twin of "upload" is scripts\release.ps1).
#   prepare <tag>             : finds the tag's Release or creates it as a draft (body = annotated tag message; prerelease if the tag
#                               contains "-"), writes its id (id=...) to $GITHUB_OUTPUT.
#   upload <tag> <id> <dir>   : attaches the dir's new-omikron-* packages, replacing those with the same name (job rerun), and writes
#                               their SHA-256 (sha256=<digest>  <name>, separated by ";") to $GITHUB_OUTPUT.
#   checksums <id> <expected> : downloads the attached packages again, checks their digests against those of the jobs that built them
#                               ("upload" format, separated by ";") and attaches SHA256SUMS (sha256sum format).
#   publish <id>              : takes the Release out of draft, once the three packages and SHA256SUMS are attached.
# Variables: RELEASE_API (.../api/v1/repos/<owner>/<repo>) and RELEASE_TOKEN. Requires: curl, python3.
set -eu

: "${RELEASE_API:?RELEASE_API is not set}"
: "${RELEASE_TOKEN:?RELEASE_TOKEN is not set}"

# api <method> <path> [curl options...]: prints the response, fails on an HTTP error code.
api() {
  method=$1
  path=$2
  shift 2
  curl -sS --fail-with-body -X "$method" -H "Authorization: token $RELEASE_TOKEN" "$@" "$RELEASE_API$path"
}

# attach <id> <file>: attaches the file to the Release, replacing any asset with the same name.
attach() {
  name=$(basename "$2")
  api GET "/releases/$1/assets" | python3 -c 'import json, sys; [print(a["id"]) for a in json.load(sys.stdin) if a["name"] == sys.argv[1]]' "$name" |
    while read -r asset; do
      api DELETE "/releases/$1/assets/$asset" >/dev/null
    done
  api POST "/releases/$1/assets?name=$name" -F "attachment=@$2" >/dev/null
  echo "Attached: $name"
}

sha256() {
  python3 -c 'import hashlib, sys; print(hashlib.sha256(open(sys.argv[1], "rb").read()).hexdigest())' "$1"
}

case "${1:-}" in
  prepare)
    tag=$2
    # Info.plist and the .exe version info carry PROJECT_VERSION: the tag must match it (a "-..." prerelease suffix is allowed).
    project=$(sed -n 's/^project(new-omikron VERSION \([0-9.]*\).*/\1/p' CMakeLists.txt)
    core=${tag#v}
    core=${core%%-*}
    if [ "$core" != "$project" ]; then
      echo "Tag $tag does not match project(VERSION $project) in CMakeLists.txt" >&2
      exit 1
    fi
    status=$(curl -sS -o release.json -w '%{http_code}' -H "Authorization: token $RELEASE_TOKEN" "$RELEASE_API/releases/tags/$tag")
    if [ "$status" = 404 ]; then
      git tag -l --format='%(contents)' "$tag" >notes.txt
      python3 - "$tag" >request.json <<'EOF'
import json, sys
tag = sys.argv[1]
print(json.dumps({"tag_name": tag, "name": "new-omikron " + tag[1:], "body": open("notes.txt", encoding="utf-8").read().strip(),
                  "draft": True, "prerelease": "-" in tag}))
EOF
      api POST /releases -H 'Content-Type: application/json' --data-binary @request.json >release.json
    elif [ "$status" != 200 ]; then
      echo "Release for $tag: HTTP $status" >&2
      cat release.json >&2
      exit 1
    fi
    id=$(python3 -c 'import json; print(json.load(open("release.json"))["id"])')
    echo "Release for $tag: $id"
    echo "id=$id" >>"$GITHUB_OUTPUT"
    ;;

  upload)
    tag=$2
    id=$3
    dir=$4
    found=0
    for file in "$dir"/new-omikron-*; do
      [ -f "$file" ] || continue
      name=$(basename "$file")
      # The package version comes from `git describe` (cmake/version.cmake): it must be the tag's, without "+..." or ".dirty".
      case "$name" in
        "new-omikron-${tag#v}-"*) ;;
        *) echo "$name does not carry the version of $tag" >&2; exit 1 ;;
      esac
      attach "$id" "$file"
      sums="${sums:+$sums;}$(sha256 "$file")  $name"
      found=1
    done
    if [ "$found" = 0 ]; then
      echo "No package in $dir" >&2
      exit 1
    fi
    echo "sha256=$sums" >>"$GITHUB_OUTPUT"
    ;;

  checksums)
    id=$2
    rm -rf sums sums.list
    mkdir sums
    api GET "/releases/$id/assets" |
      python3 -c 'import json, sys; [print(a["name"] + "\t" + a["browser_download_url"]) for a in json.load(sys.stdin) if a["name"] != "SHA256SUMS"]' >sums.list
    tab=$(printf '\t')
    while IFS=$tab read -r name url; do
      curl -sSfL -H "Authorization: token $RELEASE_TOKEN" -o "sums/$name" "$url"
    done <sums.list
    # The downloaded copies must be the ones the jobs built: a truncated or altered upload is rejected here, before publishing.
    python3 - "$3" sums <<'EOF'
import hashlib, os, sys
expected = {}
for entry in filter(None, sys.argv[1].split(";")):
    digest, name = entry.split("  ", 1)
    expected[name] = digest
names = sorted(os.listdir(sys.argv[2]))
lines, failed = [], False
for name in names:
    digest = hashlib.sha256(open(os.path.join(sys.argv[2], name), "rb").read()).hexdigest()
    if expected.get(name) != digest:
        print(f"{name}: digest {digest}, expected {expected.get(name, 'none')}", file=sys.stderr)
        failed = True
    lines.append(f"{digest}  {name}\n")
for name in sorted(set(expected) - set(names)):
    print(f"{name}: missing from the Release", file=sys.stderr)
    failed = True
if failed:
    sys.exit(1)
open(os.path.join(sys.argv[2], "SHA256SUMS"), "w", newline="\n").writelines(lines)
sys.stdout.writelines(lines)
EOF
    attach "$id" sums/SHA256SUMS
    ;;

  publish)
    api PATCH "/releases/$2" -H 'Content-Type: application/json' --data '{"draft": false}' >/dev/null
    echo "Release $2 published"
    ;;

  *)
    echo "Usage: scripts/release.sh prepare <tag> | upload <tag> <id> <dir> | checksums <id> <expected> | publish <id>" >&2
    exit 2
    ;;
esac
