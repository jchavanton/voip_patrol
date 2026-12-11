/*
 * Copyright (C) 2016-2018 Julien Chavanton <jchavanton@gmail.com>
 *
 * This program is free software; you can redistribute it and/or modify
 * it under the terms of the GNU General Public License as published by
 * the Free Software Foundation; either version 2 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU General Public License for more details.
 *
 * You should have received a copy of the GNU General Public License
 * along with this program; if not, write to the Free Software
 * Foundation, Inc., 59 Temple Place, Suite 330, Boston, MA  02111-1307  USA~
 */

#include "voip_patrol.hh"
#include <pjmedia/null_port.h>

// Forward declarations for meter sink.
static void attach_meter_sink(TestCall *call, pjsua_call_id call_id);
static void detach_meter_sink(TestCall *call);
#include "mod_voip_patrol.hh"
#include "action.hh"
#include "check.hh"
#define THIS_FILE "voip_patrol.cc"
#include <pjsua2/account.hpp>
#include <pjsua2/call.hpp>
#include <pjsua2/endpoint.hpp>
#include <pj/ctype.h>
#include "pj_util.hpp"
#include <pjsua-lib/pjsua_internal.h>
#include <algorithm>
#include <regex>

using namespace pj;


static string strip_ip_brackets(const string &addr) {
	if (addr.size() >= 2 && addr.front() == '[' && addr.back() == ']') {
		return addr.substr(1, addr.size() - 2);
	}
	return addr;
}

static bool is_ipv6_literal(const string &addr) {
	string normalized = strip_ip_brackets(addr);
	return !normalized.empty() && normalized.find(':') != string::npos;
}

void get_time_string(char * str_now) {
	time_t t = time(0);
	struct tm * now = localtime( & t );
	sprintf(str_now,"%02d-%02d-%04d %02d:%02d:%02d", now->tm_mday, now->tm_mon+1, now->tm_year+1900, now->tm_hour, now->tm_min, now->tm_sec);
}

call_state_t get_call_state_from_string (string state) {
	if (state.compare("CALLING") == 0) return INV_STATE_CALLING;
	if (state.compare("INCOMING") == 0) return INV_STATE_INCOMING;
	if (state.compare("EARLY") == 0) return INV_STATE_EARLY;
	if (state.compare("CONNECTING") == 0) return INV_STATE_CONNECTING;
	if (state.compare("CONFIRMED") == 0) return INV_STATE_CONFIRMED;
	if (state.compare("DISCONNECTED") == 0) return INV_STATE_DISCONNECTED;
	return INV_STATE_NULL;
}

string get_call_state_from_id (int state) {
	if (state == INV_STATE_CALLING) return "CALLING";
	if (state == INV_STATE_INCOMING) return "INCOMING";
	if (state == INV_STATE_EARLY) return "EARLY";
	if (state == INV_STATE_CONNECTING) return "CONNECTING";
	if (state == INV_STATE_CONFIRMED) return "CONFIRMED";
	if (state == INV_STATE_DISCONNECTED) return "DISCONNECTED";
	return "UKNOWN";
}

// String to bool
bool stob(std::string s) {
    auto result = false;    // failure to assert is false

    std::istringstream is(s);
    // first try simple integer conversion
    is >> result;

    if (is.fail()) {
        // simple integer failed; try boolean
        is.clear();
        is >> std::boolalpha >> result;
    }

    if (is.fail()) {
        return false;
    }

    return result;
}

// Translating string like '123ww45' -> send 123, 2 times pause 0.5s, send 45
static std::vector<Test::DtmfSequenceItem> parseDtmfSequence(const std::string &input) {
	std::vector<Test::DtmfSequenceItem> seq;
	std::string buf;

	int delay_ms = 0;
	for (char c : input) {
		if (c == 'w') {
			if (!buf.empty()) {
				seq.push_back({delay_ms, buf});
				buf.clear();
			}
			delay_ms += 500;
		} else if (c == 'W') {
			if (!buf.empty()) {
				seq.push_back({delay_ms, buf});
				buf.clear();
			}
			delay_ms += 1000;
		} else {
			buf += c;
		}
	}
	if (!buf.empty()) {
		seq.push_back({delay_ms, buf});
	}
	return seq;
}

/* Parse the value of <play type="tones" value="..."/>, format:
 *   "freq1[+freq2][,on_ms[,off_ms]]"
 *   "440"               single 440 Hz, on_ms left at default
 *   "440+480"           dual-tone, on_ms left at default
 *   "440+480,2000"      on=2000
 *   "440+480,2000,4000" on=2000, off=4000
 * Caller fills defaults before calling. */
static void parse_play_tones_value(const std::string &s, PlayConfig &cfg) {
	cfg.freqs.clear();
	if (s.empty()) return;
	std::stringstream ss(s);
	std::string segment;
	int segment_idx = 0;
	while (std::getline(ss, segment, ',')) {
		size_t start = segment.find_first_not_of(" \t");
		if (start == std::string::npos) { segment_idx++; continue; }
		std::string token = segment.substr(start);
		if (segment_idx == 0) {
			std::stringstream fs(token);
			std::string f;
			while (std::getline(fs, f, '+')) {
				try { cfg.freqs.push_back((unsigned)std::stoul(f)); }
				catch (...) { LOG(logERROR) << "parse_play_tones_value: bad freq '" << f << "'"; }
			}
		} else if (segment_idx == 1) {
			try { cfg.tone_on_ms = std::stoi(token); }
			catch (...) { LOG(logERROR) << "parse_play_tones_value: bad on_ms '" << token << "'"; }
		} else if (segment_idx == 2) {
			try { cfg.tone_off_ms = std::stoi(token); }
			catch (...) { LOG(logERROR) << "parse_play_tones_value: bad off_ms '" << token << "'"; }
		}
		segment_idx++;
	}
}

/* Fold one <play> tag into cfg. Precedence within one PlayConfig: if
 * multiple audio-source tags (file/tones/silence) appear, the last one
 * wins, with a warning. Multiple <play type="dtmf"/> tags behave the same. */
struct PlayFold {
	PlayConfig cfg;
	bool audio_src_set {false};
	bool dtmf_set {false};
};

static void fold_play_tag(ezxml_t xml_play, PlayFold &f) {
	const char *type_attr = ezxml_attr(xml_play, "type");
	const char *value_attr = ezxml_attr(xml_play, "value");
	std::string type = type_attr ? type_attr : "file";
	std::string value = value_attr ? value_attr : "";
	PlayConfig &cfg = f.cfg;

	if (type == "file") {
		if (f.audio_src_set) LOG(logWARNING) << "parse_play_children: overriding previous <play> audio source";
		cfg.kind = PlayConfig::FILE;
		if (!value.empty()) cfg.file = value;
		f.audio_src_set = true;
	} else if (type == "tones") {
		if (f.audio_src_set) LOG(logWARNING) << "parse_play_children: overriding previous <play> audio source";
		cfg.kind = PlayConfig::TONES;
		parse_play_tones_value(value, cfg);
		if (cfg.freqs.empty()) LOG(logERROR) << "parse_play_children: <play type=tones> value='" << value << "' has no valid frequencies";
		f.audio_src_set = true;
	} else if (type == "silence") {
		if (f.audio_src_set) LOG(logWARNING) << "parse_play_children: overriding previous <play> audio source";
		cfg.kind = PlayConfig::SILENCE;
		f.audio_src_set = true;
	} else if (type == "dtmf") {
		if (f.dtmf_set) LOG(logWARNING) << "parse_play_children: overriding previous <play type=dtmf>";
		cfg.dtmf = value;
		f.dtmf_set = true;
	} else {
		LOG(logERROR) << "parse_play_children: unknown <play type=\"" << type << "\">";
	}
}

/* Walk every <play> child of an <action> element into a PlaySet: tags
 * without called="..." fold into the default, tags sharing one called
 * regex fold into one alternative (see PlaySet in action.hh). A tag whose
 * regex does not compile is logged and dropped. */
static PlaySet parse_play_children(ezxml_t xml_action) {
	PlayFold dflt;
	std::vector<std::pair<std::string, PlayFold>> alts;
	for (ezxml_t xml_play = ezxml_child(xml_action, "play"); xml_play; xml_play = xml_play->next) {
		const char *called_attr = ezxml_attr(xml_play, "called");
		if (!called_attr) {
			fold_play_tag(xml_play, dflt);
			continue;
		}
		std::string called = called_attr;
		try {
			std::regex re(called);
		} catch (const std::regex_error &e) {
			LOG(logERROR) << "parse_play_children: <play called=\"" << called << "\"> is not a valid regex (" << e.what() << "), tag ignored";
			continue;
		}
		auto it = std::find_if(alts.begin(), alts.end(),
			[&called](const std::pair<std::string, PlayFold> &a) { return a.first == called; });
		if (it == alts.end()) {
			alts.push_back(std::make_pair(called, PlayFold()));
			it = alts.end() - 1;
		}
		fold_play_tag(xml_play, it->second);
	}
	PlaySet set;
	set.dflt = dflt.cfg;
	for (auto &a : alts) set.by_called.push_back(std::make_pair(a.first, a.second.cfg));
	return set;
}

const PlayConfig &PlaySet::resolve(const string &called) const {
	for (auto &alt : by_called) {
		try {
			if (std::regex_search(called, std::regex(alt.first))) {
				LOG(logINFO) << "play: called[" << called << "] matches [" << alt.first << "]";
				return alt.second;
			}
		} catch (const std::regex_error &e) {
			LOG(logERROR) << "play: regex [" << alt.first << "] failed on called[" << called << "]: " << e.what();
		}
	}
	if (!by_called.empty())
		LOG(logINFO) << "play: called[" << called << "] matches no called regex, default <play>";
	return dflt;
}

/* The called id of an incoming request: the Request-URI user part for a
 * sip/sips URI, otherwise the whole URI (a tel: number, say). */
static std::string request_uri_user(pjsip_msg *msg) {
	if (!msg || msg->type != PJSIP_REQUEST_MSG || !msg->line.req.uri) return "";
	pjsip_uri *uri = (pjsip_uri *) pjsip_uri_get_uri(msg->line.req.uri);
	if (PJSIP_URI_SCHEME_IS_SIP(uri) || PJSIP_URI_SCHEME_IS_SIPS(uri)) {
		pjsip_sip_uri *sip_uri = (pjsip_sip_uri *) uri;
		return std::string(sip_uri->user.ptr, sip_uri->user.slen);
	}
	char buf[512];
	int len = pjsip_uri_print(PJSIP_URI_IN_REQ_URI, msg->line.req.uri, buf, sizeof(buf));
	return len > 0 ? std::string(buf, len) : "";
}

/* Open a pjmedia_tonegen port seeded with the resolved <play type="tones">
 * spec (freq1[+freq2], on_ms, off_ms) and connect it to the call conf slot.
 * Looping is on so the pattern repeats for the call's lifetime. Cleanup
 * happens in TestCall::hangup/onCallState via detach_tonegen below, which
 * must run before the owning pool is released. */
static pj_status_t tonegen_to_call(TestCall* call, pjsua_call_id call_id) {
	if (call->tonegen_slot != PJSUA_INVALID_ID) return PJ_SUCCESS;
	if (call->test->play.freqs.empty()) {
		LOG(logWARNING) <<__FUNCTION__<<": <play type=tones> freq list empty, skipping";
		return PJ_EINVAL;
	}

	pj_pool_t *pool = pjsua_pool_create("vp-tonegen", 1024, 1024);
	if (!pool) return PJ_ENOMEM;

	pjmedia_port *port = nullptr;
	pj_status_t status = pjmedia_tonegen_create(pool, 8000, 1, 160, 16,
	                                            PJMEDIA_TONEGEN_LOOP, &port);
	if (status != PJ_SUCCESS) {
		LOG(logERROR) <<__FUNCTION__<<": tonegen_create failed: "<< status;
		pj_pool_release(pool);
		return status;
	}

	/* One descriptor carrying freq1 and optional freq2. Covers the common
	 * two-tone patterns (ringback 440+480, busy 480+620, dial 350+440). */
	pjmedia_tone_desc td;
	pj_bzero(&td, sizeof(td));
	td.freq1 = (short) call->test->play.freqs[0];
	td.freq2 = (call->test->play.freqs.size() > 1) ? (short) call->test->play.freqs[1] : 0;
	td.on_msec = (short) call->test->play.tone_on_ms;
	td.off_msec = (short) call->test->play.tone_off_ms;
	td.volume = 0;
	td.flags = 0;
	status = pjmedia_tonegen_play(port, 1, &td, 0);
	if (status != PJ_SUCCESS) {
		LOG(logERROR) <<__FUNCTION__<<": tonegen_play failed: "<< status;
		pj_pool_release(pool);
		return status;
	}

	pjsua_conf_port_id slot = PJSUA_INVALID_ID;
	status = pjsua_conf_add_port(pool, port, &slot);
	if (status != PJ_SUCCESS) {
		pj_pool_release(pool);
		return status;
	}

	int call_conf_port = pjsua_call_get_conf_port(call_id);
	if (call_conf_port < 0) {
		pjsua_conf_remove_port(slot);
		pj_pool_release(pool);
		return PJ_EINVAL;
	}
	status = pjsua_conf_connect(slot, call_conf_port);
	if (status != PJ_SUCCESS) {
		pjsua_conf_remove_port(slot);
		pj_pool_release(pool);
		return status;
	}

	call->tonegen_port = port;
	call->tonegen_pool = pool;
	call->tonegen_slot = slot;
	LOG(logINFO) <<__FUNCTION__<<": tonegen slot="<< slot <<" freq1="<< td.freq1
	             <<" freq2="<< td.freq2 <<" on="<< td.on_msec <<" off="<< td.off_msec;
	return PJ_SUCCESS;
}

static void detach_tonegen(TestCall *call) {
	if (!call || call->tonegen_slot == PJSUA_INVALID_ID) return;
	pjsua_conf_remove_port(call->tonegen_slot);
	call->tonegen_slot = PJSUA_INVALID_ID;
	call->tonegen_port = nullptr;
	if (call->tonegen_pool) {
		pj_pool_release(call->tonegen_pool);
		call->tonegen_pool = nullptr;
	}
}

/* Attach a pjmedia_null_port as the call's audio source. The conf bridge
 * reads zero-valued frames from it and pumps them into the stream, which
 * (a) emits silent PCMU on the wire so RTP TX stays active, and
 * (b) gives RFC 2833 DTMF and anything else that rides on an active RTP
 *     stream a flow to ride on.
 * Without this, a call with no <play> source sits idle and the bridge
 * never calls put_frame on the stream — so no RTP ever leaves. */
static pj_status_t silence_to_call(TestCall* call, pjsua_call_id call_id) {
	if (call->silence_slot != PJSUA_INVALID_ID) return PJ_SUCCESS;

	pj_pool_t *pool = pjsua_pool_create("vp-silence", 512, 512);
	if (!pool) return PJ_ENOMEM;

	pjmedia_port *port = nullptr;
	pj_status_t status = pjmedia_null_port_create(pool, 8000, 1, 160, 16, &port);
	if (status != PJ_SUCCESS) {
		LOG(logERROR) <<__FUNCTION__<<": null_port_create failed: "<< status;
		pj_pool_release(pool);
		return status;
	}

	pjsua_conf_port_id slot = PJSUA_INVALID_ID;
	status = pjsua_conf_add_port(pool, port, &slot);
	if (status != PJ_SUCCESS) {
		pj_pool_release(pool);
		return status;
	}

	int call_conf_port = pjsua_call_get_conf_port(call_id);
	if (call_conf_port < 0) {
		pjsua_conf_remove_port(slot);
		pj_pool_release(pool);
		return PJ_EINVAL;
	}
	status = pjsua_conf_connect(slot, call_conf_port);
	if (status != PJ_SUCCESS) {
		pjsua_conf_remove_port(slot);
		pj_pool_release(pool);
		return status;
	}

	call->silence_port = port;
	call->silence_pool = pool;
	call->silence_slot = slot;
	LOG(logINFO) <<__FUNCTION__<<": silence slot="<< slot
	             <<" attached so RTP flows";
	return PJ_SUCCESS;
}

static void detach_silence(TestCall *call) {
	if (!call || call->silence_slot == PJSUA_INVALID_ID) return;
	pjsua_conf_remove_port(call->silence_slot);
	call->silence_slot = PJSUA_INVALID_ID;
	call->silence_port = nullptr;
	if (call->silence_pool) {
		pj_pool_release(call->silence_pool);
		call->silence_pool = nullptr;
	}
}

static pj_status_t stream_to_call(TestCall* call, pjsua_call_id call_id, const char *caller_contact ) {
	pj_status_t status = PJ_SUCCESS;
	const PlayConfig &play = call->test->play;
	// <play type="tones"> opens a pjmedia_tonegen instead of a file player.
	if (play.kind == PlayConfig::TONES) {
		return tonegen_to_call(call, call_id);
	}
	// <play type="silence"> (or no <play> at all — SILENCE is the default)
	// attaches a silent null source so the bridge drives the stream and
	// RTP keeps flowing. Needed for DTMF and anything else riding the
	// RTP stream to actually reach the far end.
	if (play.kind == PlayConfig::SILENCE) {
		return silence_to_call(call, call_id);
	}
	// Default: FILE. Create a player if none.
	if (call->player_id < 0) {
		char * fn = new char [play.file.length()+1];
		strcpy (fn, play.file.c_str());
		const pj_str_t file_name = pj_str(fn);
		status = pjsua_player_create(&file_name, 0, &call->player_id);
		delete[] fn;
		if (status != PJ_SUCCESS) {
			LOG(logINFO) <<__FUNCTION__<<": [error] creating player";
			return status;
		}
	}
	int player_conf_port = pjsua_player_get_conf_port(call->player_id);
	int call_conf_port = pjsua_call_get_conf_port(call_id);
	if (player_conf_port < 0 || call_conf_port < 0) {
		LOG(logINFO) <<__FUNCTION__<<": [error] invalid conf port player["<<player_conf_port<<"] call["<<call_conf_port<<"]";
		return PJ_EINVAL;
	}
	LOG(logINFO) <<__FUNCTION__<<": connecting player_id["<<call->player_id<<"]";
	status = pjsua_conf_connect(player_conf_port, call_conf_port);
	LOG(logINFO) <<__FUNCTION__<<": player connected";
	return status;
}

void tone_detected(pjmedia_port *port, void *user_data,
                   const pjmedia_tone_detect_event *event) {
	PJ_UNUSED_ARG(port);
	TestCall* call = (TestCall *)user_data;
	if (!call->test) {
		LOG(logINFO) <<__FUNCTION__<<": tone detected but no test attached";
		return;
	}
	call->test->tone_detected_ms = event ? event->duration_ms : 0;
	call->test->tone_detected = true;
	LOG(logINFO) <<__FUNCTION__<<": tone detected after "
	             << call->test->tone_detected_ms <<"ms, test flagged for hangup";
	/* Hangup runs from do_wait on the main thread; this callback is on a
	 * pjmedia event thread, so we only flip the flag. */
}

static pj_status_t start_tone_detector(TestCall* call, pjsua_call_id call_id) {
	/* Idempotent: onCallMediaState can fire multiple times during early
	 * media (codec change, re-INVITE). The detector is created and wired
	 * to the conf bridge exactly once. */
	if (call->tone_detector_id >= 0) {
		return PJ_SUCCESS;
	}

	const std::vector<unsigned> &tones = call->test->tones;
	if (tones.empty() || tones.size() > PJMEDIA_TONE_DETECT_MAX_FREQS) {
		LOG(logERROR) <<__FUNCTION__<<": invalid tones list size:"<< tones.size();
		return PJ_EINVAL;
	}

	/* Check port before creating the detector: when onCallMediaState fires
	 * on INCOMING (UAS, no early media) the call's conf port is not yet
	 * provisioned. Creating the detector here would leak it — the next
	 * fire would early-return on tone_detector_id >= 0 without ever
	 * wiring to the bridge. */
	int call_conf_port = pjsua_call_get_conf_port(call_id);
	if (call_conf_port == PJSUA_INVALID_ID) {
		LOG(logINFO) <<__FUNCTION__<<": [tone_detector] no conf port for call yet";
		return PJ_EBUSY;
	}

	pj_status_t status = pjsua_tone_detector_create(&tone_detected, call,
	                                                tones.data(),
	                                                (unsigned)tones.size(),
	                                                &call->tone_detector_id);
	if (status != PJ_SUCCESS) {
		LOG(logINFO) <<__FUNCTION__<<": [error] tone_detector_create failed status:"<< status;
		return status;
	}
	LOG(logINFO) <<__FUNCTION__<<": [tone_detector] created id:"<< call->tone_detector_id
	             <<" watching "<< tones.size() <<" freq(s)";

	return pjsua_conf_connect(call_conf_port,
	                          pjsua_recorder_get_conf_port(call->tone_detector_id));
}

static pj_status_t record_call(const char *prefix, TestCall* call, pjsua_call_id call_id, const char *caller_contact) {
	pj_status_t status = PJ_SUCCESS;
	// Create a recorder if none.
	if (call->recorder_id < 0) {
		char rec_fn[1024] = "";
		CallInfo ci = call->getInfo();
		sprintf(rec_fn,"%s%s%s_%s_rec.wav", call->test->config->record_dir.c_str(), prefix, ci.callIdString.c_str(), caller_contact);
		call->test->record_fn = string(&rec_fn[0]);
		const pj_str_t rec_file_name = pj_str(rec_fn);
		status = pjsua_recorder_create(&rec_file_name, 0, NULL, -1, 0, &call->recorder_id);
		if (status != PJ_SUCCESS) {
			LOG(logINFO) <<__FUNCTION__<<": [error] record_call \n";
			return status;
		}
		LOG(logINFO) <<__FUNCTION__<<": [recorder] >> created:" << call->recorder_id << " fn:"<< rec_fn;
	}
	int call_conf_port = pjsua_call_get_conf_port(call_id);
	LOG(logINFO) <<__FUNCTION__<<": [recorder] call conf id:" << call_conf_port;
	if (call_conf_port == -1) {
		return PJ_FALSE;
	}
	status = pjsua_conf_connect(pjsua_call_get_conf_port(call_id), pjsua_recorder_get_conf_port(call->recorder_id));
	return status;
}

// record_tx_call records what we send: the audio source (file player or
// tonegen) feeds the call, so a second recorder on that source's conf port
// captures our outbound audio, kept apart from the inbound file.
static pj_status_t record_tx_call(const char *prefix, TestCall* call, const char *caller_contact) {
	pjsua_conf_port_id src_slot = PJSUA_INVALID_ID;
	if (call->player_id >= 0) {
		src_slot = pjsua_player_get_conf_port(call->player_id);
	} else if (call->tonegen_slot != PJSUA_INVALID_ID) {
		src_slot = call->tonegen_slot;
	} else {
		LOG(logWARNING) <<__FUNCTION__<<": [tx recorder] no audio source (neither player nor tonegen), nothing to record";
		return PJ_EINVAL;
	}
	pj_status_t status = PJ_SUCCESS;
	if (call->tx_recorder_id < 0) {
		char rec_fn[1024] = "";
		CallInfo ci = call->getInfo();
		snprintf(rec_fn, sizeof(rec_fn), "%s%s%s_%s_tx.wav", call->test->config->record_dir.c_str(), prefix, ci.callIdString.c_str(), caller_contact);
		const pj_str_t rec_file_name = pj_str(rec_fn);
		status = pjsua_recorder_create(&rec_file_name, 0, NULL, -1, 0, &call->tx_recorder_id);
		if (status != PJ_SUCCESS) {
			LOG(logINFO) <<__FUNCTION__<<": [error] tx recorder create";
			return status;
		}
		LOG(logINFO) <<__FUNCTION__<<": [tx recorder] >> created:" << call->tx_recorder_id << " fn:"<< rec_fn;
	}
	status = pjsua_conf_connect(src_slot, pjsua_recorder_get_conf_port(call->tx_recorder_id));
	if (status != PJ_SUCCESS) {
		// Unconnected, it would only hold a conf slot and record silence.
		LOG(logWARNING) <<__FUNCTION__<<": [tx recorder] connect failed: " << status;
		pjsua_recorder_destroy(call->tx_recorder_id);
		call->tx_recorder_id = -1;
	}
	return status;
}

string get_call_state_string (call_state_t state) {
	if (state == INV_STATE_CALLING) return "CALLING";
	if (state == INV_STATE_INCOMING) return "INCOMING";
	if (state == INV_STATE_EARLY) return "EARLY";
	if (state == INV_STATE_CONNECTING) return "CONNECTING";
	if (state == INV_STATE_CONFIRMED) return "CONFIRMED";
	if (state == INV_STATE_DISCONNECTED) return "DISCONNECTED";
	return "NULL";
}

/*
 * TestCall implementation
 */

/*
 * Voip_patrol version of call_param since it was not exposed and we want more control over makeCall
 */
struct vp_call_param {
	pjsua_msg_data      msg_data;
	pjsua_msg_data     *p_msg_data;
	pjsua_call_setting  opt;
	pjsua_call_setting *p_opt;
	pj_str_t            reason;
	pj_str_t           *p_reason;
	pjmedia_sdp_session *sdp;
public:
	vp_call_param(const SipTxOption &tx_option);
	vp_call_param(const SipTxOption &tx_option, const CallSetting &setting,
               const string &reason_str, pj_pool_t *pool = NULL,
               const string &sdp_str = "");
};

vp_call_param::vp_call_param(const SipTxOption &tx_option) {
	pjsua_msg_data_init(&msg_data);
	if (!tx_option.isEmpty()) {
		tx_option.toPj(msg_data);
	}
	p_msg_data = &msg_data;
	p_opt = NULL;
	p_reason = NULL;
	sdp = NULL;
}

vp_call_param::vp_call_param(const SipTxOption &tx_option, const CallSetting &setting,
                       const string &reason_str, pj_pool_t *pool,
                       const string &sdp_str) {
	pjsua_msg_data_init(&msg_data);
	if (!tx_option.isEmpty()) {
		tx_option.toPj(msg_data);
	}
	p_msg_data = &msg_data;

	pjsua_call_setting_default(&opt);
	if (!setting.isEmpty()) {
		opt = setting.toPj();
	}
	p_opt = &opt;
	reason = str2Pj(reason_str);
	p_reason = (reason.slen == 0? NULL: &reason);

	sdp = NULL;
	if (sdp_str != "") {
		pj_str_t dup_pj_sdp;
		pj_str_t pj_sdp_str = {(char*)sdp_str.c_str(),
			       (pj_ssize_t)sdp_str.size()};
	pj_status_t status;

		pj_strdup(pool, &dup_pj_sdp, &pj_sdp_str);
		status = pjmedia_sdp_parse(pool, dup_pj_sdp.ptr,
					dup_pj_sdp.slen, &sdp);
	if (status != PJ_SUCCESS) {
		PJ_PERROR(4,(THIS_FILE, status,
			 "Failed to parse SDP for call param"));
	}
	}
}

void TestCall::hangup(const CallOpParam &prm) {
		CallInfo ci = getInfo();
		LOG(logINFO) <<__FUNCTION__<<" CALLED: state="<<ci.state<<" stateText="<<ci.stateText<<" disconnecting="<<disconnecting;
		if (disconnecting) {
			LOG(logINFO) <<__FUNCTION__<<" SKIP: already disconnecting";
			return;
		}
		disconnecting = true;
		LOG(logINFO) <<__FUNCTION__<<": [hangup] disconnecting set to true";

		// Cleanup player and recorder
		if (player_id != -1) {
			LOG(logINFO) <<__FUNCTION__<<" destroying player_id="<<player_id;
			pjsua_player_destroy(player_id);
			player_id = -1;
		}
		if (recorder_id != -1) {
			LOG(logINFO) <<__FUNCTION__<<" destroying recorder_id="<<recorder_id;
			pjsua_recorder_destroy(recorder_id);
			recorder_id = -1;
		}
		if (tx_recorder_id != -1) {
			pjsua_recorder_destroy(tx_recorder_id);
			tx_recorder_id = -1;
		}
		detach_tonegen(this);
		detach_silence(this);
		detach_meter_sink(this);

		Call::hangup(prm);
}


void TestCall::makeCall(const string &dst_uri, const CallOpParam &prm, const string &to_uri) {
	pj_str_t pj_to_uri = str2Pj(dst_uri);
	vp_call_param param(prm.txOption, prm.opt, prm.reason);

	// pjsua_call_setting
	if (test->late_start) {
		param.p_opt->flag |= PJSUA_CALL_NO_SDP_OFFER;
		LOG(logINFO) <<__FUNCTION__<< " Late-Start: flag:"<< param.p_opt->flag << " PJSUA_CALL_NO_SDP_OFFER:" <<  PJSUA_CALL_NO_SDP_OFFER;
	}
	else {
		param.p_opt->flag &= ~PJSUA_CALL_NO_SDP_OFFER;
		LOG(logINFO) <<__FUNCTION__<< " Fast-Start: flag:"<< param.p_opt->flag << " PJSUA_CALL_NO_SDP_OFFER:" <<  PJSUA_CALL_NO_SDP_OFFER;
	}

	if (!to_uri.empty()) {
		param.p_msg_data->target_uri = str2Pj(dst_uri);
		pj_to_uri = str2Pj(to_uri);
	}

	int id = Call::getId();
	PJSUA2_CHECK_EXPR( pjsua_call_make_call(acc->getId(), &pj_to_uri,
		param.p_opt, this, param.p_msg_data, &id) );
}

TestCall::TestCall(TestAccount *p_acc, int call_id) : Call(*p_acc, call_id) {
	test = NULL;
	acc = p_acc;
	recorder_id = -1;
	tx_recorder_id = -1;
	tone_detector_id = -1;
	player_id = -1;
	durationBeforeEarly = 0;
	role = -1; // Caller 0 | callee 1
	disconnecting = false;
}

TestCall::~TestCall() {
	if (test) {
		/* Cache config before delete: unlocking through test->config after
		 * delete test is a use-after-free. Also skip removeCall from here —
		 * ~TestCall is invoked *from* Config::removeCall (line 1263), so
		 * calling it again would try to erase an already-erased entry, and
		 * more importantly would re-enter delete-this recursively. */
		Config *cfg = test->config;
		std::lock_guard<std::mutex> lg(cfg->checking_calls);
		delete test;
		test = nullptr;
	}
}

void TestCall::setTest(Test *p_test) {
	test = p_test;
}

void TestCall::onCallRxOffer(OnCallTsxStateParam &prm) {
	PJ_UNUSED_ARG(prm);
	CallInfo ci = getInfo();
	LOG(logDEBUG) <<__FUNCTION__<<": ["<<getId()<<"]["<<ci.remoteUri<<"]["<<ci.stateText<<"]id["<<ci.callIdString<<"]";
}

void TestCall::onCallTsxState(OnCallTsxStateParam &prm) {
	PJ_UNUSED_ARG(prm);
	CallInfo ci = getInfo();

	if (prm.e.type == PJSIP_EVENT_TSX_STATE && prm.e.body.tsxState.type == PJSIP_EVENT_RX_MSG) {
		pjsip_rx_data *pjsip_rxdata = (pjsip_rx_data *) prm.e.body.tsxState.src.rdata.pjRxData;
		if (pjsip_rxdata) {
			if (pjsip_rxdata->msg_info.msg->type == PJSIP_RESPONSE_MSG) {
				int msec = 0;
				int msec_repl = pjsip_rxdata->pkt_info.timestamp.sec*1000 + pjsip_rxdata->pkt_info.timestamp.msec;
				pj_time_val s = pjsip_rxdata->pkt_info.timestamp;

				// Only calculate latency if inviteSentTs was initialized (outgoing calls)
				if (test->sip_latency.inviteSentTs.sec > 0 && test->sip_latency.inviteSentTs.sec < 2000000000) {
					PJ_TIME_VAL_SUB(s, test->sip_latency.inviteSentTs);
				} else {
					// For incoming calls, set s to zero to skip latency measurements
					s.sec = 0;
					s.msec = 0;
				}
				if (ci.state == PJSIP_INV_STATE_CALLING && test->sip_latency.invite100Ms == 0) {
					test->sip_latency.invite100Ms = s.sec*1000+s.msec;
				} else if (ci.state == PJSIP_INV_STATE_EARLY && test->sip_latency.invite18xMs == 0) {
					test->sip_latency.invite18xMs = s.sec*1000+s.msec;
					if (test->cancel == 1) {
						CallOpParam prm(true);
						this->hangup(prm);
						LOG(logINFO) <<__FUNCTION__<<" DISCONNECTING: EARLY CANCEL RINGING:"<<pjsip_rxdata->msg_info.msg->line.status.code;
					}
				} else if (ci.state == PJSIP_INV_STATE_CONFIRMED && test->sip_latency.invite200Ms == 0) {
					test->sip_latency.invite200Ms = s.sec*1000+s.msec;
					if (test->cancel == 1) {
						CallOpParam prm(true);
						this->hangup(prm);
						LOG(logINFO) <<__FUNCTION__<<" DISCONNECTING: EARLY CANCEL CONNECTED:"<<pjsip_rxdata->msg_info.msg->line.status.code;
					}
				//	if (test->hangup_duration == 0) {
				//		CallOpParam prm(true);
				//		this->hangup(prm);
				//		LOG(logINFO) <<__FUNCTION__<<" DISCONNECTING: MAX DURATION is set to 0: "<<pjsip_rxdata->msg_info.msg->line.status.code;
				//	}
//				} else if (ci.state == PJSIP_INV_STATE_DISCONNECTED && test->sip_latency.bye200Ms == 0) {
//					PJ_TIME_VAL_SUB(s, test->sip_latency.byeSentTs);
//					PJ_TIME_VAL_SUB(pjsip_rxdata->pkt_info.timestamp, s);
//					msec = test->sip_latency.byeSentTs.sec*1000 + test->sip_latency.byeSentTs.msec;
				}
				LOG(logINFO) <<__FUNCTION__<<" RESPONSE:"<<pjsip_rxdata->msg_info.msg->line.status.code<<" "<<pjsip_rxdata->pkt_info.timestamp.sec<<"."<<pjsip_rxdata->pkt_info.timestamp.msec<<" delayms:"<<s.sec*1000+s.msec;
			}
		}
	}
	std::string res = "call[" + std::to_string(ci.lastStatusCode) + "] reason["+ ci.lastReason +"]";
	LOG(logINFO) <<__FUNCTION__<<": ["<<getId()<<"]["<<ci.remoteUri<<"]["<<ci.stateText<<"]id["<<ci.callIdString<<"] "<<res;
	if (test) {
		test->result_cause_code = (int)ci.lastStatusCode;
		test->reason = ci.lastReason;
	}
}

/* Convert an R-factor (0-100) to MOS using the ITU-T G.107 nonlinear
 * mapping: MOS = 1 + 0.035*R + R*(R-60)*(100-R)*7e-6. Clamped to [1.0, 4.5].
 *
 * The previous implementation used a linear mapping (R*4.5/100), which
 * matched the curve only at the extremes and underreported MOS by up to
 * ~0.43 in the middle of the range — most visibly, clean PCMU calls
 * (R≈93) read as 4.18 instead of the industry-standard 4.41. */
static float rfactor_to_mos(float rfactor) {
	if (rfactor <= 0)
		return 1.0f;
	if (rfactor >= 100)
		return 4.5f;
	const float R = rfactor;
	return 1.0f + 0.035f * R + R * (R - 60.0f) * (100.0f - R) * 7.0e-6f;
}

/* G.107 E-model per-codec values used in Ie_eff = Ie + (95-Ie)*Ppl /
 * (Ppl/BurstR + Bpl).
 *
 * Narrowband codecs (G.729, iLBC, AMR-NB, GSM) use ITU-T G.113 Annex I
 * values directly — the model was calibrated against this codec class so
 * the numbers are honest.
 *
 * Wideband codecs (G.722, G.722.1, G.722.2/AMR-WB, Opus) are pinned to
 * G.711-class values. The G.107 model penalises wideband codecs for
 * being lossy compressors but gives them no credit for the extra
 * bandwidth, so the standard values would make Opus and G.722 score
 * worse than PCMU on a clean call — the opposite of what listeners hear.
 * We treat wideband codecs as at-least equivalent to G.711.
 *
 * Opus additionally gets a slightly higher Bpl to credit better PLC
 * and the possibility of in-band FEC, without assuming FEC is always
 * active or always effective (single-packet FEC is defeated by bursty
 * loss). With FEC reliably on, real Bpl is closer to 35-40, so this
 * errs conservative. */
struct codec_emodel {
	const char *name;   /* pjmedia codec encoding name (case-insensitive prefix match) */
	float Ie;           /* intrinsic codec impairment */
	float Bpl;          /* packet-loss robustness */
};

static const codec_emodel CODEC_EMODELS[] = {
	{ "PCMU",   0.0f, 25.1f },
	{ "PCMA",   0.0f, 25.1f },
	{ "G722",   0.0f, 25.1f },   /* wideband, pinned to G.711 (see comment above) */
	{ "G7221",  0.0f, 25.1f },   /* G.722.1, same */
	{ "G7222",  0.0f, 25.1f },   /* G.722.2 / AMR-WB, same */
	{ "G729",  11.0f, 19.0f },
	{ "iLBC",  11.0f, 11.7f },
	{ "AMR",    5.0f, 10.0f },   /* AMR-NB 12.2 kbps */
	{ "GSM",   20.0f, 10.0f },
	{ "opus",   0.0f, 28.0f },   /* SILK 16kHz wideband speech; modest FEC credit */
};

/* Case-insensitive prefix lookup so things like "opus/48000/2" still match
 * "opus". Falls back to G.711 values for unknown codecs. */
static codec_emodel emodel_for_codec(const std::string &codec_name) {
	for (size_t i = 0; i < sizeof(CODEC_EMODELS)/sizeof(CODEC_EMODELS[0]); ++i) {
		const codec_emodel &c = CODEC_EMODELS[i];
		if (pj_ansi_strnicmp(codec_name.c_str(), c.name,
		                     (pj_ssize_t)strlen(c.name)) == 0) {
			return c;
		}
	}
	LOG(logWARNING) << "emodel_for_codec: unknown codec '" << codec_name
	                << "', falling back to G.711 (Ie=0, Bpl=25.1)";
	return { "G711-fallback", 0.0f, 25.1f };
}

/* Create a null sink port and connect the call -> null, so pjmedia's
 * port->bridge signal-level meter on the call conf port stays populated.
 * Called at CONFIRMED time only when the test has no recorder and no
 * tone detector; otherwise those already consume the port. */
static void attach_meter_sink(TestCall *call, pjsua_call_id call_id) {
	if (!call || call->meter_sink_slot != PJSUA_INVALID_ID) return;
	if (!call->test || !call->test->energy_stats) return;
	if (call->test->record || !call->test->tones.empty()) return;

	pj_pool_t *pool = pjsua_pool_create("vp-meter", 512, 512);
	if (!pool) return;

	pjmedia_port *port = nullptr;
	pj_status_t status = pjmedia_null_port_create(pool, 8000, 1, 160, 16, &port);
	if (status != PJ_SUCCESS) {
		pj_pool_release(pool);
		return;
	}

	pjsua_conf_port_id slot = PJSUA_INVALID_ID;
	status = pjsua_conf_add_port(pool, port, &slot);
	if (status != PJ_SUCCESS) {
		pj_pool_release(pool);
		return;
	}

	status = pjsua_conf_connect(pjsua_call_get_conf_port(call_id), slot);
	if (status != PJ_SUCCESS) {
		pjsua_conf_remove_port(slot);
		pj_pool_release(pool);
		return;
	}

	call->meter_sink_port = port;
	call->meter_sink_pool = pool;
	call->meter_sink_slot = slot;
	LOG(logINFO) <<"attach_meter_sink: slot="<< slot;
}

static void detach_meter_sink(TestCall *call) {
	if (!call || call->meter_sink_slot == PJSUA_INVALID_ID) return;
	pjsua_conf_remove_port(call->meter_sink_slot);
	call->meter_sink_slot = PJSUA_INVALID_ID;
	call->meter_sink_port = nullptr;
	if (call->meter_sink_pool) {
		pj_pool_release(call->meter_sink_pool);
		call->meter_sink_pool = nullptr;
	}
}

/* Sample the call's conf-port signal levels on a CONFIRMED call and
 * fold the values into Test counters. Called from do_wait's 100 ms
 * status tick: the underlying tx_level/rx_level fields in pjmedia are
 * overwritten every bridge frame (~20 ms), so a single read at
 * stream-destroy would be meaningless. We under-sample by design;
 * 100 ms is still fast enough to catch any sub-second speech burst,
 * and it's cheap (just a mutexed field read in pjmedia). */
void sample_signal_levels(TestCall *call) {
	if (!call || !call->test) return;
	Test *test = call->test;

	/* Use the raw pjsua C API on the call conference port directly.
	 * pjsua2's AudioMedia::getRxLevel/getTxLevel wrap the same call but
	 * flip the naming in a confusing way; bypassing them keeps the
	 * TX/RX direction unambiguous and avoids a getAudioMedia() lookup
	 * that can throw during media-state transitions.
	 *
	 * On a call conf port:
	 *   tx_level (bridge -> port) = audio about to be encoded for outbound RTP
	 *   rx_level (port -> bridge) = audio decoded from inbound RTP
	 */
	pjsua_call_id cid = call->getId();
	if (cid == PJSUA_INVALID_ID) return;
	pjsua_conf_port_id slot = pjsua_call_get_conf_port(cid);
	if (slot != PJSUA_INVALID_ID) {
		unsigned tx = 0, rx = 0;
		if (pjsua_conf_get_signal_level(slot, &tx, &rx) == PJ_SUCCESS) {
			if (tx > test->tx_level_peak) test->tx_level_peak = tx;
			if (rx > test->rx_level_peak) test->rx_level_peak = rx;
			test->tx_level_sum += tx;
			test->rx_level_sum += rx;
			test->tx_level_samples++;
			test->rx_level_samples++;
			if (tx > VOICE_LEVEL_THRESHOLD) test->tx_voice_frames++;
			if (rx > VOICE_LEVEL_THRESHOLD) test->rx_voice_frames++;
		}
	}

	/* Also sample whichever audio source feeds the call: the file player
	 * (play_id) or the tonegen conf slot. Both are sources into the
	 * bridge, so only rx_level (port->bridge) is meaningful — that's the
	 * outbound audio about to be mixed into the call. Uses the raw pjsua
	 * C API because voip_patrol tracks player_id as pjsua_player_id, not
	 * pjsua2::AudioMediaPlayer. */
	pjsua_conf_port_id src_slot = PJSUA_INVALID_ID;
	if (call->player_id >= 0) {
		src_slot = pjsua_player_get_conf_port(call->player_id);
	} else if (call->tonegen_slot != PJSUA_INVALID_ID) {
		src_slot = call->tonegen_slot;
	} else if (call->silence_slot != PJSUA_INVALID_ID) {
		src_slot = call->silence_slot;
	}
	if (src_slot != PJSUA_INVALID_ID) {
		unsigned level = 0;
		if (pjsua_conf_get_signal_level(src_slot, NULL, &level) == PJ_SUCCESS) {
			if (level > test->tx_player_level_peak) test->tx_player_level_peak = level;
			test->tx_player_level_sum += level;
			test->tx_player_level_samples++;
			if (level > VOICE_LEVEL_THRESHOLD) test->tx_player_voice_frames++;
		}
	}
}

void TestCall::onDtmfDigit(OnDtmfDigitParam &prm) {
	LOG(logINFO) << __FUNCTION__ << ":"<<prm.digit;
	test->dtmf_recv.append(prm.digit);
}

void TestCall::onCallMediaState(OnCallMediaStateParam &prm) {
	CallInfo ci = getInfo();
	const bool detect_tone = !test->tones.empty();
	LOG(logINFO) <<__FUNCTION__<<" id:"<<ci.id <<" record_early:"<< test->record_early
	             <<" detect_tone:"<< detect_tone;
	// Attach on any non-terminal state: without early media the UAC leg
	// fires in CONNECTING and the UAS leg fires in INCOMING, while a
	// standard 180/183-with-SDP path fires in EARLY. start_tone_detector
	// is idempotent and guards against a missing conf port, so wiring on
	// any of these states is safe and covers all answer paths.
	if (test && detect_tone && ci.state != PJSIP_INV_STATE_DISCONNECTED) {
		start_tone_detector(this, ci.id);
	}
	// record_early: start recording as soon as media is up in EARLY
	// (180/183 with SDP). The same recorder keeps running after answer,
	// so the CONFIRMED path in onCallState sees is_recording_running and
	// does not open a second file. Once recording, also reconnect on any
	// later media update: if pjsua recreates the stream (e.g. the 200 OK
	// SDP differs from the 183), the call gets a new conf slot and the
	// old recorder connection is lost. record_call reuses the existing
	// recorder and pjsua_conf_connect is a no-op when already connected.
	if (test && ci.state != PJSIP_INV_STATE_DISCONNECTED &&
	    ((test->record_early && ci.state == PJSIP_INV_STATE_EARLY) || test->is_recording_running)) {
		// The prefix only applies when the recorder is created here.
		if (record_call("early_", this, ci.id, test->remote_user.c_str()) == PJ_SUCCESS) {
			test->is_recording_running = true;
		}
	}
}

void TestCall::onCallMediaUpdate(OnCallMediaStateParam &prm) {
	CallInfo ci = getInfo();
	LOG(logINFO) <<__FUNCTION__<<" id:"<<ci.id;
}

void TestCall::onStreamDestroyed(OnStreamDestroyedParam &prm) {
	CallInfo ci = getInfo();
	LOG(logINFO) <<__FUNCTION__<<" id:"<<ci.id<<" idx["<<prm.streamIdx<<"]";
	pjmedia_stream const *pj_stream = (pjmedia_stream *)&prm.stream;
	pjmedia_stream_info *pj_stream_info;

	if (ci.state == PJSIP_INV_STATE_EARLY) return;

	LOG(logINFO) << __FUNCTION__ << ": " << get_call_state_from_id((int)(ci.state));


	try {
		StreamInfo const &infos = getStreamInfo(prm.streamIdx);
		LOG(logINFO) << __FUNCTION__ << " codec name:"<< infos.codecName <<" clock rate:"<< infos.codecClockRate <<" RTP IP:"<< infos.remoteRtpAddress;
		StreamStat const &stats = getStreamStat(prm.streamIdx);
		RtcpStat rtcp = stats.rtcp;
		JbufState jbuf = stats.jbuf;
		RtcpStreamStat rxStat = rtcp.rxStat;
		RtcpStreamStat txStat = rtcp.txStat;

		LOG(logINFO) << __FUNCTION__ << ": RTCP Rx jitter:"<<rxStat.jitterUsec.n<<"|"<<rxStat.jitterUsec.mean/1000<<"|"<<rxStat.jitterUsec.max/1000
                     <<"Usec pkt:"<<rxStat.pkt<<" Kbytes:"<<rxStat.bytes/1024<<" loss:"<<rxStat.loss<<" discard:"<<rxStat.discard<<" discarded frames buffer:"<<jbuf.discard;
		LOG(logINFO) << __FUNCTION__ << ": RTCP Tx jitter:"<<txStat.jitterUsec.n<<"|"<<txStat.jitterUsec.mean/1000<<"|"<<txStat.jitterUsec.max/1000
                     <<"Usec pkt:"<<txStat.pkt<<" Kbytes:"<<rxStat.bytes/1024<<" loss:"<< txStat.loss<<" discard:"<<txStat.discard;

		// MOS-LQ - Listening Quality
		/* represent loss dependent effective equipment impairment factor and percentage loss probability */
		const codec_emodel em = emodel_for_codec(infos.codecName);
		const float Ie = em.Ie;
		const float Bpl = em.Bpl;
		float Ie_eff_rx, Ppl_rx, Ie_eff_tx, Ppl_tx;
		float Ta = 0.0; /* Absolute Delay */
		/* pjmedia's RtcpStreamStat.pkt counts all packets observed at the
		 * RTP layer (including those later flagged as discard), so the
		 * denominator pkt+loss already covers discards. loss and discard
		 * are disjoint at the source. */
		Ppl_rx = (rxStat.loss+rxStat.discard) * 100.0 / (rxStat.pkt + rxStat.loss);
		Ppl_tx = (txStat.loss+txStat.discard) * 100.0 / (txStat.pkt + txStat.loss);

		float BurstR_rx = 1.0;
		Ie_eff_rx = (Ie + (95 - Ie) * Ppl_rx / (Ppl_rx/BurstR_rx + Bpl));
		int rfactor_rx = 100 - Ie_eff_rx;
		float mos_rx = rfactor_to_mos(rfactor_rx);
		float BurstR_tx = 1.0;
		/* Was using Ppl_rx in the Tx denominator (copy-paste of the Rx
		 * formula); Tx impairment must depend on Tx loss. */
		Ie_eff_tx = (Ie + (95 - Ie) * Ppl_tx / (Ppl_tx/BurstR_tx + Bpl));
		int rfactor_tx = 100 - Ie_eff_tx;
		float mos_tx = rfactor_to_mos(rfactor_tx);

		LOG(logINFO) << __FUNCTION__ <<": codec:"<< infos.codecName <<" Ie:"<< Ie
		             <<" Bpl:"<< Bpl <<" rtt:"<< rtcp.rttUsec.mean/1000
		             <<" mos_lq_tx:"<<mos_tx<<" mos_lq_rx:"<<mos_rx;
		rtt = rtcp.rttUsec.mean/1000;

		// MOS-CQ - Conversational Quality
		int mT = 100; // minimum  perceivable  delay "mT", 100ms is Applicable to all types of telephone conversations
		int sT = 1;   // delay  sensitivity "sT", 1 is Applicable to all types of telephone conversations
		float LOG2 = 0.301;
		float Id = 0; // impairment delay

		// G.107 : 7.4 Delay impairment factor, Id
		Ta = rtt/2 + jbuf.avgDelayMsec;
		if(Ta >= mT) {
			float X = (log10(Ta/mT)/LOG2);
			Id = 25.0 * (pow((1+pow(X,6.0*sT)),(1.0/(6.0*sT)))-3.0*pow((1.0+pow(X/3.0,6.0*sT)),(1.0/(6.0*sT)))+2);
		}
		int rfactor_rx_cq = rfactor_rx - Id;
		float mos_rx_cq = rfactor_to_mos(rfactor_rx_cq);
		LOG(logINFO) << __FUNCTION__ <<": Tx-mos-lq["<<mos_rx<<"] Tx-mos-cq["<<mos_rx_cq<<"] >> Ta["<<Ta<<"]jb-delay-ms["<<jbuf.avgDelayMsec<<"]";

		Ta = rtt/2 + txStat.jitterUsec.mean/500; // extrapolating dynamice jitter buffer ~jitterx2
		if(Ta >= mT) {
			float X = (log10(Ta/mT)/LOG2);
			Id = 25.0 * (pow((1+pow(X,6.0*sT)),(1.0/(6.0*sT)))-3.0*pow((1.0+pow(X/3.0,6.0*sT)),(1.0/(6.0*sT)))+2);
		}
		int rfactor_tx_cq = rfactor_tx - Id;
		/* Was converting rfactor_tx (LQ) instead of rfactor_tx_cq, so
		 * mos_tx_cq was identical to mos_tx_lq. */
		float mos_tx_cq = rfactor_to_mos(rfactor_tx_cq);
		LOG(logINFO) << __FUNCTION__ <<": Rx-mos-lq["<<mos_tx<<"] Rx-mos-cq["<<mos_tx_cq<<"] >> Ta["<<Ta<<"]RTCP_jitterX2ms["<<txStat.jitterUsec.mean/500<<"]";

		/* Plumb the worst-direction MOS values into Test so min_mos can
		 * actually gate pass/fail (LQ) and the JSON summary can report
		 * CQ. Across multiple streams (e.g. after re-INVITE) keep the
		 * lowest value seen. */
		{
			float worst_lq = (mos_rx    < mos_tx)    ? mos_rx    : mos_tx;
			float worst_cq = (mos_rx_cq < mos_tx_cq) ? mos_rx_cq : mos_tx_cq;
			if (test->mos == 0 || worst_lq < test->mos)
				test->mos = worst_lq;
			if (test->mos_cq == 0 || worst_cq < test->mos_cq)
				test->mos_cq = worst_cq;
		}

		// Another interesting study to consider ...
		// https://www.naun.org/main/NAUN/mcs/2002-124.pdf

		if (test->rtp_stats_count > 0)
			test->rtp_stats_json = test->rtp_stats_json + ',';

		// Energy fields are opt-in via energy_stats="true" on the action so
		// the default rtp_stats output stays lean. When off, the Tx/Rx
		// blocks end right after mos_cq; when on, we append the sampled
		// level_* counters plus the player_* cross-check on Tx.
		string tx_energy_json = "";
		string rx_energy_json = "";
		if (test->energy_stats) {
			tx_energy_json = ", "
				"\"level_peak\": "+to_string(test->tx_level_peak)+", "
				"\"level_avg\": "+to_string(test->tx_level_samples ? test->tx_level_sum / test->tx_level_samples : 0)+", "
				"\"voice_frames\": "+to_string(test->tx_voice_frames)+", "
				"\"samples\": "+to_string(test->tx_level_samples)+", "
				"\"player_level_peak\": "+to_string(test->tx_player_level_peak)+", "
				"\"player_level_avg\": "+to_string(test->tx_player_level_samples ? test->tx_player_level_sum / test->tx_player_level_samples : 0)+", "
				"\"player_voice_frames\": "+to_string(test->tx_player_voice_frames)+", "
				"\"player_samples\": "+to_string(test->tx_player_level_samples);
			rx_energy_json = ", "
				"\"level_peak\": "+to_string(test->rx_level_peak)+", "
				"\"level_avg\": "+to_string(test->rx_level_samples ? test->rx_level_sum / test->rx_level_samples : 0)+", "
				"\"voice_frames\": "+to_string(test->rx_voice_frames)+", "
				"\"samples\": "+to_string(test->rx_level_samples);
		}

		test->rtp_stats_json = test->rtp_stats_json + "{\"rtt\":"+to_string(rtt)+","
						"\"remote_rtp_socket\": \""+infos.remoteRtpAddress+"\", "
						"\"codec_name\": \""+infos.codecName+"\", "
						"\"clock_rate\": \""+to_string(infos.codecClockRate)+"\", "
						"\"Tx\":{"
							"\"jitter_avg\": "+to_string(txStat.jitterUsec.mean/1000)+", "
							"\"jitter_max\": "+to_string(txStat.jitterUsec.max/1000)+", "
							"\"pkt\": "+to_string(txStat.pkt)+", "
							"\"kbytes\": "+to_string(txStat.bytes/1024)+", "
							"\"loss\": "+to_string(txStat.loss)+", "
							"\"discard\": "+to_string(txStat.discard)+", "
							"\"mos_lq\": "+to_string(mos_tx)+", "
							"\"mos_cq\": "+to_string(mos_tx_cq)+tx_energy_json+"} "
						", \"Rx\":{"
							"\"jitter_avg\": "+to_string(rxStat.jitterUsec.mean/1000)+", "
							"\"jitter_max\": "+to_string(rxStat.jitterUsec.max/1000)+", "
							"\"pkt\": "+to_string(rxStat.pkt)+", "
							"\"kbytes\": "+to_string(rxStat.bytes/1024)+", "
							"\"loss\": "+to_string(rxStat.loss)+", "
							"\"discard\": "+to_string(jbuf.discard)+", "
							"\"mos_lq\": "+to_string(mos_rx)+", "
							"\"mos_cq\": "+to_string(mos_rx_cq)+rx_energy_json+"} "
						"}";
		test->rtp_stats_count++;
		test->rtp_stats_ready = true;
		/* Do not complete the test here: CallInfo may still hold a provisional code.
		   onCallState() and the main loop complete it and pick up rtp_stats_ready. */
	} catch (pj::Error e)  {
			LOG(logERROR) <<__FUNCTION__<<" error :" << e.status << std::endl;
	}
}

void TestCall::onStreamCreated(OnStreamCreatedParam &prm) {
	CallInfo ci = getInfo();
	LOG(logINFO) <<__FUNCTION__<<" id:"<<ci.id<<" idx["<<prm.streamIdx<<"]";
}

void TestCall::onCallState(OnCallStateParam &prm) {
	PJ_UNUSED_ARG(prm);

	if (prm.e.type == PJSIP_EVENT_TX_MSG) {
		pjsip_tx_data *pjsip_txdata = (pjsip_tx_data *) prm.e.body.txMsg.tdata.pjTxData;
		if (pjsip_txdata && pjsip_txdata->msg && pjsip_txdata->msg->type == PJSIP_REQUEST_MSG) {
			LOG(logINFO) <<__FUNCTION__<<": "+ pj2Str(pjsip_txdata->msg->line.req.method.name);
		}
	} else if (prm.e.type == PJSIP_EVENT_RX_MSG) {
		pjsip_rx_data *pjsip_rxdata = (pjsip_rx_data *) prm.e.body.rxMsg.rdata.pjRxData;
		if (pjsip_rxdata && pjsip_rxdata->msg_info.msg && pjsip_rxdata->msg_info.msg->type == PJSIP_REQUEST_MSG) {
			LOG(logINFO) <<__FUNCTION__<<": "+ pj2Str(pjsip_rxdata->msg_info.msg->line.req.method.name);
			std::string message;
			message.append(pjsip_rxdata->msg_info.msg_buf, pjsip_rxdata->msg_info.len);
			if (test) check_checks(test->checks, pjsip_rxdata->msg_info.msg, message);
		}

	}

	CallInfo ci = getInfo();
	LOG(logINFO) <<__FUNCTION__<<" ENTRY: state="<<ci.state<<" stateText="<<ci.stateText<<" disconnecting="<<disconnecting;

	if (disconnecting == true && ci.state != PJSIP_INV_STATE_DISCONNECTED) {
		LOG(logINFO) <<__FUNCTION__<<" EARLY_RETURN: disconnecting=true, state="<<ci.state<<" (not DISCONNECTED)";
		return;
	}

	int uri_prefix = 3; // sip:
	std::string remote_user("");
	std::string local_user("");
	std::size_t pos = ci.localUri.find("@");
	LOG(logINFO) <<__FUNCTION__<<": ["<< ci.localUri <<"]";
	if (ci.localUri[0] == '<')
		uri_prefix++;
	if (pos!=std::string::npos) {
		local_user = ci.localUri.substr(uri_prefix, pos - uri_prefix);
	}
	test->remote_uri = ci.remoteUri;
	test->local_uri = ci.localUri;
	test->remote_contact = ci.remoteContact;
	test->local_contact = ci.localContact;
	pos = ci.remoteUri.find("@");
	uri_prefix = 3;
	if (ci.remoteUri[0] != '<')
		uri_prefix++;
	if (pos!=std::string::npos) {
		remote_user = ci.remoteUri.substr(uri_prefix, pos - uri_prefix);
	}
	role = ci.role;

	if (test) {
		pjsip_tx_data *pjsip_data = (pjsip_tx_data *) prm.e.body.txMsg.tdata.pjTxData;

		if (pjsip_data && pjsip_data->tp_info.transport) {
			test->transport = pjsip_data->tp_info.transport->type_name;
			test->peer_socket = pjsip_data->tp_info.dst_name;
			test->peer_socket = test->peer_socket +":"+ std::to_string(pjsip_data->tp_info.dst_port);
		}
		if (test->state != VPT_DONE && test->wait_state && (int)test->wait_state <= (int)ci.state ) {
			test->state = VPT_RUN;
			LOG(logDEBUG) <<__FUNCTION__<<": [test-wait-return]";
		}

		LOG(logINFO) <<__FUNCTION__<<": ["<<getId()<<"]role["<<(ci.role==0?"CALLER":"CALLEE")<<"]id["<<ci.callIdString
                             <<"]["<<ci.localUri<<"]["<<ci.remoteUri<<"]["<< ci.stateText<<"|"<<ci.state<<"]";

		test->call_id = getId();
		test->sip_call_id = ci.callIdString;
	}
	if (test && (ci.state == PJSIP_INV_STATE_DISCONNECTED || ci.state == PJSIP_INV_STATE_CONFIRMED)) {
		std::string res = "call[" + std::to_string(ci.lastStatusCode) + "] reason["+ ci.lastReason +"]";
		test->connect_duration = ci.connectDuration.sec;
		test->setup_duration = ci.totalDuration.sec - ci.connectDuration.sec;
		test->result_cause_code = (int)ci.lastStatusCode;
		test->reason = ci.lastReason;
		if (ci.state == PJSIP_INV_STATE_DISCONNECTED || (test->hangup_duration && ci.connectDuration.sec >= test->hangup_duration) ){
			if (test->state != VPT_DONE) {
				test->update_result();
			}
			if (ci.state == PJSIP_INV_STATE_DISCONNECTED) {
				disconnecting = true;
			}
			if (ci.state == PJSIP_INV_STATE_CONFIRMED){
				CallOpParam prm(true);
				LOG(logINFO) <<__FUNCTION__<<": hangup : call in PJSIP_INV_STATE_CONFIRMED" ;
				hangup(prm);
				LOG(logINFO) <<__FUNCTION__<<": hangup ok";
			}
		}
	}
	if (ci.state == PJSIP_INV_STATE_EARLY && durationBeforeEarly == 0){
		durationBeforeEarly = ci.totalDuration.sec*1000 + ci.totalDuration.msec;
		LOG(logINFO) <<__FUNCTION__<<": RINGING/EARLY PDD: "<< durationBeforeEarly;
	}
	// Create player and recorder.
	// Skip when we already initiated hangup in the block above: pjsua starts
	// tearing media down and the call's conf_slot may already be invalid.
	if (ci.state == PJSIP_INV_STATE_CONFIRMED && !disconnecting){
		if (test->play.dtmf.length() > 0) {
			test->dtmf_sequence = parseDtmfSequence(test->play.dtmf);
			test->dtmf_seq_index = 0;
			LOG(logINFO) <<__FUNCTION__<<": [dtmf] parsed " << test->dtmf_sequence.size() << " chunks from: " << test->play.dtmf;
		}
		stream_to_call(this, ci.id, test->remote_user.c_str());
		if (!test->is_recording_running && test->record) {
			if (record_call("record_", this, ci.id, test->remote_user.c_str()) == PJ_SUCCESS) {
				test->is_recording_running = true;
			}
		}
		if (tx_recorder_id < 0 && test->record_tx) {
			record_tx_call("record_", this, test->remote_user.c_str());
		}
		attach_meter_sink(this, ci.id);
	}
	if (ci.state == PJSIP_INV_STATE_DISCONNECTED) {
		std::string res = "call[" + std::to_string(ci.lastStatusCode) + "] reason["+ ci.lastReason +"]";
		LOG(logINFO) <<__FUNCTION__<<": [Call disconnected] red:"<< res;
		if (player_id != -1) {
			LOG(logINFO) <<__FUNCTION__<<" [onCallState] destroying player_id="<<player_id;
			pjsua_player_destroy(player_id);
			player_id = -1;
		}
		if (recorder_id != -1){
			LOG(logINFO) <<__FUNCTION__<<" [onCallState] destroying recorder_id="<<recorder_id;
			pjsua_recorder_destroy(recorder_id);
			recorder_id = -1;
		}
		if (tx_recorder_id != -1){
			pjsua_recorder_destroy(tx_recorder_id);
			tx_recorder_id = -1;
		}
		if (tone_detector_id != -1){
			pjsua_tone_detector_destroy(tone_detector_id);
			tone_detector_id = -1;
		}
		detach_tonegen(this);
		detach_silence(this);
	}
}


/*
 * TestAccount implementation
 */

void TestAccount::setTest(Test *ptest) {
	test = ptest;
}

TestAccount::TestAccount() {
	test=NULL;
	config=NULL;
	hangup_duration=0;
	max_duration=0;
	ring_duration=0;
	call_count=-1;
	accept_label="-";
	early_media = false;
	response_delay = 0;
}

TestAccount::~TestAccount() {
	LOG(logINFO) << "[Account] is being deleted: No of calls=" << calls.size() ;
}


void TestAccount::onInstantMessage(OnInstantMessageParam &prm) {
	AccountInfo ai = this->getInfo();
	LOG(logINFO) << "[Account]["<<ai.id<<"]["<<ai.uri<<"] instant message received from["<< prm.fromUri<<"]message["<<prm.msgBody<<"]";
	if (message_count > 0) {
		message_count--;
	}
	if (testAccept) {
		testAccept->message = prm.msgBody;
		testAccept->update_result();
	}
}

void TestAccount::onInstantMessageStatus(OnInstantMessageStatusParam &prm) {
	AccountInfo ai = this->getInfo();
	LOG(logINFO) << "[Account]["<<ai.id<<"]["<<ai.uri<<"] instant message status received code:"<< prm.code;
	if (test) {
		LOG(logINFO) << "[Account] instant message status received updating test code:"<< prm.code;
		test->result_cause_code = (int)prm.code;
		test->reason = prm.reason;
		test->update_result();
	} else {
		LOG(logINFO) << "[Account] instant message status received, no test found";
	}

}

void TestAccount::onRegState(OnRegStateParam &prm) {
	AccountInfo ai = getInfo();
	LOG(logINFO) << (ai.regIsActive? "[Register] code:" : "[Unregister] code:") << prm.code ;
	if (!ai.regIsActive && prm.code == 200) unregistering = false;
	if (test) {
		if ( prm.rdata.pjRxData && prm.code != 408 && prm.code != PJSIP_SC_SERVICE_UNAVAILABLE) {
			pjsip_rx_data *pjsip_data = (pjsip_rx_data *) prm.rdata.pjRxData;
			test->transport = pjsip_data->tp_info.transport->type_name;
		}
		std::string res = "registration[" + std::to_string(prm.code) + "] reason["+ prm.reason + "] expiration[" + std::to_string(prm.expiration) +"]";
		test->result_cause_code = (int)prm.code;
		test->reason = prm.reason;
		test->update_result();
	}
}

void TestAccount::onIncomingCall(OnIncomingCallParam &iprm) {
	TestCall *call = new TestCall(this, iprm.callId);
	pjsip_rx_data *pjsip_data = (pjsip_rx_data *) iprm.rdata.pjRxData;

	std::string message;
	message.append(pjsip_data->msg_info.msg_buf, pjsip_data->msg_info.len);
	check_checks(checks, pjsip_data->msg_info.msg, message);

	CallInfo ci = call->getInfo();
	CallOpParam prm;
	prm.opt.textCount = 0;   // PSTN carriers reject m=text with 606
	AccountInfo acc_inf = getInfo();

	LOG(logINFO) <<__FUNCTION__<<":"<<" ["<< acc_inf.uri <<"]id["<<call->getId()<<"]from["<<ci.remoteUri<<"]to["<<ci.localUri<<"]id["<<ci.callIdString<<"]";
	if (!call->test) {
		string type("accept");
		LOG(logINFO)<<__FUNCTION__<<": max call duration["<< hangup_duration <<"]";
		call->test = new Test(config, type);
		call->test->checks = checks;
		call->test->hangup_duration = hangup_duration;
		call->test->max_duration = max_duration;
		call->test->ring_duration = ring_duration;
		call->test->re_invite_interval = re_invite_interval;
		call->test->expected_cause_code = 200;
		LOG(logINFO)<<__FUNCTION__<<": local["<< ci.localUri <<"]";

		call->test->local_user = ci.localUri;
		call->test->local_uri = ci.localUri;
		call->test->remote_user = ci.remoteUri;
		call->test->remote_uri = ci.remoteUri;
		call->test->label = accept_label;
		call->test->sip_call_id = ci.callIdString;
		call->test->transport = pjsip_data->tp_info.transport->type_name;
		call->test->peer_socket = iprm.rdata.srcAddress;
		call->test->state = VPT_RUN_WAIT;
		call->test->rtp_stats = rtp_stats = true;
		LOG(logINFO) <<__FUNCTION__<<": rtp_stats:" << rtp_stats;
		call->test->energy_stats = energy_stats;
		call->test->late_start = late_start;
		call->test->record_early = record_early;
		call->test->record = record;
		call->test->record_tx = record_tx;
		call->test->hangup_on_tone = hangup_on_tone;
		// Empty tones = detect_tone disabled; no silent fallback to a default pair.
		call->test->tones = tones;
		call->test->force_contact = force_contact;
		call->test->code = (pjsip_status_code) code;
		call->test->reason = reason;
		const PlayConfig &chosen = play.resolve(request_uri_user(pjsip_data->msg_info.msg));
		call->test->play = chosen;
		LOG(logINFO) <<__FUNCTION__<<": play kind:" << (int)chosen.kind
		             <<" file:" << chosen.file
		             <<" freqs:" << chosen.freqs.size()
		             <<" dtmf:" << chosen.dtmf;
		if (wait_state != INV_STATE_NULL)
			call->test->state = VPT_RUN_WAIT;

		call->test->early_media = early_media;
		call->test->response_delay = response_delay;
	}

	for (auto x_hdr : x_headers) {
		prm.txOption.headers.push_back(x_hdr);
	}

	if (response_delay > 0) {
		LOG(logINFO) << __FUNCTION__ << ": Not returning 100 due to response delay: " << response_delay << " ms";
		calls.push_back(call);
		config->new_calls_lock.lock();
		if (call_count > 0)
			call_count--;
		config->new_calls.push_back(call);
		config->new_calls_lock.unlock();
		return;
	}
	CallOpParam prm_100;
	prm_100.statusCode = PJSIP_SC_TRYING;
	call->answer(prm_100);

	LOG(logINFO) <<__FUNCTION__<<"returnning code:" << code <<" reason:"<< reason;
	if (code  >= 100 && code <= 699) {
		prm.statusCode = (pjsip_status_code) code;
	} else {
		prm.statusCode = PJSIP_SC_OK;
	}

	if (ring_duration > 0) {
		prm.statusCode = PJSIP_SC_RINGING;
		if (early_media)
			prm.statusCode = PJSIP_SC_PROGRESS;
	} else {
		if (reason.size() > 0) prm.reason = reason;
	}
	call->answer(prm);

	calls.push_back(call);
	config->new_calls_lock.lock();
	if (call_count > 0)
		call_count--;
	config->new_calls.push_back(call);
	config->new_calls_lock.unlock();
}


/*
 *  Test implementation
 */

Test::Test(Config *config, string type) : config(config), type(type) {
	char now[20] = {'\0'};
	get_time_string(now);
	start_time = now;
	LOG(logINFO)<<__FUNCTION__<<LOG_COLOR_INFO<<": New test created:"<<type<<LOG_COLOR_END;
}

void Test::get_mos() {
	std::string reference = "voice_ref_files/reference_8000_12s.wav";
	std::string degraded = "voice_files/" + remote_user + "_rec.wav";
	LOG(logINFO)<<__FUNCTION__<<": [call] mos["<<mos<<"] min-mos["<<min_mos<<"] "<< reference <<" vs "<< record_fn;
}

void jsonify(std::string *str) {
	size_t index = 0;
	while (true) {
		index = str->find("\\", index);
		if (index == std::string::npos) break;
		str->replace(index, 1, "\\\\");
		index += 2;
	}
	index = 0;
	while (true) {
		index = str->find("\"", index);
		if (index == std::string::npos) break;
		str->replace(index, 1, "\\\"");
		index += 2;
	}
}

void Test::update_result() {
		char now[20] = {'\0'};
		bool success = false;
		get_time_string(now);
		end_time = now;
		state = VPT_DONE;
		std::string res = "FAIL";

		LOG(logINFO)<<__FUNCTION__;

		if (type == "accept_message") {
			if (expected_message == "" || expected_message == message) {
				res= "PASS";
				success=true;
			} else {
				LOG(logINFO)<<__FUNCTION__<<"["<<expected_message<<"]!=["<<message<<"]\n";
				res= "FAIL";
				success=false;
			}
		}

		if (min_mos > 0 && mos == 0) {
				return;
		}
		if (rtp_stats && !rtp_stats_ready && result_cause_code < 300) {
			LOG(logINFO)<<__FUNCTION__<<" push_back rtp_stats";
			if (queued) return;
			queued = true;
			config->tests_with_rtp_stats.push_back(this);
			return;
		}
		std::lock_guard<std::mutex> lock(config->process_result);
		if (completed) {
			LOG(logINFO)<<__FUNCTION__<<"["<<this<<"]"<<" already completed\n";
			return;
		}
		LOG(logINFO)<<__FUNCTION__<<"["<<this<<"]"<<"  completing\n";
		completed = true;

		if (expected_duration && expected_duration != connect_duration) {
			success=false;
		} else if (max_duration && max_duration < connect_duration) {
			success=false;
		} else if(expected_cause_code == result_cause_code && mos >= min_mos) {
			res = "PASS";
			success=true;
		}
		
		// JSON report
		string jsonLocalUri = local_uri;
		jsonify(&jsonLocalUri);
		string jsonLocalContact = local_contact;
		jsonify(&jsonLocalContact);
		string jsonFrom = local_user;
		if (type == "accept")
			jsonFrom = remote_user;
		string jsonTo = remote_user;
		if (type == "accept")
			jsonTo = local_user;
		jsonify(&jsonFrom);
		jsonify(&jsonTo);
		string jsonRemoteUri = remote_uri;
		jsonify(&jsonRemoteUri);
		string jsonRemoteContact = remote_contact;
		jsonify(&jsonRemoteContact);
		string jsonCallid = sip_call_id;
		jsonify(&jsonCallid);
		string jsonReason = reason;
		jsonify(&jsonReason);

		const bool tone_detected_v = tone_detected.load();
		const unsigned tone_detected_ms_v = tone_detected_ms.load();
		LOG(logINFO)<<__FUNCTION__<<"["<<this<<"]"<<" completed tone_detected:"<< tone_detected_v
		            <<" tone_detected_ms:"<< tone_detected_ms_v;
		std::string result_line_json = "{"
				"\"label\": \""+label+"\", "
				"\"start\": \""+start_time+"\", "
				"\"end\": \""+end_time+"\", "
				"\"action\": \""+type+"\", "
				"\"from\": \""+jsonFrom+"\", "
				"\"to\": \""+jsonTo+"\", "

				"\"result\": \""+res+"\", "
				"\"expected_cause_code\": "+std::to_string(expected_cause_code)+", "
				"\"cause_code\": "+std::to_string(result_cause_code)+", "
				"\"reason\": \""+jsonReason+"\", "
				"\"callid\": \""+jsonCallid+"\", "
				"\"transport\": \""+transport+"\", "
				"\"peer_socket\": \""+peer_socket+"\", "
				"\"duration\": "+std::to_string(connect_duration)+", "
				"\"expected_duration\": "+std::to_string(expected_duration)+", "
				"\"max_duration\": "+std::to_string(max_duration)+", "
				"\"tone_detected\": "+std::to_string(tone_detected_v)+", "
				"\"tone_detected_ms\": "+std::to_string(tone_detected_ms_v)+", "
				"\"hangup_duration\": "+std::to_string(hangup_duration);
		if (dtmf_recv.length() > 0)
			result_line_json += ", \"dtmf_recv\": \""+dtmf_recv+"\"";


		result_line_json += ", \"call_info\":{"
				"\"local_uri\": \""+jsonLocalUri+"\", "
				"\"remote_uri\": \""+jsonRemoteUri+"\", "
				"\"local_contact\": \""+jsonLocalContact+"\", "
				"\"remote_contact\": \""+jsonRemoteContact+"\" "
				"}";

		if (type == "call") {
			result_line_json += ", \"sip_latency\" : {"
			            "\"invite100Ms\": "+std::to_string(sip_latency.invite100Ms)+", "
			            "\"invite18xMs\": "+std::to_string(sip_latency.invite18xMs)+", "
			            "\"invite200Ms\": "+std::to_string(sip_latency.invite200Ms)+" "
				    "}";
		}
		string result_checks_json {};
		int x {0};
		for (auto check : checks) {
			LOG(logINFO)<<__FUNCTION__<<"check header["<< check.hdr.hName <<"] result["<< check.result <<"]";
			if (x>0) result_checks_json += ",";
			string result = check.result ? "PASS": "FAIL";

			result_checks_json += "\""+to_string(x)+"\":{";
			if (check.regex.empty()) {
				result_checks_json += "\"header_name\": \""+check.hdr.hName+"\", "
							"\"header_value\": \""+check.hdr.hValue+"\", ";
			} else {
				string json_val {check.regex};
				jsonify(&json_val);
				result_checks_json += "\"method\": \""+check.method+"\", "
							"\"regex\": \""+json_val+"\", ";
			}
			result_checks_json += "\"result\": \""+ result +"\"}";
			x++;
		}
		if (!result_checks_json.empty())
			result_line_json += ", \"check\":{" + result_checks_json + "}";

		if (rtp_stats && rtp_stats_ready)
			result_line_json += ", \"rtp_stats\":[" + rtp_stats_json + "]";
		result_line_json += "}\n";

		config->result_file.write(result_line_json); // endline missing mutex sync 
		config->result_file.flush();
		LOG(logINFO)<<__FUNCTION__<<"["<<now<<"]" << result_line_json;

		LOG(logINFO)<<" ["<<type<<"]"<<endl;

		// prepare HTML report
		std::string td_style= "style='border-color:#98B4E5;border-style:solid;padding:3px;border-width:1px;'";
		std::string td_hd_style = "style='border-color:#98B4E5;background-color: #EEF2F5;border-style:solid;padding:3px;border-width:1px;'";
		std::string td_small_style="style='padding:1px;width:50%;border-style:solid;border-spacing:0px;border-width:1px;border-color:#98B4E5;text-align:center;font-size:8pt'";
		if (config->testResults.size() == 0){
			std::string headers = "<tr>"
				"<td "+td_hd_style+">label</td>"
				"<td "+td_hd_style+">start/end</td>"
				"<td "+td_hd_style+">type</td><td "+td_hd_style+">result</td>"
				"<td "+td_hd_style+">cause code</td><td "+td_hd_style+">reason</td>"
				"<td "+td_hd_style+">duration</td>"
				"<td "+td_hd_style+">from</td><td "+td_hd_style+">to</td>\r\n";
			config->testResults.push_back(headers);
		}
		std::string mos_color = "green";
		std::string code_color = "green";
		if (expected_cause_code != result_cause_code)
			code_color = "red";
		if (mos < min_mos)
			mos_color = "red";
		if (!success)
			res = "<font color='red'>"+res+"</font>";

		std::string html_duration_table = "<table><tr><td>expected</td><td>max</td><td>hangup</td><td>connect</td></tr><tr>"
			"<td "+td_small_style+">"+std::to_string(expected_duration)+"</td>"
			"<td "+td_small_style+">"+std::to_string(max_duration)+"</td>"
			"<td "+td_small_style+">"+std::to_string(hangup_duration)+"</td>"
			"<td "+td_small_style+">"+std::to_string(connect_duration)+"</td></tr></table>";
		type = type +"["+std::to_string(call_id)+"]transport["+transport+"]<br>peer socket["+peer_socket+"]<br>"+sip_call_id;
		std::string result = "<tr>"
			"<td "+td_style+">"+label+"</td>"
			"<td "+td_style+">"+start_time+"<br>"+end_time+"</td><td "+td_style+">"+type+"</td>"
			"<td "+td_style+">"+res+"</td>"
			"<td "+td_style+">"+std::to_string(expected_cause_code)+"|<font color="+code_color+">"+std::to_string(result_cause_code)+"</font></td>"
			"<td "+td_style+">"+reason+"</td>"
			"<td "+td_style+">"+html_duration_table+"</td>"
			"<td "+td_style+">"+local_user+"</td>"
			"<td "+td_style+">"+remote_user+"</td>"
			"</tr>\r\n";
		config->testResults.push_back(result);
}



/*
 * ResultFile implementation
 */

ResultFile::ResultFile(string name) : name(name) {
	open();
}

bool ResultFile::write(string res) {
	try {
		file << res;
	} catch (Error & err) {
		LOG(logINFO) <<__FUNCTION__<< "Exception: " << err.info() ;
		return false;
	}
	return true;
}

void ResultFile::flush() {
	file.flush();
}

bool ResultFile::open() {
	file.open(name.c_str(), std::fstream::in | std::fstream::out | std::fstream::app);
	if (file.is_open()) {
		LOG(logINFO) << "JSON result file:" << name << "\n";
	} else {
		std::cerr <<__FUNCTION__<< " [error] test can not open log file :" << name ;
		return false;
	}
	return true;
}

void ResultFile::close() {
	file.close();
}


/*
 * Config implementation
 */

Config::Config(string result_fn) : result_file(result_fn), action(this) {
	tls_cfg.ca_list = "";
	tls_cfg.private_key = "";
	tls_cfg.certificate = "";
	tls_cfg.verify_server = 0;
	tls_cfg.verify_client = 0;
	graceful_shutdown = false;
	rewrite_ack_transport = false;
	memset(&this->turn_config, 0, sizeof(turn_config_t));
}

void Config::set_output_file(string file_name) {
		result_file.flush();
		result_file.close();
		result_file.name = file_name;
		result_file.open();
}

void Config::log(std::string message) {
	LOG(logINFO) <<"[timestamp]"<< message ;
}

Config::~Config() {
	result_file.close();
}

bool Config::removeCall(TestCall *call) {
	bool found = false;
	for (auto it = calls.begin(); it != calls.end(); ++it) {
		if (*it == call) {
			found = true;
			calls.erase(it);
			break;
		}
	}
	if (found)
		delete call;
	return found;
}

void Config::createDefaultAccount() {
	AccountConfig acc_cfg;
	acc_cfg.idUri = "sip:default";
	acc_cfg.callConfig.timerUse = PJSUA_SIP_TIMER_INACTIVE;

	TestAccount *acc = createAccount(acc_cfg);
	LOG(logINFO) <<__FUNCTION__<<" created, default play:"<< acc->play.dflt.file <<" TURN:"<< acc_cfg.natConfig.turnEnabled;
}

TestAccount* Config::createAccount(AccountConfig acc_cfg) {
	TestAccount *account = new TestAccount();
	accounts.push_back(account);
	account->config = this;
	acc_cfg.mediaConfig.transportConfig.port = rtp_cfg.port;
	if (rtp_cfg.port_range == 0 || rtp_cfg.port_range < rtp_cfg.port) {
		acc_cfg.mediaConfig.transportConfig.portRange = rtp_cfg.port+10000;
		acc_cfg.mediaConfig.transportConfig.portRange = rtp_cfg.port_range;
	}
	LOG(logINFO) <<__FUNCTION__<<" rtp port range: "<<rtp_cfg.port<<"-"<<acc_cfg.mediaConfig.transportConfig.portRange;

	if (!ip_cfg.bound_address.empty()) {
		acc_cfg.mediaConfig.transportConfig.boundAddress = ip_cfg.bound_address;
	}
	if (!ip_cfg.public_address.empty()) {
		acc_cfg.mediaConfig.transportConfig.publicAddress = ip_cfg.public_address;
	}
	if (ip_cfg.public_address != "")
		acc_cfg.natConfig.sipStunUse = PJSUA_STUN_USE_DISABLED;
	account->create(acc_cfg);
	AccountInfo acc_inf = account->getInfo();
	LOG(logINFO) <<__FUNCTION__<< ": ["<< acc_inf.id << "]["<<acc_inf.uri<<"]";
	return account;
}

TestAccount* Config::findAccount(std::string account_name) {
	if (account_name.compare(0, 1, "+") == 0)
		account_name.erase(0,1);
	for (auto account : accounts) {
		AccountInfo acc_inf = account->getInfo();
		int proto_length = 4; // "sip:"
		if (acc_inf.uri.compare(0, 4, "sips") == 0)
			proto_length = 5;
		LOG(logINFO) <<__FUNCTION__<< ": [searching account]["<< acc_inf.id << "]["<<acc_inf.uri<<"]["<<acc_inf.uri.substr(proto_length)<<"]<>["<<account_name<<"]";
		if (acc_inf.uri.compare(proto_length, account_name.length(), account_name) == 0 ) {
			LOG(logINFO) <<__FUNCTION__<< ": found account id["<< acc_inf.id <<"] uri[" << acc_inf.uri <<"]";
			return account;
		}
	}
	return nullptr;
}

bool Config::process(std::string p_configFileName, std::string p_jsonResultFileName) {
	ezxml_t xml_actions, xml_action, xml_xhdr, xml_check, xml_param;
	configFileName = p_configFileName;
	ezxml_t xml_conf = ezxml_parse_file(configFileName.c_str());
	xml_conf_head = xml_conf; // saving the head if the linked list

	if(!xml_conf){
		LOG(logINFO) <<__FUNCTION__<< "[error] test can not load file :" << configFileName ;
		return false;
	}
replay:
	for (xml_param = ezxml_child(xml_conf, "param"); xml_param; xml_param=xml_param->next) {
		const char * n = ezxml_attr(xml_param, "name");
		const char * v = ezxml_attr(xml_param, "value");
		if (!n || !v) {
			LOG(logERROR) <<__FUNCTION__<<" invalid config param !";
			continue;
		}
		LOG(logINFO) <<__FUNCTION__<< " param ===> name["<<n<<"] value["<<v<<"]";
	}

	for (xml_actions = ezxml_child(xml_conf, "actions"); xml_actions; xml_actions=xml_actions->next) {
		LOG(logINFO) <<__FUNCTION__<< " ===> " << xml_actions->name;
		for (xml_action = ezxml_child(xml_actions, "action"); xml_action; xml_action=xml_action->next) {
			const char * val = ezxml_attr(xml_action,"type");
			if (!val) {
				LOG(logERROR) <<__FUNCTION__<<" invalid action !";
				continue;
			}

			SipHeaderVector x_hdrs = SipHeaderVector();
			for (xml_xhdr = ezxml_child(xml_action, "x-header"); xml_xhdr; xml_xhdr=xml_xhdr->next) {
				SipHeader sh = SipHeader();
				sh.hName = ezxml_attr(xml_xhdr, "name");
				sh.hValue = ezxml_attr(xml_xhdr, "value");
				if (sh.hValue.compare(0, 7, "VP_ENV_") == 0){
					if (const char* val = std::getenv(sh.hValue.c_str())) {
						LOG(logINFO) <<__FUNCTION__<< ":"<<sh.hValue<<" substitution x-header:"<<sh.hName<<" "<<val;
						sh.hValue = val;
					}
				}
				x_hdrs.push_back(sh);
			}
			vector<ActionCheck> checks;
			// TO DO: these checks sould use get/set params like we do with action params
			// <check-message>
			for (xml_check = ezxml_child(xml_action, "check-message"); xml_check; xml_check=xml_check->next) {
				ActionCheck check;
				check.type = "message";
				const char * val_inner = ezxml_attr(xml_check, "method");
				if (val_inner) {
					check.method = string(val_inner);
				} else {
					LOG(logERROR) <<__FUNCTION__<<"<check-message> missing [method] param !";
					continue;
				}
				val_inner = ezxml_attr(xml_check, "regex");
				if (val_inner) {
					check.regex = string(val_inner);
				} else {
					LOG(logERROR) <<__FUNCTION__<<"<check-message> missing [regex] param !";
					continue;
				}
				val_inner = ezxml_attr(xml_check, "code");
				if (val_inner) {
					check.code = atoi(val_inner);
				}
				val_inner = ezxml_attr(xml_check, "fail_on_match");
				if (val_inner) {
					check.fail_on_match = stob(val_inner);
				}
				LOG(logINFO) << __FUNCTION__ << " check-message: method[" << check.method << "] regex[" << check.regex<<"] fail_on_match[" << check.fail_on_match << "]";

				checks.push_back(check);
			}
			// <checks-header>
			for (xml_check = ezxml_child(xml_action, "check-header"); xml_check; xml_check=xml_check->next) {
				ActionCheck check;
				check.type = "header";
				const char * val_inner = ezxml_attr(xml_check, "name");
				if (!val_inner) {
					LOG(logERROR) <<__FUNCTION__<<" missing action check header name !";
					continue;
				}
				check.hdr.hName = val_inner;
				val_inner = ezxml_attr(xml_check, "value");
				if (val_inner) {
					check.hdr.hValue = val_inner;
				} else {
					val_inner = ezxml_attr(xml_check, "regex");
					if (val_inner) {
						std::string tmp_val;
						tmp_val.assign(val_inner);
						check.hdr.hValue = "regex/" + tmp_val;
					}
				}
				val_inner = ezxml_attr(xml_check, "fail_on_match");
				if (val_inner) {
					check.fail_on_match = stob(val_inner);
				}
				LOG(logINFO) <<__FUNCTION__<< " check-header:" << check.hdr.hName << " " << check.hdr.hValue << " fail_on_match: " << check.fail_on_match;

				checks.push_back(check);
			}
			string action_type = ezxml_attr(xml_action,"type");;
			LOG(logINFO) <<__FUNCTION__<< " ===> action/" << action_type;
			if (action_type == "replay") goto replay;
			vector<ActionParam> params = action.get_params(action_type);
			if (params.size() == 0) {
				LOG(logERROR) <<__FUNCTION__<< ": params not found for action:" << action_type << std::endl;
				continue;
			}

			for (auto &param : params) {
				action.set_param(param, ezxml_attr(xml_action, param.name.c_str()));
			}
			PlaySet play_set = parse_play_children(xml_action);
			if (!play_set.by_called.empty() && action_type != "accept")
				LOG(logWARNING) <<__FUNCTION__<< ": <play called=...> is only resolved on accept, ignored on action/" << action_type;
			if ( action_type.compare("wait") == 0 ) action.do_wait(params);
			else if ( action_type.compare("message") == 0 ) action.do_message(params, checks, x_hdrs);
			else if ( action_type.compare("accept_message") == 0 ) action.do_accept_message(params, checks, x_hdrs);
			else if ( action_type.compare("call") == 0 ) action.do_call(params, checks, x_hdrs, play_set.dflt);
			else if ( action_type.compare("accept") == 0 ) action.do_accept(params, checks, x_hdrs, play_set);
			else if ( action_type.compare("register") == 0 ) action.do_register(params, checks, x_hdrs);
			else if ( action_type.compare("alert") == 0 ) action.do_alert(params);
			else if ( action_type.compare("codec") == 0 ) action.do_codec(params);
			else if ( action_type.compare("turn") == 0 ) action.do_turn(params);

		}
	}
	return true;
}


/*
 * Alert implementation
 */

Alert::Alert(Config * p_config){
	curl = curl_easy_init();
	config = p_config;
}
void Alert::prepare(void){
//	std::string date = "Date: Mon, 29 Nov 2010 21:54:29 +1100\r\n";
//	upload_data.payload_content.push_back(date);
	alert_server_url = config->alert_server_url;
	std::string to = "To: <"+config->alert_email_to+">\r\n";
	upload_data.payload_content.push_back(to);
	std::string from = "From: <"+config->alert_email_from+">\r\n";
	upload_data.payload_content.push_back(from);
	std::string messageId = "Message-ID: <dcd7cb36-11db-487a-9f3a-e652a9458efd@rfcpedant.example.org>\r\n";
	upload_data.payload_content.push_back(messageId);
	std::string subject = "Subject: VoIP Patrol test report\r\n";
	upload_data.payload_content.push_back(subject);
	std::string content_type = "Content-type: text/html\r\n";
	upload_data.payload_content.push_back(content_type);
	std::string bodySeparator = "\r\n";
	upload_data.payload_content.push_back(bodySeparator);

	std::string tb_style = "style='font-size:8pt;font-family:\"DejaVu Sans\",Verdana;"
                                       "border-collapse:collapse;border-spacing:0px;"
                                       "border-style:solid;border-width:1px;text-align:center;'";
	std::string html_start = "<html><table "+tb_style+">";
	upload_data.payload_content.push_back(html_start);
	for (auto & testResult : config->testResults) {
		upload_data.payload_content.push_back(testResult);
	}
	std::string html_end = "</table></html>\n\r";
	upload_data.payload_content.push_back(html_end);
}

void Alert::send(void) {
	CURLcode res = CURLE_OK;
	struct curl_slist *recipients = NULL;
	upload_data.lines_read = 0;
	LOG(logINFO) <<__FUNCTION__<< " smtp" << config->alert_server_url;
	if (config->alert_server_url.empty() || config->alert_email_to.empty() || config->alert_email_from.empty())
		return;

	prepare();
	if(curl) {
		curl_easy_setopt(curl, CURLOPT_URL, alert_server_url.c_str());
		curl_easy_setopt(curl, CURLOPT_MAIL_FROM, alert_email_from.c_str());
		recipients = curl_slist_append(recipients, config->alert_email_to.c_str());
		curl_easy_setopt(curl, CURLOPT_MAIL_RCPT, recipients);
		curl_easy_setopt(curl, CURLOPT_READFUNCTION, &Alert::payload_source);
		curl_easy_setopt(curl, CURLOPT_READDATA, &upload_data);
		curl_easy_setopt(curl, CURLOPT_UPLOAD, 1L);
		curl_easy_setopt(curl, CURLOPT_IPRESOLVE, CURL_IPRESOLVE_V4);
		res = curl_easy_perform(curl);
		if(res != CURLE_OK)
		std::cerr << "curl_easy_perform() failed: "  << curl_easy_strerror(res) << alert_server_url <<"\n";
		curl_slist_free_all(recipients);
		curl_easy_cleanup(curl);
	}
	LOG(logINFO) << "email alert sent...\n";
}

size_t Alert::payload_source(void *ptr, size_t size, size_t nmemb, void *userp) {
	upload_data_t *upload_data = (upload_data_t *)userp;
	const char *data;

	if((size == 0) || (nmemb == 0) || ((size*nmemb) < 1)) {
		return 0;
	}

	if(upload_data->lines_read >= upload_data->payload_content.size())
		return 0;
	data = upload_data->payload_content[upload_data->lines_read].c_str();
	if(data) {
		size_t len = strlen(data);
		memcpy(ptr, data, len);
		upload_data->lines_read++;
		return len;
	}

	return 0;
}

/*
*   VoipPatrolEndpoint implementation
*/

void VoipPatrolEnpoint::onSelectAccount(OnSelectAccountParam &param) {
	LOG(logDEBUG) <<__FUNCTION__<<" account_index:" << param.accountIndex << "\n" << param.rdata.wholeMsg ;
	pjsip_rx_data *pjsip_data = (pjsip_rx_data *) param.rdata.pjRxData;
	pjsip_to_hdr* to_hdr = (pjsip_to_hdr*) pjsip_msg_find_hdr(pjsip_data->msg_info.msg, PJSIP_H_TO, NULL);
	const pjsip_sip_uri* sip_uri = (pjsip_sip_uri*) pjsip_uri_get_uri(to_hdr->uri);
	std::string to(sip_uri->user.ptr, sip_uri->user.slen);
	LOG(logINFO) <<__FUNCTION__<<" to:" << to ;

	TestAccount* account = config->findAccount(to);
	if (!account) {
		account = config->findAccount("default");
	}
	if (!account) return;

	LOG(logINFO) << __FUNCTION__ << " account_index:" << param.accountIndex << " response_delay:" << account->response_delay << " ring_duration:" << account->ring_duration;

	AccountInfo acc_info = account->getInfo();
	param.accountIndex = acc_info.id;
}

void VoipPatrolEnpoint::setCodecs(string &name, int priority) {
	const CodecInfoVector2 codecs = codecEnum2();
	transform(name.begin(), name.end(), name.begin(), ::tolower);
	for (auto & c : codecs) {
		string id = c.codecId;
		transform(id.begin(), id.end(), id.begin(), ::tolower);
		std::size_t found = id.find(name);
		if (found!=std::string::npos ||  name.compare("all") == 0) {
			LOG(logINFO) <<__FUNCTION__<<" codec id:"<< c.codecId << " new priority:" << priority;
			codecSetPriority(c.codecId, priority);
		} else {
			LOG(logINFO) <<__FUNCTION__<< " codec id:" << c.codecId << " priority:" << unsigned(c.priority);
		}
	}
}

int main(int argc, char **argv){
	int ret = 0;

	pjsip_cfg_t *pjsip_config = pjsip_cfg();
	LOG(logINFO) <<"pjsip_config->tsx.t1 :" << pjsip_config->tsx.t1 <<"\n";

	pjsip_cfg()->endpt.disable_secure_dlg_check = 1;

	VoipPatrolEnpoint ep;

	std::string conf_fn = "conf.xml";
	std::string log_fn = "";
	std::string log_test_fn = "results.json";
	int port = 5070;
	int log_level_console = 2;
	int log_level_file = 10;
	Config config(log_test_fn);
	bool tcp_only = false;
	bool udp_only = false;
	int timer_ms = 0;
	int max_calls = 60;
	std::vector<std::string> nameservers;
	config.rtp_cfg.port = 4000;
	ep.config = &config;
	config.ep = &ep;

	// command line argument
	for (int i = 1; i < argc; ++i) {
		std::string arg = argv[i];
		if ((arg == "-h") || (arg == "--help")) {
			LOG(logINFO) <<"\n"<< argv[0] <<"                                \n"\
            " -v --version                      voip_patrol version       \n"\
            " --log-level-file <0-10>           file log level            \n"\
            " --log-level-console <0-10>        console log level         \n"\
            " -p --port <5060>                  local port                \n"\
            " -c,--conf <conf.xml>              XML scenario file         \n"\
            " -l,--log <logfilename>            voip_patrol log file name \n"\
            " -t, timer_ms <ms>                 pjsua timer_d for transaction default to 32s\n"\
            " -o,--output <result.json>         json result file name, another file suffixed with \".pjsua\" will also be created with all the logs from PJ-SIP \n"\
            " --tls-calist <path/file_name>     TLS CA list (pem format)     \n"\
            " --tls-privkey <path/file_name>    TLS private key (pem format) \n"\
            " --tls-cert <path/file_name>       TLS certificate (pem format) \n"\
            " --tls-verify-server               TLS verify server certificate \n"\
            " --tls-verify-client               TLS verify client certificate \n"\
            " --rewrite-ack-transport           WIP first use case of rewriting messages before they are sent \n"\
            " --graceful-shutdown               Wait a few seconds when shuting down\n"\
            " --tcp / --udp                     Only listen to TCP/UDP    \n"\
            " --ip-addr <IP>                    Use the specifed address as SIP and RTP addresses\n"\
            " --bound-addr <IP>                 Bind transports to this IP interface\n"\
            " --rtp-port <1-65535>              Starting port of the range used for RTP\n"\
            " --rtp-port-end <1-65535>          End of of the range range used for RTP\n"\
            " --record-dir <path>               Directory where call recordings are written (default /voice_files/)\n"\
            " --max-calls <N>                   Maximum number of concurrent calls (default 50)\n"\
            " --nameserver <IP|host>            DNS nameserver for SIP SRV/NAPTR resolution; repeat for multiple\n"\
            "                                                             \n";
			return 0;
		} else if ( (arg == "-v") || (arg == "--version") ) {
			LOG(logINFO) <<"version: voip_patrol "<<VERSION<<std::endl;
			return 0;
		} else if ( (arg == "-c") || (arg == "--conf") ) {
			if (i + 1 < argc) {
				conf_fn = argv[++i];
			}
		} else if ( (arg == "-t") || (arg == "--timer_ms") ) {
			if (i + 1 < argc) {
				timer_ms = atoi(argv[++i]);
			}
		} else if ( arg == "--max-calls" ) {
			if (i + 1 < argc) {
				max_calls = atoi(argv[++i]);
			}
		} else if ( arg == "--nameserver" ) {
			if (i + 1 < argc) {
				nameservers.push_back(argv[++i]);
			}
		} else if ( (arg == "--graceful-shutdown") ) {
			config.graceful_shutdown = true;
		} else if ( (arg == "--tcp") ) {
			tcp_only = true;
		} else if ( (arg == "--udp") ) {
			udp_only = true;
		} else if ( (arg == "--rewrite-ack-transport") ) {
			config.rewrite_ack_transport = true;
		} else if ( (arg == "--log-level-file") ) {
			if (i + 1 < argc) {
				log_level_file = atoi(argv[++i]);
			}
		} else if ( (arg == "--log-level-console") ) {
			if (i + 1 < argc) {
				log_level_console = atoi(argv[++i]);
			}
		} else if ( (arg == "-l") || (arg == "--log")) {
			if (i + 1 < argc) {
				log_fn = argv[++i];
			}
		} else if (arg == "--ip-addr") {
			config.ip_cfg.public_address = strip_ip_brackets(argv[++i]);
			if (config.ip_cfg.bound_address == "") {
				if (!is_ipv6_literal(config.ip_cfg.public_address)) {
					config.ip_cfg.bound_address = "0.0.0.0";
				}
			}
		} else if (arg == "--bound-addr") {
			config.ip_cfg.bound_address = strip_ip_brackets(argv[++i]);
		} else if (arg == "--rtp-port") {
			config.rtp_cfg.port = atoi(argv[++i]);
		} else if (arg == "--rtp-port-end") {
			config.rtp_cfg.port_range = atoi(argv[++i]);
		} else if (arg == "--record-dir") {
			if (i + 1 < argc) {
				config.record_dir = argv[++i];
				if (!config.record_dir.empty() && config.record_dir.back() != '/') {
					config.record_dir.push_back('/');
				}
			}
		} else if (arg == "--tls-privkey") {
			config.tls_cfg.private_key = argv[++i];
		} else if (arg == "--tls-verify-client") {
			config.tls_cfg.verify_client = 1;
		} else if (arg == "--tls-verify-server") {
			config.tls_cfg.verify_server = 1;
		} else if (arg == "--tls-calist") {
			config.tls_cfg.ca_list = argv[++i];
		} else if (arg == "--tls-cert") {
			config.tls_cfg.certificate = argv[++i];
		} else if ( (arg == "-p") || (arg == "--port")) {
			if (i + 1 < argc) {
				port = atoi(argv[++i]);
			}
		} else if ( (arg == "-o") || (arg == "--output")) {
			if (i + 1 < argc) {
				log_test_fn = argv[++i];
				config.set_output_file(log_test_fn);
			}
		}
	}

	config.ip_cfg.public_address = strip_ip_brackets(config.ip_cfg.public_address);
	config.ip_cfg.bound_address = strip_ip_brackets(config.ip_cfg.bound_address);
	bool public_is_v6 = is_ipv6_literal(config.ip_cfg.public_address);
	bool bound_is_v6 = is_ipv6_literal(config.ip_cfg.bound_address);

	FILELog::ReportingLevel() = (TLogLevel)log_level_console;
	if ( log_fn.length() > 0 ) {
		FILELog::ReportingLevel() = logDEBUG3;
		FILE* log_fd = fopen(log_fn.c_str(), "w");
		Output2FILE::Stream() = log_fd;
	}
	if (log_fn.empty()) log_fn = log_test_fn;
	string log_fn_pjsua = log_fn + ".pjsua";
	LOG(logINFO) << "\n* * * * * * *\n"
		"voip_patrol version: "<<VERSION<<"\n"
		"configuration: "<<conf_fn<<"\n"
		"log file (voip_patrol): "<<log_fn<<"\n"
		"log file (pjsua): "<<log_fn_pjsua<<"\n"
		"output file: "<<log_test_fn<<"\n"
		"public_address: "<<config.ip_cfg.public_address<<"\n"
		"bound_address: "<<config.ip_cfg.bound_address<<"\n"
		"* * * * * * *\n";

	if (udp_only && tcp_only) {
		udp_only = false;
		tcp_only = false;
	}

	//pjsip_cfg()->tsx.t1 = 100;
	//pjsip_cfg()->tsx.t2 = 100;
	//pjsip_cfg()->tsx.t4 = 1000;
	if (timer_ms > 0)
		pjsip_cfg()->tsx.td = timer_ms;

	try {
		ep.libCreate();
		if (config.rewrite_ack_transport) {
			/* Register stateless server module */
			pj_status_t status = -1;
			struct pjsua_data* pjsua_var = pjsua_get_var();
			status = pjsip_endpt_register_module(pjsua_var->endpt, &mod_voip_patrol);
			PJ_ASSERT_RETURN(status == PJ_SUCCESS, status);
		}
		EpConfig ep_cfg;
		ep_cfg.uaConfig.maxCalls = max_calls;
		ep_cfg.logConfig.level = log_level_file;
		ep_cfg.logConfig.consoleLevel = log_level_console;
		std::string pj_log_fn =  log_fn_pjsua;
		ep_cfg.logConfig.filename = pj_log_fn.c_str();
		ep_cfg.medConfig.ecTailLen = 0; // disable echo canceller
		ep_cfg.medConfig.noVad = 1;
		for (const auto& ns : nameservers) {
			ep_cfg.uaConfig.nameserver.push_back(ns);
			LOG(logINFO) << "nameserver: " << ns;
		}
		ep.libInit(ep_cfg);
		// pjsua_set_null_snd_dev() before calling pjsua_start().

		TransportConfig tcfg4;
		TransportConfig tcfg6;
		tcfg4.port = port;
		if (!public_is_v6)
			tcfg4.publicAddress = config.ip_cfg.public_address;
		if (!bound_is_v6)
			tcfg4.boundAddress = config.ip_cfg.bound_address;

		tcfg6.port = port;
		if (public_is_v6)
			tcfg6.publicAddress = config.ip_cfg.public_address;
		if (bound_is_v6)
			tcfg6.boundAddress = config.ip_cfg.bound_address;
		if (tcfg6.boundAddress.empty())
			tcfg6.boundAddress = "::";

		bool has_transport = false;

		// TCP and UDP transports
		if (!tcp_only) {
			try {
				config.transport_id_udp = ep.transportCreate(PJSIP_TRANSPORT_UDP, tcfg4);
				has_transport = true;
			} catch (Error & err) {
				config.transport_id_udp = -1;
				LOG(logINFO) <<__FUNCTION__<<": IPv4 UDP transport failed: " << err.info();
			}
		}
		if (!udp_only) {
			try {
				config.transport_id_tcp = ep.transportCreate(PJSIP_TRANSPORT_TCP, tcfg4);
				has_transport = true;
			} catch (Error & err) {
				config.transport_id_tcp = -1;
				LOG(logINFO) <<__FUNCTION__<<": IPv4 TCP transport failed: " << err.info();
			}
		}
#if PJ_HAS_IPV6
		if (!tcp_only) {
			try {
				config.transport_id_udp6 = ep.transportCreate(PJSIP_TRANSPORT_UDP6, tcfg6);
				has_transport = true;
			} catch (Error & err) {
				config.transport_id_udp6 = -1;
				LOG(logINFO) <<__FUNCTION__<<": IPv6 UDP transport failed: " << err.info();
			}
		}
		if (!udp_only) {
			try {
				config.transport_id_tcp6 = ep.transportCreate(PJSIP_TRANSPORT_TCP6, tcfg6);
				has_transport = true;
			} catch (Error & err) {
				config.transport_id_tcp6 = -1;
				LOG(logINFO) <<__FUNCTION__<<": IPv6 TCP transport failed: " << err.info();
			}
		}
#endif
		if (!has_transport) {
			LOG(logINFO) <<__FUNCTION__<<": No usable SIP transports available";
			return 1;
		}
	} catch (Error & err) {
		LOG(logINFO) <<__FUNCTION__<<": Exception: " << err.info() ;
		return 1;
	}

	if (!udp_only) {
		try {
			// TLS transport
			TransportConfig tcfg4;
			TransportConfig tcfg6;
			tcfg4.port = port+1;
			if (!public_is_v6)
				tcfg4.publicAddress = config.ip_cfg.public_address;
			if (!bound_is_v6)
				tcfg4.boundAddress = config.ip_cfg.bound_address;

			tcfg6.port = port+1;
			if (public_is_v6)
				tcfg6.publicAddress = config.ip_cfg.public_address;
			if (bound_is_v6)
				tcfg6.boundAddress = config.ip_cfg.bound_address;
			if (tcfg6.boundAddress.empty())
				tcfg6.boundAddress = "::";

			// Optional, set CA/certificate/private key files.
			tcfg4.tlsConfig.CaListFile = config.tls_cfg.ca_list;
			tcfg4.tlsConfig.certFile = config.tls_cfg.certificate;
			tcfg4.tlsConfig.privKeyFile = config.tls_cfg.private_key;
			tcfg4.tlsConfig.verifyServer = config.tls_cfg.verify_server;
			tcfg4.tlsConfig.verifyClient = config.tls_cfg.verify_client;
			tcfg6.tlsConfig = tcfg4.tlsConfig;
			// Optional, set ciphers. You can select a certain cipher/rearrange the order of ciphers here.
			// tcfg.tlsConfig.ciphers = ep.utilSslGetAvailableCiphers();
			try {
				config.transport_id_tls = ep.transportCreate(PJSIP_TRANSPORT_TLS, tcfg4);
				LOG(logINFO) <<__FUNCTION__<<": TLS tcfg.tlsConfig.ca_list      :"<< tcfg4.tlsConfig.CaListFile;
				LOG(logINFO) <<__FUNCTION__<<": TLS tcfg.tlsConfig.certFile     :"<< tcfg4.tlsConfig.certFile;
				LOG(logINFO) <<__FUNCTION__<<": TLS tcfg.tlsConfig.privKeyFile  :"<< tcfg4.tlsConfig.privKeyFile;
				LOG(logINFO) <<__FUNCTION__<<": TLS tcfg.tlsConfig.verifyServer :"<< tcfg4.tlsConfig.verifyServer;
				LOG(logINFO) <<__FUNCTION__<<": TLS tcfg.tlsConfig.verifyClient :"<< tcfg4.tlsConfig.verifyClient;
				LOG(logINFO) <<__FUNCTION__<<": TLS supported :"<< config.tls_cfg.certificate;
			} catch (Error & err) {
				config.transport_id_tls = -1;
				LOG(logINFO) <<__FUNCTION__<<": TLS not supported, see README. " << err.info() ;
			}
#if PJ_HAS_IPV6
			try {
				config.transport_id_tls6 = ep.transportCreate(PJSIP_TRANSPORT_TLS6, tcfg6);
				LOG(logINFO) <<__FUNCTION__<<": TLSv6 supported :"<< config.tls_cfg.certificate;
			} catch (Error & err) {
				config.transport_id_tls6 = -1;
				LOG(logINFO) <<__FUNCTION__<<": TLSv6 not supported, see README. " << err.info() ;
			}
#endif
		} catch (Error & err) {
			config.transport_id_tls = -1;
			config.transport_id_tls6 = -1;
			LOG(logINFO) <<__FUNCTION__<<": Exception: TLS not supported, see README. " << err.info() ;
		}
	}

	try {
		// load config and execute test
		pjsua_set_null_snd_dev();
		ep.libStart();

		config.createDefaultAccount();
		config.process(conf_fn, log_test_fn);

		LOG(logINFO) <<__FUNCTION__<<": final wait complete all...";
		vector<ActionParam> params = config.action.get_params("wait");
		config.action.set_param_by_name(&params, "complete", "true");
		if (config.graceful_shutdown) { // make sure all the tests are completed
			config.action.set_param_by_name(&params, "ms", "-1");
		} else {
			config.action.set_param_by_name(&params, "ms", "32000");
		}
		config.action.do_wait(params);

		LOG(logINFO) <<__FUNCTION__<<": checking alerts...";

		// send email reporting
		Alert alert(&config);
		alert.send();

		LOG(logINFO) <<__FUNCTION__<<": hangup all calls..." ;
		if (config.graceful_shutdown) // a little room to terminate transactions
			pj_thread_sleep(2000);

		ret = PJ_SUCCESS;
	} catch (Error &err) {
		LOG(logINFO) <<__FUNCTION__<<": Exception: " << err.info() ;
		ret = 1;
	}

	bool disconnecting = true;
	while (disconnecting) {
		disconnecting = false;
		for (auto & call : config.calls) {
			pjsua_call_info pj_ci;
			CallInfo ci;
			if (call->is_disconnecting()) { // wait for call disconnections
					LOG(logINFO) <<__FUNCTION__<<": wait for call disconnections, removing call["<< call->getId() <<"]["<< call <<"] "<< config.removeCall(call);
					if (call->test && call->test->completed) config.removeCall(call);
					disconnecting = true;
					continue;
			}
			pj_status_t status = pjsua_call_get_info(call->getId(), &pj_ci);
			LOG(logINFO) <<__FUNCTION__<<": disconnecting >>> call["<< call->getId() <<"]["<< call <<"] ";
			if (status != PJ_SUCCESS) {
				LOG(logINFO) <<__FUNCTION__<<": can not get call info, removing call["<< call->getId() <<"]["<< call <<"] "<< config.removeCall(call);
				continue;
			}
			ci.fromPj(pj_ci);

			CallOpParam prm(true);
			if (ci.state != PJSIP_INV_STATE_DISCONNECTED) {
				disconnecting = true;
				try {
					call->hangup(prm);
				} catch (pj::Error e)  {
					LOG(logERROR) <<__FUNCTION__<<" error :" << e.status;
				}
			} else {
				LOG(logINFO) <<__FUNCTION__<<": disconnected call["<< call->getId() <<"]["<< call <<"]";
				pj_thread_sleep(500);
			}
		}
		pj_thread_sleep(50);
	}

	try {
		ep.libDestroy();
	} catch (Error &err) {
		LOG(logINFO) <<__FUNCTION__<<": Exception: " << err.info() ;
		ret = 1;
	}

	if (ret == PJ_SUCCESS) {
		LOG(logINFO) <<__FUNCTION__<<": Success" ;
	} else {
		LOG(logINFO) <<__FUNCTION__<<": Error Found" ;
	}

	LOG(logINFO) <<__FUNCTION__<<": Watch completed, exiting  /('l')" ;
	return ret;
}
