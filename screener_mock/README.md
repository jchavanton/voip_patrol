# screener mock

A far end that behaves like a call screener, for testing a caller's
detection of it end to end. Each scenario is a fixed timeline, played by a
plain `accept`: no recording of a real call is used, every phrase is
synthesized (Piper, `en_US-amy-medium`).

| scenario | timeline (seconds into the answer) | hangup |
|---|---|---|
| `screener_pickup` | 0.5 prompt "hi, if you record your name…" · 4 s gap · 10.2 "thanks, please stay on the line" · **15 s hold** · 27.5 "hello?" · 29.8 "hi, this is Sam speaking" | 36 |
| `screener_voicemail` | same up to the hold · 10 s hold · 22.5 "i'm sorry, the person you're calling is not available" · 26.4 "please leave a message after the tone" · beep | 35 |
| `human` | 0.5 "hello, this is Sam speaking, who's calling?" | 13 |
| `voicemail` | 0.5 "you have reached the voicemail of Sam…" · beep | 14 |

`<scenario>.json` holds the exact phrase offsets.

Details that matter to a detector:

- **Holds and gaps are exact digital zero**, not low-level noise. With VAD
  off (voip_patrol's default) they still go out as RTP, PCMU `0xFF`,
  which is what an iPhone sends while the screening runs.
- **Every phrase is followed by at least 0.3 s of silence, most by 1.5 s
  or more**, and each WAV ends on at least 5 s of it, so a streaming
  recognizer finalizes the last phrase before the hangup.
- **The file player loops**, so each `hangup` is under its WAV's length.
  Change one and check the other.

## Run it

From the repo root, since the `<play>` paths are relative:

```sh
./voip_patrol --port 5060 --conf screener_mock/screener_pickup.xml --output screener.json
```

`account="default"` answers any number, after 2 s of ringing. One
scenario per run: restart with another XML to switch.

## Change it

Edit the timelines in `gen.sh` and run it; it rewrites the WAVs and the
JSON. New wording needs a new `phrases/<name>.wav` (8 kHz mono 16-bit) and
its line in `phrases.txt`.
