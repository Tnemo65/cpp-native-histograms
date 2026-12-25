#!/bin/bash
# Saves test output to the "results" branch. Usage: publish.sh <folder> <one line about the outcome>
set -e
new=$(cd "$1" && pwd)
for try in 1 2 3 4 5; do  # another job may push at the same moment
  out=$(mktemp -d); cd "$out"
  git init -q -b results
  git remote add origin "https://x-access-token:$TOKEN@github.com/$GITHUB_REPOSITORY.git"
  git fetch -q --depth 1 origin results && git reset -q --hard FETCH_HEAD || true
  mkdir -p "$GITHUB_REF_NAME"
  for d in "$new"/*/; do n=$(basename "$d"); rm -rf "${GITHUB_REF_NAME:?}/$n"; cp -r "$d" "$GITHUB_REF_NAME/$n"; done
  echo "$2. Commit $GITHUB_SHA, run $GITHUB_RUN_ID" > "$GITHUB_REF_NAME/run_${2%% *}.txt"
  git add -A
  git -c user.name="github-actions[bot]" -c user.email="41898282+github-actions[bot]@users.noreply.github.com" \
    commit -q -m "Results for $GITHUB_REF_NAME at ${GITHUB_SHA:0:7}: $2"
  git push -q origin results && exit 0
  sleep $((RANDOM % 10 + 2))
done
exit 1
