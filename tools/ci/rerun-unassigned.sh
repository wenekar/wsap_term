#!/usr/bin/env bash
# Reruns a job of a completed workflow run if GitHub assigned no runner to it.
# Stops when a runner accepts the job, when a newer run of the workflow exists
# for the branch, or after three reruns.
# Usage: rerun-unassigned.sh RUN_ID
# Requires: gh, GITHUB_REPOSITORY, and a GH_TOKEN that can write Actions.
set -euo pipefail

run_id=$1
max_reruns=3
poll_seconds=30
api="repos/$GITHUB_REPOSITORY/actions"

IFS=$'\t' read -r workflow_id branch attempt < <(
    gh api "$api/runs/$run_id" --jq '[.workflow_id, .head_branch, .run_attempt] | @tsv')

attempt_jobs() {
    gh api "$api/runs/$run_id/attempts/$attempt/jobs" --jq "$1"
}

unassigned_job() {
    attempt_jobs 'first(.jobs[] | select(.conclusion == "cancelled" and
        (.runner_id // 0) == 0 and (.steps | length) == 0) | .id) // empty'
}

# A rerun of an older run would cancel the newer one through the concurrency
# group.
is_latest_run() {
    local latest
    latest=$(gh api --method GET "$api/workflows/$workflow_id/runs" \
        -f branch="$branch" -F per_page=1 --jq '.workflow_runs[0].id')
    [[ "$latest" == "$run_id" ]]
}

# The new attempt lists no jobs for a short time after a rerun request. A failed
# request counts as waiting.
waits_for_runner() {
    local waiting
    waiting=$(attempt_jobs '(.jobs | length) == 0 or
        any(.jobs[]; .status != "completed" and (.runner_id // 0) == 0)') || return 0
    [[ "$waiting" == true ]]
}

for ((rerun = 1; rerun <= max_reruns; rerun++)); do
    job=$(unassigned_job)
    if [[ -z "$job" ]]; then
        echo "Every job of attempt $attempt had a runner."
        exit 0
    fi
    if ! is_latest_run; then
        echo "A newer run exists for $branch."
        exit 0
    fi
    echo "Rerun $rerun of $max_reruns: job $job had no runner."
    gh api --method POST "$api/jobs/$job/rerun" --silent
    attempt=$((attempt + 1))
    sleep "$poll_seconds"
    while waits_for_runner; do
        sleep "$poll_seconds"
    done
done
