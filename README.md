[![Docker Pulls](https://img.shields.io/docker/pulls/jchavanton/voip_patrol.svg)](https://hub.docker.com/r/jchavanton/voip_patrol/)

# VoIP Patrol
![GitHub Logo](VP_Logo_1200px-11th_Airborne_Division.patch_small2.jpg)

> ⚠ **1.0 is a breaking release.** Scenario XML written for 0.x will not run unchanged. The old `play`, `play_dtmf`, `generate_tones`, and `detect_tone`+`tones` attributes have been replaced. See [Migration to version 1.x](#migration-to-version-1x) for the full old → new mapping.

## VoIP signaling and media test automation
Designed to automate end2end and or integration tests.

VoIP patrol will follow a scenario in XML format and will output results in JSON.

Each line in the output file is a separate JSON structure, note that the entire file is not a valid JSON file,
this is because VoIP patrol will output results as they become available.

It is possible to test many scenarios that are not easy to test manually like a re-invite with a new codec.

### Docker quick start
[quick start with docker](QUICK_START.md)


### Linux Debian building from sources
[see commands in Dockerfile](docker/Dockerfile)

### Load test example
[load test example](load_test/LOAD_TEST.md)

### run
```
./voip_patrol --help
```

### Example: making a test call
```xml
<config>
  <actions>
    <action type="call" label="us-east-va"
            transport="tls"
            expected_cause_code="200"
            caller="15147371787@noreply.com"
            callee="12012665228@target.com"
            to_uri="+12012665228@target.com"
            max_duration="20" hangup="16"
            username="VP_ENV_USERNAME"
            password="VP_ENV_PASSWORD"
            rtp_stats="true"
    >
        <x-header name="X-Foo" value="Bar"/>
    </action>
    <!-- note: param value starting with VP_ENV_ will be replaced by environment variables -->
    <!-- note: rtp_stats will include RTP transmission statistics -->
    <!-- note: x-header tag inside an action will append an header -->
    <action type="wait" complete="true"/>
  </actions>
</config>
```
### Sample JSON output
```json
{
  "2": {
    "label": "us-east-va",
    "start": "17-07-2018 00:00:05",
    "end": "17-07-2018 00:00:24",
    "action": "call",
    "from": "15147371787",
    "to": "12012665228",
    "result": "PASS",
    "expected_cause_code": 200,
    "cause_code": 200,
    "reason": "Normal call clearing",
    "callid": "7iYDFukJr-9BOLOmWg.7fZyHZeZUAwao",
    "transport": "TLS",
    "peer_socket": "34.226.136.32:5061",
    "duration": 16,
    "expected_duration": 0,
    "max_duration": 20,
    "hangup_duration": 16,
    "rtp_stats_0": {
      "rtt": 0,
      "remote_rtp_socket": "10.250.7.88:4028",
      "codec_name": "PCMU",
      "clock_rate": "8000",
      "Tx": {
        "jitter_avg": 0,
        "jitter_max": 0,
        "pkt": 816,
        "kbytes": 127,
        "loss": 0,
        "discard": 0,
        "mos_lq": 4.5,
        "level_peak": 81,
        "level_avg": 24,
        "voice_frames": 97,
        "samples": 150,
        "player_level_peak": 81,
        "player_level_avg": 24,
        "player_voice_frames": 97,
        "player_samples": 150
      },
      "Rx": {
        "jitter_avg": 0,
        "jitter_max": 0,
        "pkt": 813,
        "kbytes": 127,
        "loss": 0,
        "discard": 0,
        "mos_lq": 4.5,
        "level_peak": 78,
        "level_avg": 15,
        "voice_frames": 71,
        "samples": 150
      }
    }
  }
}
```

### Signal-level sampling

Set `energy_stats="true"` on a `call` or `accept` action.

| field | meaning |
|---|---|
| `level_peak` | maximum sampled level over the call (0..255) |
| `level_avg` | arithmetic mean of all samples |
| `voice_frames` | count of samples whose level exceeded the voice threshold (3) |
| `samples` | total number of samples taken (~10 Hz × duration_sec) |

| level  | approx dBov | typical signal |
|-------:|------------:|----------------|
| 0..3   |  < −70      | digital silence / mute (below the voice-frame threshold) |
| 8      |     −64     | low-level comfort noise, breath |
| 16     |     −56     | quiet room noise |
| 32     |     −48     | distant / whispered speech |
| 64     |     −39     | soft speech |
| 96     |     −31     | quiet conversational voice |
| 120    |     −26     | **ITU-T P.56 nominal active speech level** |
| 128    |     −25     | normal conversational voice |
| 160    |     −18     | loud / emphatic voice |
| 192    |     −12     | shouting |
| 224    |      −6     | near-clip / screaming into the handset |
| 255    |       0     | digital full scale (clipping) |

### Example: starting a TLS server
```bash
./voip_patrol \
   --port 5060 \ # TLS port is this +1 (i.e. 5061)
   --conf "xml/tls_server.xml" \
   --tls-calist "tls/ca_list.pem" \
   --tls-privkey "tls/key.pem" \
   --tls-cert "tls/certificate.pem" \
   --tls-verify-server \
```

```xml
<config>
  <actions>
     <!-- note: default is the "catch all" account,
          else account as to match called number -->
    <action type="accept"
            account="default"
            hangup="5"
            code="200" reason="YES"
            ring_duration="5">
      <play type="file" value="voice_ref_files/f.wav"/>
      <play type="dtmf" value="0123456789#*"/>
    </action>
    <!-- DTMF will be sent using RFC2833 -->
    <!-- note: wait for new incoming calls
               forever and generate test results -->
    <action type="wait" ms="-1"/>
  </actions>
</config>
```

### Example: accepting calls and checking for specific header
```xml
<config>
  <actions>
    <action type="accept"
            account="default"
            hangup="5"
            code="200" reason="OK"
    >
        <check-header name="Min-SE"/>
        <check-header name="X-Foo" value="Bar"/>
    </action>
    <action type="wait" ms="-1"/>
  </actions>
</config>
```

### Example: accepting calls and checking for specific header with exact match or regular expression and no match on other
```xml
<config>
  <actions>
    <action type="accept"
            account="default"
            hangup="5"
            code="200" reason="OK"
    >
        <check-header name="Min-SE"/>
        <!-- Check that a header exists -->
        <check-header name="X-Foo" value="Bar"/>
        <!-- Check that a header exists and have a specific value -->
        <check-header name="From" regex="^.*sip:\+1234@example\.com"/>
        <!-- Check that a header exists and matches a specific regex -->
        <check-header name="To" regex="^.*sip:\+5678@example\.com" fail_on_match="true"/>
        <!-- Check that a header exists and NOT matches a specific regex -->
        <check-header name="RURI" regex="^INVITE\ sip:\d{5}@(\d{1,3}\.){3}\d{1,3}:\d{1,5};.*transport=[a-zA-Z]{3};.*"/>
        <!-- Not really a header, but allows to check the Request URI on an incoming INVITE-->
    </action>
    <action type="wait" ms="-1"/>
  </actions>
</config>
```

### Example: accepting calls and searching the message with a regular expression
```xml
<config>
  <actions>
    <action type="accept"
            account="default"
            hangup="5"
            code="200" reason="OK"
    >
        <check-message method="INVITE" regex="m=audio(.*)RTP/AVP 0 8.*"/>
        <!-- searching for pcmu pcma in the SDP -->
    </action>
    <action type="wait" ms="-1"/>
  </actions>
</config>
```

### Example: making tests calls with wait_until
Scenario execution is sequential and non-blocking.
We can use “wait” command with previously set “wait_until” params
to control parallel execution.

```
Call States
NULL : Before INVITE is sent or received
CALLING : After INVITE is sent
INCOMING : After INVITE is received.
EARLY : After response with To tag.
CONNECTING : After 2xx is sent/received.
CONFIRMED : After ACK is sent/received.
DISCONNECTED
```
```xml
<config>
  <actions>
    <action type="call" label="call#1"
            transport="udp"
            wait_until="CONFIRMED"
            expected_cause_code="200"
            caller="15148888888@noreply.com"
            callee="12011111111@target.com"
    />
    <!-- note: will wait until all tests pass wait_until state -->
    <action type="wait"/>
    <action type="call" label="call#2"
            transport="udp"
            wait_until="CONFIRMED"
            expected_cause_code="200"
            caller="15147777777@noreply.com"
            callee="12012222222@target.com"
    />
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### Example: testing registration
```xml
<config>
  <actions>
    <!-- note: proxy param to send to a proxy -->
    <action type="register" label="register target.com"
            transport="udp"
            account="VP_ENV_USERNAME"
            username="VP_ENV_USERNAME"
            password="VP_ENV_PASSWORD"
            proxy="172.16.7.1"
            registrar="target.com"
            expected_cause_code="200"
    />
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### Example: re-invite with new codec
```xml
<config>
    <actions>
        <action type="codec" disable="all"/>
        <action type="codec" enable="pcma" priority="250"/>
        <action type="codec" enable="pcmu" priority="248"/>

        <!-- call that will last 12 seconds and re-invite every 2 seconds -->
        <action type="call"
            wait_until="CONFIRMED"
            expected_cause_code="200"
            caller="16364990640@125.22.198.115"
            callee="12349099229@sip.mydomain.com"
            max_duration="55" hangup="12"
            username="65454659288" password="adaadzWidD7T"
            re_invite_interval="2"
            rtp_stats="true"
        />
        <action type="wait"/> <!-- this will wait until the call is confirmed -->
        <action type="codec" disable="pcma"/>
        <!-- re-invite will now use pcmu forcing a new session -->
        <action type="wait" ms="3000"/> <!-- this will wait 3 seconds -->
        <action type="codec" enable="pcma" priority="250"/>
        <!-- re-invite will now use pcma forcing a new session -->

        <action type="wait" complete="true"/> <!-- Wait until the calls are disconnected -->
    </actions>
</config>
```

### Example: Overwriting local contact header
```xml
<config><actions>
    <action type="codec" disable="all"/>
    <action type="codec" enable="pcma" priority="250"/>
    <action type="codec" enable="gsm" priority="249"/>
    <action type="codec" enable="pcmu" priority="248"/>

    <action type="call"
        transport="udp"
        caller="+15147371787@fakecustomer.xyz"
        callee="+911@edgeproxy1"
        transport="udp"
        username="20255655"
        password="qntzhpbl"
        rtp_stats="true"
        late_start="false"
        force_contact="sip:+15147371787@10.10.2.5:5777"
        hangup="5">

    <play type="file" value="/git/voip_patrol/voice_ref_files/reference_8000_12s.wav"/>
    <x-header name="Foo" value="Bar"/>
    </action>
    <action type="wait" complete="true" />
</actions></config>
```

### Example: hangup on tone detection
Detects US ringback (440Hz + 480Hz) during early media and hangs up as soon as
the tone is observed for ~60ms. Useful to verify that a carrier returns
ringback within a target PDD, without staying on the call after.

```xml
<config>
  <actions>
    <action type="call"
            transport="udp"
            caller="2012772903@us-east-va.sip.flowroute.com"
            callee="5144496444@us-east-va.sip.flowroute.com"
            username="VP_ENV_USERNAME"
            password="VP_ENV_PASSWORD"
            expected_cause_code="487"
            max_duration="20"
            hangup="15"
            detect_tone="440,480"/>
    <action type="wait" complete="true"/>
  </actions>
</config>
```
Result JSON gets:
```json
"tone_detected": 1,
"tone_detected_ms": 120
```
where `tone_detected_ms` is the time from when audio came up (first early-media
SDP) to detection — detection starts immediately with early media, **before** the
call is answered, so `tone_detected_ms` can exceed the connected call duration
and may fire on in-band ringback or IVR prompts heard before answer.
`expected_cause_code="487"` because the call is cancelled by voip_patrol once
the tone fires, so the carrier returns *Request Terminated*.

#### Detect without hanging up
Add `hangup_on_tone="false"` to keep the call running to its normal end while
still recording the detection in the result JSON.

```xml
<action type="call"
        ...
        hangup="20"
        detect_tone="440,480"
        hangup_on_tone="false"/>
```

#### Detecting other call-progress tones
`detect_tone` takes a comma-separated list of frequencies (Hz) that must all
be present at once. Up to 4 simultaneous frequencies are supported.

```xml
<!-- US dial tone (350 + 440 Hz) -->
<action type="call" ... detect_tone="350,440"/>

<!-- US busy / reorder (480 + 620 Hz) -->
<action type="call" ... detect_tone="480,620"/>

<!-- 1004 Hz milliwatt test tone (single frequency) -->
<action type="call" ... detect_tone="1004"/>
```

### Example: WAIT action
#### wait forever:
```xml
<action type="wait" ms="-1"/>
```
#### wait until you receive a certain amount of calls
```xml
<action type="accept" call_count="x" ... />
<action type="wait" complete="true"/>
```
#### wait 5 seconds or one call
```xml
<action type="accept" call_count="1" ... />
<action type="wait" ms="5000"/>
```

### Sample JSON output RTP stats report with multiples sessions
#### one block is generated everytime a session is created
```json
{
 "rtp_stats_0": {
      "rtt": 0,
      "remote_rtp_socket": "10.250.7.88:4028",
      "codec_name": "PCMA",
      "clock_rate": "8000",
      "Tx": {
        "jitter_avg": 0,
        "jitter_max": 0,
        "pkt": 105,
        "kbytes": 16,
        "loss": 0,
        "discard": 0,
        "mos_lq": 4.5
      },
      "Rx": {
        "jitter_avg": 0,
        "jitter_max": 0,
        "pkt": 104,
        "kbytes": 16,
        "loss": 0,
        "discard": 0,
        "mos_lq": 4.5
      }
    },
    "rtp_stats_1": {
      "rtt": 0,
      "remote_rtp_socket": "10.250.7.89:40230",
      "codec_name": "PCMU",
      "clock_rate": "8000",
      "Tx": {
        "jitter_avg": 0,
        "jitter_max": 0,
        "pkt": 501,
        "kbytes": 78,
        "loss": 0,
        "discard": 0,
        "mos_lq": 4.5
      },
      "Rx": {
        "jitter_avg": 0,
        "jitter_max": 0,
        "pkt": 501,
        "kbytes": 78,
        "loss": 0,
        "discard": 0,
        "mos_lq": 4.5
      }
    }
}
```
### Example: email reporting
```xml
<config>
  <actions>
    <action type="alert"
     email="jchavanton+vp@gmail.com"
     email_from="test@voip-patrol.org"
     smtp_host="smtp://gmail-smtp-in.l.google.com:25"
    />
    <!-- add more test actions here ...  -->
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### accept command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| ring_duration | int | ringing duration in seconds |
| early_media | bool | if "true" 183 with SDP and early media is used |
| timer | string | control SIP session timers, possible values are : inactive, optional, required or always |
| code | int | SIP cause code to return must be >100 and <700 |
| reason | string | SIP reason phrase for the response |
| account | string | Account will be used if it matches the user part of an incoming call RURI or "default" will catch all |
| response_delay | int | ms delay before reponse is sent, useful to test timeouts and race conditions |
| call_count | int | The amount of calls to receive to consider the command completed, default -1 (considered completed) |
| transport | string | Force a specific transport for all messages on accepted calls, default to all transport available |
| max_duration | int | max call duration in seconds (test failure if exceeded) |
| wait_until | string | call state to wait for before unblocking <NULL,CALLING,INCOMING,EARLY,CONNECTING,CONFIRMED,DISCONNECTED> |
| re_invite_interval | int | Interval in seconds at which a re-invite with SDP will be sent |
| min_mos | float | minimum acceptable MOS score for the call to PASS |
| rtp_stats | bool | if "true" the json report will include a report on RTP transmission |
| energy_stats | bool | if "true" the json report will include a signal level stats |
| srtp | string | Comma-separated values of the following "sdes" - add SDES support, "dtls" - add DTLS-SRTP support, "force" - make SRTP mandatory |
| late_start | bool | if "true" no SDP will be included in the 200 OK and will result in a late offer in ACK |
| hangup | int | call duration in second before hangup |
| force_contact | string | local contact header will be overwritten by the given string |
| label | string | test description or label |
| record | bool | if "true" the call will be recorded once connected, written under the directory passed via `--record-dir` (default `/voice_files/`) |
| record_tx | bool | if "true" the audio sent to the far end is also recorded once connected, to `record_<call-id>_<contact>_tx.wav` next to the inbound `..._rec.wav`. Taps the active `<play type="file"/>` or `<play type="tones"/>` source; logs a warning and records nothing when no `<play>` audio source is set |
| record_early | bool | if "true" the call will be recorded when early media starts, written under `--record-dir`. If call is answered after, recording will continue in the same file |
| detect_tone | string | comma-separated frequencies (Hz) the tone detector must observe simultaneously (AND), max 4. Example: `detect_tone="440,480"` (US ringback). Empty or absent = detection disabled. Detection starts immediately when early media comes up (before answer), so in-band ringback or pre-answer IVR tones can trigger it. Reported in the result JSON as `tone_detected` and `tone_detected_ms` (ms from early-media up to detection; can exceed the connected call duration) |
| hangup_on_tone | bool | if "true" (default) the call is hung up once the tone is detected; set to "false" to keep the call running and only record the detection in the result JSON |

Audio playback and DTMF are configured via `<play>` sub-tags on the `<action>` (see the `<play>` section below). Default when no `<play>` is given: emit nothing on the outbound audio and send no DTMF.

### call command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| timer | string | control SIP session timers, possible values are : inactive, optional, required or always |
| proxy | string | ip/hostname of a proxy where to send the call |
| caller | string | From header user@host, only used if from is not specified |
| from | string | overrides caller for the From header user@host |
| display_name | string | From and Contact header display name, example: "Alice" |
| callee | string | request URI user@host (also used in the To header unless to_uri is specified) |
| to_uri | string | user@host part of the URI in the To header |
| transport | string | force a specific transport <tcp,udp,tls,sips,tcp6,udp6,tls6,sips6> |
| expected_cause_code | int | expected SIP response code, defaults to 200 |
| wait_until | string | call state to wait for before unblocking <NULL,CALLING,INCOMING,EARLY,CONNECTING,CONFIRMED,DISCONNECTED> |
| max_duration | int | max call duration in seconds (test failure if exceeded) |
| max_ringing_duration | int | max ringing duration in seconds before cancel, default 60 |
| min_mos | float | minimum acceptable MOS score for the call to PASS |
| re_invite_interval | int | Interval in seconds at which a re-invite with SDP will be sent |
| rtp_stats | bool | if "true" the json report will include a report on RTP transmission |
| energy_stats | bool | if "true" the json report will include a signal level stats |
| srtp | string | Comma-separated values of the following "sdes" - add SDES support, "dtls" - add DTLS-SRTP support, "force" - make SRTP mandatory. Note, if you don't specify "force", call would be made with plain RTP. If you specify both "sdes" and "dtls", DTLS-SRTP would be used regardless of order. |
| late_start | bool | if "true" no SDP will be included in the INVITE and will result in a late offer in 200 OK/ACK |
| record | bool | if "true" the call will be recorded once connected, written under the directory passed via `--record-dir` (default `/voice_files/`) |
| record_tx | bool | if "true" the audio sent to the far end is also recorded once connected, to `record_<call-id>_<contact>_tx.wav` next to the inbound `..._rec.wav`. Taps the active `<play type="file"/>` or `<play type="tones"/>` source; logs a warning and records nothing when no `<play>` audio source is set |
| record_early | bool | if "true" the call will be recorded when early media starts, written under `--record-dir`. If call is answered after, recording will continue in the same file |
| detect_tone | string | comma-separated frequencies (Hz) the tone detector must observe simultaneously (AND), max 4. Example: `detect_tone="440,480"` (US ringback). Empty or absent = detection disabled. Detection starts immediately when early media comes up (before answer), so in-band ringback or pre-answer IVR tones can trigger it. Reported in the result JSON as `tone_detected` and `tone_detected_ms` (ms from early-media up to detection; can exceed the connected call duration) |
| hangup_on_tone | bool | if "true" (default) the call is hung up once the tone is detected; set to "false" to keep the call running and only record the detection in the result JSON |
| force_contact | string | local contact header will be overwritten by the given string |
| early_cancel | int | ms after early media when a CANCEL is sent |
| hangup | int | call duration in second before hangup |
| repeat | int | do this call multiple times |
| repeat_interval | int | ms to sleep between calls when `repeat` > 0, to avoid flooding the remote peer. Default 0 (no spacing). |
| username | string | authentication username, account name, From/To/Contact header user part |
| password | string | authentication password |
| realm | string | authentication realm, defaults to "*" |
| label | string | test description or label |

### &lt;play&gt; sub-tag (accept and call)

Audio playback and DTMF for an `<action type="accept"/>` or `<action type="call"/>` are configured by zero or more `<play>` child tags. Supported `type` values:

| type | value | description |
| ---- | ----- | ----------- |
| file | path | wav file to play once the call is connected. If `value` is omitted, defaults to `voice_ref_files/reference_8000.wav` |
| tones | spec | synthesize tones with PJSIP's built-in generator (looped). Format: `freq1[+freq2][,on_ms[,off_ms]]`. Examples: `440+480,2000,4000` (US ringback), `480+620,500,500` (busy), `350+440` (dial tone, 1000 ms on, continuous), `1000` (single 1 kHz test tone) |
| silence | (ignored) | emit nothing on the outbound audio stream |
| dtmf | digits | DTMF symbols to send once connected. Supports [Asterisk](https://docs.asterisk.org/Latest_API/API_Documentation/Dialplan_Applications/SendDTMF/#arguments)-like syntax: `w` = 500 ms pause, `W` = 1 s pause |

`dtmf` is independent of the audio source and may coexist with any of `file`/`tones`/`silence`. When multiple audio-source tags are present, the last one wins (a warning is logged). Example:

```xml
<action type="accept" account="default" code="200" hangup="30">
  <play type="tones" value="440+480,2000,4000"/>
  <play type="dtmf" value="0123456789#*"/>
</action>
```

#### Choosing the play by the called number (accept only)

A `<play>` tag with a `called="<regex>"` attribute applies only when the regex matches the called id of the incoming call: the user part of the INVITE's Request-URI (the whole URI when it is not `sip:`/`sips:`, a `tel:` number say). The match is a search, not a full match: anchor with `^…$` for an exact number. Tags that share the same `called` value form one alternative, folded with the rules above. On each incoming call, the first alternative whose regex matches replaces the tags without `called` entirely, DTMF included. When none matches, the tags without `called` apply. A regex that does not compile is logged and its tag ignored. On `<action type="call"/>`, tags with `called` are ignored, with a warning.

```xml
<action type="accept" account="default" code="200" hangup="30">
  <play type="silence"/>                                            <!-- any other number -->
  <play type="file" called="^1555000100[0-9]$" value="human.wav"/>  <!-- 15550001000-15550001009 -->
  <play type="file" called="^vm" value="voicemail.wav"/>
  <play type="dtmf" called="^vm" value="W1"/>
</action>
```

> ⚠ **Upgrading from voip_patrol 0.x?** The `<play>` sub-tag and the `detect_tone` consolidation are breaking XML changes introduced in 1.0. See [Migration to version 1.x](#migration-to-version-1x) at the end of this README.

### register command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| proxy | string | ip/hostname of a proxy where to send the register |
| username | string | authentication username, account name, From/To/Contact header user part |
| password | string | authentication password |
| realm | string | authentication realm, defaults to "*" |
| account | string | if not specified username is used, this is the account name and From/To/Contact header user part |
| registrar | string | SIP UAS handling registration where the messages will be sent |
| transport | string | force a specific transport <tcp,udp,tls,sips> |
| unregister | bool | unregister the account <usename@registrar;transport=x> |
| reg_id | int | if present outbound and other related parameters will be added see RFC5626 |
| instance_id | int | same as reg_id, if not present, it will be generated automatically |
| rewrite_contact | bool | default true, detect public IP when registering and rewrite the contact header |
| srtp | string | Comma-separated values of the following "sdes" - add SDES support, "dtls" - add DTLS-SRTP support, "force" - make SRTP mandatory. Used for incoming calls to this account |
| expected_cause_code | int | expected SIP response code, defaults to 200 |
| label | string | test description or label |

### message command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| from | string | From header complete "\&quot;Display Name\&quot; <sip:test at 127.0.0.1>"  |
| to_uri | string | user@host part of the URI in the To header |
| text | string | message body to send |
| transport | string | force a specific transport <tcp,udp,tls,sips> |
| username | string | authentication username, account name, From/To/Contact header user part |
| password | string | authentication password |
| realm | string | authentication realm, defaults to "*" |
| expected_cause_code | int | expected SIP response code, defaults to 200 |
| label | string | test description or label |

### Example: sending a message
```xml
<?xml version="1.0"?>
<config>
  <actions>
    <action type="message" label="testing SIP message" transport="udp"
      expected_cause_code="202"
      text="Message in a bottle."
      from="123456@in.the.ocean"
      to_uri="15876580542@in.the.ocean"
      username="123456"
      password="pass"
     />
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### accept_message command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| account | string | Account will be used if it matches the user part of an incoming message RURI or "default" will catch all |
| message_count | int | The amount of messages to receive to consider the command completed, default -1 (considered completed) |
| transport | string | Force a specific transport for all messages on accepted messages, default to all transport available |
| label | string | test description or label |

### Example: receiving a message
```xml
<?xml version="1.0"?>
<config>
  <actions>
    <action type="register" label="register" transport="udp"
      expected_cause_code="200"
      username="123456"
      password="password"
      registrar="pbx.somewhere.time"
     />
    <action type="wait" complete="true"/>
    <action type="accept_message" 
      account="123456"
      message_count="1"
     />
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### wait command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| complete | bool | if "true" wait for all the test to complete (or reach their wait_until state) before executing next action or disconnecting calls and exiting, needed in most cases |
| ms | int | the amount of milliseconds to wait before executing next action or disconnecting calls and exiting, if -1 wait forever |

### Example: codec configuration
```xml
<config>
  <actions>
    <action type="codec" disable="all"/>
    <action type="codec" enable="pcmu" priority="250"/>
    <!-- more actions ... -->
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### codec command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| priority | int | 0-255, where zero means to disable the codec |
| enable | string | Codec payload type ID, ex. "g722", "pcma", "opus" or "all" |
| disable | string | Codec payload type ID, ex. "g722", "pcma", "opus" or "all" |

### Example: TURN configuration
```xml
<config>
  <actions>
    <action type="turn" enabled="true" server="x.x.x.x:3478" username="foo" password="bar"/>
    <!-- more actions ... -->
    <action type="wait" complete="true"/>
  </actions>
</config>
```

### turn command parameters

| Name | Type | Description |
| ---- | ---- | ----------- |
| enabled | bool | if "true" turn server usage will be enabled |
| server | string | turn server URI or IP:port |
| username | string | turn server username |
| password | string | turn server password |
| password_hashed | bool | if "true" use hashed password, default plain password |
| sip_stun_use | bool | if "true" SIP reflective IP is used with signaling |
| media_stun_use | bool | if "true" STUN reflective IP is used with media/SDP |
| stun_only | bool | if "true" TURN and ICE are disabled and only STUN is used |

### using multiple accounts
When using multiple accounts, accounts can be created and selected with the following parameters.

|command | account parameter |
| ------ | ----------------- |
| accept | account |
| register | account |
| call | caller |
|accept_message| account |
| message | from |

### using env variable in scenario actions parameters
Any value starting with `VP_ENV` will be replaced by the environment variable of the same name.
Example : `username="VP_ENV_USERNAME"`
```bash
export VP_ENV_PASSWORD=????????
export VP_ENV_USERNAME=username
```

### Docker
```bash
voip_patrol/docker$ tree
.
├── build.sh        # docker build command example
├── Dockerfile      # docker build file for Linux Alpine
└── voip_patrol.sh  # docker run example starting
```

## Dependencies

#### PJSUA2
PJSUA2 : A C++ High Level Softphone API : built on top of PJSIP and PJMEDIA
http://www.pjsip.org
http://www.pjsip.org/docs/book-latest/PJSUA2Doc.pdf

## Migration to version 1.x

voip_patrol 1.0 cleans up two long-standing wrinkles in the scenario XML:
the playback/DTMF attributes that had grown mutually overlapping, and the
`detect_tone` / `tones` pair that required both attributes to express one
concept. These are breaking changes. Scenarios written for 0.x will not run
unchanged on 1.x — the sections below have the full old → new mapping.

### What changed in 1.0

- `play`, `play_dtmf`, and `generate_tones` attributes on `<action type="accept"/>` / `<action type="call"/>` have been **removed**. Playback and DTMF are now configured via `<play>` sub-tags (see the `<play>` sub-tag section above).
- The default when no `<play>` child is given is now **silence** instead of `voice_ref_files/reference_8000.wav`.
- `detect_tone` is now a **string** carrying the frequency list (e.g. `detect_tone="440,480"`). The separate `tones` attribute has been removed.
- The implicit `440,480` default that kicked in when `detect_tone="true"` was set without an explicit `tones` is gone. If you want US ringback detection you must now ask for it explicitly: `detect_tone="440,480"`.

### Playback and DTMF

Old `<action>` attributes map to child `<play>` tags:

| 0.x attribute | 1.x replacement |
| ------------- | --------------- |
| `play="path.wav"` | `<play type="file" value="path.wav"/>` |
| `play="silence"` (or absent) | nothing — silence is the default |
| `generate_tones="440+480,2000,4000"` | `<play type="tones" value="440+480,2000,4000"/>` |
| `play_dtmf="0123#"` | `<play type="dtmf" value="0123#"/>` |

Scenarios that relied on the implicit reference-wav playback must add an
explicit `<play>` child to keep the old behaviour:

```xml
<play type="file"/>                       <!-- uses voice_ref_files/reference_8000.wav -->
<play type="file" value="path/to.wav"/>   <!-- uses a custom file -->
```

### Tone detection

The `detect_tone` + `tones` attribute pair has been collapsed into one
string attribute carrying the frequency list:

| 0.x attributes | 1.x replacement |
| -------------- | --------------- |
| `detect_tone="true" tones="440,480"` | `detect_tone="440,480"` |
| `detect_tone="true"` (no `tones`) | `detect_tone="440,480"` (explicit — no silent default) |
| `detect_tone="false"` or absent | absent (or `detect_tone=""`) |
