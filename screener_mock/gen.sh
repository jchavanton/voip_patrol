#!/bin/sh
# Assemble the screener-mock scenario WAVs from the phrases in phrases/.
#
# Each timeline item is a phrase name, "sil:<seconds>" for digital silence
# (exact zero samples, like an iOS hold), or "beep:<seconds>" for a 1 kHz
# voicemail tone. Output: <scenario>.wav, 8 kHz mono 16-bit, and
# <scenario>.json, the timeline: each phrase's text and start offset in
# seconds, for checking what the far side heard and when.
#
# The phrases were rendered once with Piper (en_US-amy-medium); to change
# the wording, re-render phrases/<name>.wav at 8 kHz and rerun this.
#
# Every scenario is padded with silence to the same LENGTH, so one accept
# can serve them all (<play called="...">) under a single hangup: the
# player loops, and a shorter file would restart before the hangup.
set -eu
LENGTH=${LENGTH:-38}
cd "$(dirname "$0")"
tmp=$(mktemp -d)
trap 'rm -rf "$tmp"' EXIT

build() {
	out=$1; shift
	i=0; parts=""; at=0; tl=""
	for item in "$@"; do
		i=$((i + 1)); p="$tmp/$(printf %03d $i).wav"
		case $item in
		sil:*)  sox -D -n -r 8000 -c 1 -b 16 "$p" trim 0 "${item#sil:}" ;;
		beep:*) sox -D -n -r 8000 -c 1 -b 16 "$p" synth "${item#beep:}" sine 1000 vol 0.3 ;;
		*)      cp "phrases/$item.wav" "$p"
			text=$(grep "^$item|" phrases.txt | cut -d'|' -f2- | sed 's/"/\\"/g')
			tl="$tl${tl:+,}
  {\"phrase\": \"$item\", \"at\": $at, \"text\": \"$text\"}" ;;
		esac
		at=$(echo "$at + $(soxi -D "$p")" | bc | sed 's/^\./0./')
		parts="$parts $p"
	done
	# shellcheck disable=SC2086
	sox -D $parts "$out.wav" pad 0 "$(echo "$LENGTH - $at" | bc)"
	printf '{"scenario": "%s", "seconds": %s, "phrases": [%s\n]}\n' \
		"$out" "$(soxi -D "$out.wav")" "$tl" > "$out.json"
	rm -f $parts
	printf '%-20s %ss\n' "$out" "$(soxi -D "$out.wav")"
}

# Screener, then the callee picks up after a 15 s hold.
build screener_pickup  sil:0.5 screen_prompt sil:4 screen_hold sil:15 \
	pickup_hello sil:1.5 pickup_name sil:5

# Screener, then the callee does not answer: voicemail after a 10 s hold.
build screener_voicemail sil:0.5 screen_prompt sil:4 screen_hold sil:10 \
	screen_unavail sil:1.2 vm_after_screen sil:0.3 beep:1 sil:6

# A person answers directly.
build human sil:0.5 human_greet sil:10

# A plain voicemail greeting.
build voicemail sil:0.5 vm_greet sil:0.3 beep:1 sil:8
