#!/bin/bash
# Each case runs in a private PID namespace, so ramguard can only see (and kill) its dummies.
hog='import os,signal,sys,time
if sys.argv[1]=="stubborn": signal.signal(signal.SIGTERM, signal.SIG_IGN)
os.fork()
x=bytearray(60<<20); time.sleep(60)'

if [ "$1" = inner ]; then # inner KIND ANSWERS EXPECTED_SURVIVORS EXPECTED_QUESTIONS [NOTIFY]
	python3 -c "$hog" "$2" & pid=$!
	sleep 2
	if [ "$6" ]; then # fake notify-send: records the question, prints $3 as the clicked button
		dir=$(mktemp -d); trap 'rm -r "$dir"' EXIT
		printf '#!/bin/bash\necho "${@: -1}" >> %s/asked\nprintf "%s"\n' "$dir" "$3" > "$dir/notify-send"
		chmod +x "$dir/notify-send"
		PATH=$dir:$PATH timeout 8 ./ramguard -n 1 > /dev/null
		out=$(cat "$dir/asked")
	else
		out=$(printf "$3" | timeout 15 ./ramguard 1)
	fi
	left=$(grep -l '^State:.[^Z]' $(grep -l '^Name:.python3' /proc/[0-9]*/status) 2>/dev/null | wc -l)
	asked=$(grep -o 'Kill python3' <<<"$out" | wc -l)
	[[ $left = "$4" && $asked = "$5" && $out == *"pid $pid, 12"?" MB"* ]] && exit
	echo "FAIL: $2 '$3': $left left, $asked asked"; echo "$out"; exit 1
fi

for bad in "" 0 100 8x; do
	./ramguard $bad 2>/dev/null
	[ $? = 2 ] || { echo "FAIL: accepted '$bad'"; exit 1; }
done
jobs=()
t() { unshare -Urpf --mount-proc "$0" inner "$@" & jobs+=($!); }
t normal   'n\n'       2 1 # "no" kills nothing and does not nag
t normal   'y\n'       1 2 # still over the limit, so it asks about the leftover child
t stubborn 'y\nn\n'    2 1 # declining the force kill leaves it alone
t stubborn 'y\ny\n'    1 2
t normal   'kill\\n'   0 2 notify # button kills parent, then leftover child
t normal   'no\\n'     2 1 notify
t normal   ''          2 1 notify # dismissed
rc=0
for j in "${jobs[@]}"; do wait "$j" || rc=1; done
[ $rc = 0 ] && echo PASS
exit $rc
