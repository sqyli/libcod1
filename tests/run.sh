#!/bin/sh
# Runs the cases of tests/conformance.list: all, or with ONLY="tag[,tag...]" those having any of
# the tags. Every case runs (a failure doesn't stop the rest); each one's output goes to
# build/run/<n>.log, its result and time to the console, the failures again at the end.
# usage: [ONLY=hud,menu] tests/run.sh [list]
cd "$(dirname "$0")/.." || exit 1
LIST=${1:-tests/conformance.list}
LOGS=build/run
rm -rf "$LOGS" && mkdir -p "$LOGS"
want=$(echo "$ONLY" | tr ',' ' ')
n=0 ran=0 failed=
start=$(date +%s)
while IFS= read -r line; do
	case $line in '#'* | '') continue ;; esac
	n=$((n + 1))
	tags=$(echo "${line%%|*}" | tr ',' ' ') cmd=${line#*| }
	if [ -n "$want" ]; then
		hit=
		for w in $want; do for t in $tags; do [ "$w" = "$t" ] && hit=1; done; done
		[ -z "$hit" ] && continue
	fi
	ran=$((ran + 1))
	t0=$(date +%s)
	sh -c "$cmd" >"$LOGS/$n.log" 2>&1 </dev/null
	rc=$?
	secs=$(($(date +%s) - t0))
	result=$(grep -aE "^FAIL|RMSE|differ" "$LOGS/$n.log" | tail -1)
	if [ $rc = 0 ]; then
		printf 'ok   %3d %4ds  %s\n' $n $secs "$(echo "$cmd" | cut -c1-90)"
	else
		printf 'FAIL %3d %4ds  %s\n           %s (build/run/%d.log)\n' $n $secs "$(echo "$cmd" | cut -c1-90)" "$result" $n
		failed="$failed $n"
	fi
done <"$LIST"
echo "$ran cases in $(($(date +%s) - start))s, $(echo $failed | wc -w) failed${failed:+:$failed}"
[ -z "$failed" ]
