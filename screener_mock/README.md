# screener mock

A far end that behaves like a call screener, for testing a caller's
detection of it end to end. Each scenario is a fixed timeline, played by a
plain `accept`: no recording of a real call is used, every phrase is
synthesized (Piper, `en_US-amy-medium`).

| scenario | timeline (seconds into the answer) |
|---|---|
| `screener_pickup` | 0.5 prompt "hi, if you record your name…" · 4 s gap · 10.2 "thanks, please stay on the line" · **15 s hold** · 27.5 "hello?" · 29.8 "hi, this is Sam speaking" |
| `screener_voicemail` | same up to the hold · 10 s hold · 22.5 "i'm sorry, the person you're calling is not available" · 27.2 "please leave a message after the tone" · beep |
| `human` | 0.5 "hello, this is Sam speaking, who's calling?" |
| `voicemail` | 0.5 "you have reached the voicemail of Sam…" · beep |

Every WAV is padded with exact-zero silence to 38 s, and every XML hangs
up at 37 s. `<scenario>.json` holds the exact phrase offsets.

Details that matter to a detector:

- **Holds and gaps are exact digital zero**, not low-level noise. With VAD
  off (voip_patrol's default) they still go out as RTP, PCMU `0xFF`,
  which is what an iPhone sends while the screening runs.
- **Phrases meant as separate utterances are at least 1.2 s apart**, twice
  a typical endpoint's 0.6 s of trailing silence; 0.4 s merged two of them
  over the PSTN. Each WAV ends on at least 5 s of silence, so a streaming
  recognizer finalizes the last phrase before the hangup.
- **The file player loops**, so `hangup` must stay under the WAV length
  (`LENGTH` in `gen.sh`). Change one and check the other.

## Run it

From the repo root, since the `<play>` paths are relative:

```sh
./voip_patrol --port 5060 --conf screener_mock/screener_pickup.xml --output screener.json
```

`account="default"` answers any number, after 2 s of ringing. Each
`<scenario>.xml` serves one scenario. `all.xml` serves all four on one
accept, chosen by the called user (`sip:human@…` gets `human`); it needs
`<play called="…">`.

## Change it

Edit the timelines in `gen.sh` and run it; it rewrites the WAVs and the
JSON. New wording needs a new `phrases/<name>.wav` (8 kHz mono 16-bit) and
its line in `phrases.txt`.
