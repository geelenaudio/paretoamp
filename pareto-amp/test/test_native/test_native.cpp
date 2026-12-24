/**
 * Native unit tests – audio_util (gainDbToLinear), snapcast_protocol, eq_coeffs.
 * Run with: pio test -e native
 */

#include <unity.h>
#include "audio_util.h"
#include "snapcast_protocol.h"
#include "eq_coeffs.h"
#include "eq_types.h"
#include "idf_events.h"
#include "idf_mode_manager.h"
#include "dlna_ssdp.h"
#include <cstring>
#include <cmath>
#include <type_traits>
#include <initializer_list>

void setUp(void) {}
void tearDown(void) {}

void test_gainDbToLinear_zero(void) {
  float v = geelen::gainDbToLinear(0);
  TEST_ASSERT_FLOAT_WITHIN(1e-6f, 1.f, v);
}

void test_gainDbToLinear_negative_40(void) {
  float v = geelen::gainDbToLinear(-40);
  TEST_ASSERT_TRUE(v <= 0.f);
}

void test_gainDbToLinear_negative_12(void) {
  float v = geelen::gainDbToLinear(-12);
  float expected = powf(10.f, -12.f / 20.f);
  TEST_ASSERT_FLOAT_WITHIN(1e-5f, expected, v);
}

void test_gainDbToLinear_plus_6(void) {
  float v = geelen::gainDbToLinear(6);
  float expected = powf(10.f, 6.f / 20.f);
  TEST_ASSERT_FLOAT_WITHIN(1e-5f, expected, v);
}

void test_parseSnapcastBaseHeader_too_short(void) {
  uint8_t buf[10] = {0};
  uint16_t type = 0xFFFF;
  uint32_t payload_size = 0xFFFFFFFF;
  TEST_ASSERT_FALSE(geelen::parseSnapcastBaseHeader(buf, 10, type, payload_size));
}

void test_parseSnapcastBaseHeader_exact_26(void) {
  uint8_t buf[26];
  memset(buf, 0, sizeof(buf));
  buf[0] = 0x04;  /* type = 4 (WireChunk), little-endian */
  buf[1] = 0x00;
  buf[22] = 0x10;  /* payload_size = 16, little-endian */
  buf[23] = 0x00;
  buf[24] = 0x00;
  buf[25] = 0x00;
  uint16_t type = 0;
  uint32_t payload_size = 0;
  TEST_ASSERT_TRUE(geelen::parseSnapcastBaseHeader(buf, 26, type, payload_size));
  TEST_ASSERT_EQUAL_UINT16(4, type);
  TEST_ASSERT_EQUAL_UINT32(16, payload_size);
}

void test_parseSnapcastBaseHeader_large_payload(void) {
  uint8_t buf[26];
  memset(buf, 0, sizeof(buf));
  buf[0] = 0x00;
  buf[1] = 0x00;
  buf[22] = 0x00;
  buf[23] = 0x00;
  buf[24] = 0x02;  /* 0x00020000 = 131072 LE */
  buf[25] = 0x00;
  uint16_t type = 0;
  uint32_t payload_size = 0;
  TEST_ASSERT_TRUE(geelen::parseSnapcastBaseHeader(buf, 26, type, payload_size));
  TEST_ASSERT_EQUAL_UINT32(131072u, payload_size);
}

void test_buildSnapcastHelloFrame_roundtrip(void) {
  uint8_t out[512];
  size_t n = geelen::buildSnapcastHelloFrame(
      out, sizeof(out),
      "aa:bb:cc:dd:ee:ff",
      "geelen-amp",
      "Snapclient",
      "0.1.0",
      "ESP-IDF",
      "xtensa",
      1);
  TEST_ASSERT_GREATER_THAN_size_t(geelen::SNAPCAST_BASE_HEADER_SIZE + 4u, n);

  /* Parse the base header we just produced and confirm it decodes cleanly. */
  uint16_t type = 0;
  uint32_t payload_size = 0;
  TEST_ASSERT_TRUE(geelen::parseSnapcastBaseHeader(out, n, type, payload_size));
  TEST_ASSERT_EQUAL_UINT16(geelen::SNAPCAST_MSG_HELLO, type);

  /* payload_size must equal (total bytes) − header, and must match the
   * length of the JsonMessage uint32 prefix + JSON bytes. */
  TEST_ASSERT_EQUAL_UINT32((uint32_t)(n - geelen::SNAPCAST_BASE_HEADER_SIZE),
                           payload_size);

  /* The payload's first 4 bytes are the json length, LE. */
  const uint8_t* payload = out + geelen::SNAPCAST_BASE_HEADER_SIZE;
  const uint32_t json_len =
      (uint32_t)payload[0] | ((uint32_t)payload[1] << 8) |
      ((uint32_t)payload[2] << 16) | ((uint32_t)payload[3] << 24);
  TEST_ASSERT_EQUAL_UINT32(payload_size - 4u, json_len);

  /* Spot-check a few JSON fields by substring. This doesn't prove the JSON
   * is RFC-8259-valid, but with snprintf and ASCII-only inputs it is. */
  const char* json = (const char*)(payload + 4);
  TEST_ASSERT_NOT_NULL(strstr(json, "\"MAC\":\"aa:bb:cc:dd:ee:ff\""));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"HostName\":\"geelen-amp\""));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"ClientName\":\"Snapclient\""));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"Arch\":\"xtensa\""));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"OS\":\"ESP-IDF\""));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"Version\":\"0.1.0\""));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"SnapStreamProtocolVersion\":2"));
  TEST_ASSERT_NOT_NULL(strstr(json, "\"Instance\":1"));
}

void test_buildSnapcastHelloFrame_out_too_small(void) {
  uint8_t out[32];   /* way too small for even the base header+payload */
  size_t n = geelen::buildSnapcastHelloFrame(
      out, sizeof(out),
      "aa:bb:cc:dd:ee:ff", "host", "Snapclient", "0.1.0", "ESP-IDF",
      "xtensa", 1);
  TEST_ASSERT_EQUAL_size_t(0u, n);
}

void test_buildSnapcastHelloFrame_null_inputs(void) {
  uint8_t out[256];
  TEST_ASSERT_EQUAL_size_t(0u, geelen::buildSnapcastHelloFrame(
      out, sizeof(out), nullptr, "h", "c", "v", "o", "a", 1));
  TEST_ASSERT_EQUAL_size_t(0u, geelen::buildSnapcastHelloFrame(
      nullptr, sizeof(out), "m", "h", "c", "v", "o", "a", 1));
}

static geelen::EqBand makeBand(float f, float g, float q, geelen::EqFilterType ty, uint8_t slope) {
  geelen::EqBand b{};
  b.freq_hz = f;
  b.gain_db = g;
  b.q = q;
  b.type = ty;
  b.slope_db_oct = slope;
  return b;
}

void test_eqBuildStageList_bell_bypass_zero_gain(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  bands[0] = makeBand(1000.f, 0.f, 1.2f, geelen::EqFilterType::Bell, 12);
  geelen::EqStage st[geelen::EQ_MAX_STAGES_PER_LAYER];
  size_t n = geelen::eqBuildStageList(44100.f, bands, 1, st);
  TEST_ASSERT_EQUAL_size_t(0u, n);
}

void test_eqBuildStageList_bell_three_db_one_stage(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  bands[0] = makeBand(1000.f, 3.f, 1.2f, geelen::EqFilterType::Bell, 12);
  geelen::EqStage st[geelen::EQ_MAX_STAGES_PER_LAYER];
  size_t n = geelen::eqBuildStageList(44100.f, bands, 1, st);
  TEST_ASSERT_EQUAL_size_t(1u, n);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)geelen::EqStageKind::Biquad, (uint8_t)st[0].kind);
}

void test_eqBuildStageList_lowpass_24_two_biquads(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  bands[0] = makeBand(5000.f, 0.f, 1.f, geelen::EqFilterType::LowPass, 24);
  geelen::EqStage st[geelen::EQ_MAX_STAGES_PER_LAYER];
  size_t n = geelen::eqBuildStageList(44100.f, bands, 1, st);
  TEST_ASSERT_EQUAL_size_t(2u, n);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)geelen::EqStageKind::Biquad, (uint8_t)st[0].kind);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)geelen::EqStageKind::Biquad, (uint8_t)st[1].kind);
}

void test_eqBuildStageList_lowpass_6_one_pole(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  bands[0] = makeBand(1000.f, 0.f, 1.f, geelen::EqFilterType::LowPass, 6);
  geelen::EqStage st[geelen::EQ_MAX_STAGES_PER_LAYER];
  size_t n = geelen::eqBuildStageList(44100.f, bands, 1, st);
  TEST_ASSERT_EQUAL_size_t(1u, n);
  TEST_ASSERT_EQUAL_UINT8((uint8_t)geelen::EqStageKind::OnePoleLp, (uint8_t)st[0].kind);
}

void test_eqLinearMagProduct_bell_boost_at_centre(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  bands[0] = makeBand(1000.f, 6.f, 1.f, geelen::EqFilterType::Bell, 12);
  geelen::EqStage st[geelen::EQ_MAX_STAGES_PER_LAYER];
  size_t n = geelen::eqBuildStageList(44100.f, bands, 1, st);
  float lin = geelen::eqLinearMagProduct(st, n, 1000.f, 44100.f);
  float expected = powf(10.f, 6.f / 20.f);
  TEST_ASSERT_FLOAT_WITHIN(0.02f * expected, expected, lin);
}

void test_eqPeakGainDb_max_of_l_and_r(void) {
  /* Auto headroom on Louder split uses max(peak(L), peak(R)) from the band
   * lists even when the software cascade is off. */
  geelen::EqBand left[geelen::EQ_MAX_BANDS]{};
  geelen::EqBand right[geelen::EQ_MAX_BANDS]{};
  left[0] = makeBand(1000.f, 3.f, 1.f, geelen::EqFilterType::Bell, 12);
  right[0] = makeBand(1000.f, 6.f, 1.f, geelen::EqFilterType::Bell, 12);
  const float pL = geelen::eqPeakGainDb(44100.f, left, 1);
  const float pR = geelen::eqPeakGainDb(44100.f, right, 1);
  const float peak = pL > pR ? pL : pR;
  TEST_ASSERT_TRUE(pR > pL);
  TEST_ASSERT_FLOAT_WITHIN(0.05f, pR, peak);
  TEST_ASSERT_FLOAT_WITHIN(0.4f, 6.f + geelen::EQ_INTERSAMPLE_HEADROOM_DB, pR);
  TEST_ASSERT_FLOAT_WITHIN(0.4f, 3.f + geelen::EQ_INTERSAMPLE_HEADROOM_DB, pL);
}

void test_eqHwSlotCost_bell_is_one(void) {
  geelen::EqBand b = makeBand(1000.f, 0.f, 1.2f, geelen::EqFilterType::Bell, 12);
  TEST_ASSERT_EQUAL_UINT8(1, geelen::eqHwSlotCost(b));
}

void test_eqHwSlotCost_lp24_is_two(void) {
  geelen::EqBand b = makeBand(1000.f, 0.f, 1.f, geelen::EqFilterType::LowPass, 24);
  TEST_ASSERT_EQUAL_UINT8(2, geelen::eqHwSlotCost(b));
}

void test_eqHwSlotCost_hp12_is_one(void) {
  geelen::EqBand b = makeBand(1000.f, 0.f, 1.f, geelen::EqFilterType::HighPass, 12);
  TEST_ASSERT_EQUAL_UINT8(1, geelen::eqHwSlotCost(b));
}

void test_eqHwSlotTotal_eight_times_24_is_16(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  for (size_t i = 0; i < 8; ++i) {
    bands[i] = makeBand(1000.f, 0.f, 1.f, geelen::EqFilterType::HighPass, 24);
  }
  TEST_ASSERT_EQUAL_size_t(16u, geelen::eqHwSlotTotal(bands, 8));
  TEST_ASSERT_TRUE(geelen::eqHwSlotTotal(bands, 8) > geelen::EQ_HW_MAX_SLOTS);
}

void test_eqHwSlotTotal_seven_times_24_is_14(void) {
  geelen::EqBand bands[geelen::EQ_MAX_BANDS]{};
  for (size_t i = 0; i < 7; ++i) {
    bands[i] = makeBand(1000.f, 0.f, 1.f, geelen::EqFilterType::LowPass, 24);
  }
  TEST_ASSERT_EQUAL_size_t(14u, geelen::eqHwSlotTotal(bands, 7));
  TEST_ASSERT_TRUE(geelen::eqHwSlotTotal(bands, 7) <= geelen::EQ_HW_MAX_SLOTS);
}

/* --- Phase 0: event taxonomy stability ------------------------------------
 *
 * These checks exist so the native build catches accidental enum reorderings
 * or struct-size changes that would silently desynchronise producers and
 * handlers. The IDF-only event-loop machinery is not exercised here (no
 * esp_event on the host); on-device `supervisorBegin` is the smoke test for
 * actual dispatch end-to-end.
 */

void test_q131_zero(void);
void test_q131_one_saturates(void);
void test_q131_neg_one_saturates(void);
void test_q131_half(void);
void test_q131_neg_half(void);
void test_q131_nan_is_zero(void);
void test_q131_roundtrip_quarter(void);
void test_q131_identity_biquad_b0(void);
void test_q5_27_identity_biquad_b0(void);
void test_tas5825m_feedback_a1_a2_negated(void);
void test_volume_pct_to_tas_mute(void);
void test_volume_pct_to_tas_unity(void);
void test_volume_pct_to_tas_31_is_about_minus_10db(void);
void test_volume_pct_to_tas_50_is_about_minus_6db(void);

void test_event_ids_are_stable(void) {
  /* Adding a new event at the end of the enum is fine. Reordering or
   * inserting in the middle changes the wire-style integer ids handlers
   * register against — guard with explicit equality so a careless edit
   * shows up in CI. */
  TEST_ASSERT_EQUAL_INT(0,  EV_NONE);
  TEST_ASSERT_EQUAL_INT(1,  EV_WIFI_UP);
  TEST_ASSERT_EQUAL_INT(2,  EV_WIFI_DOWN);
  TEST_ASSERT_EQUAL_INT(3,  EV_WIFI_AP_FALLBACK);
  TEST_ASSERT_EQUAL_INT(4,  EV_MODE_CHANGE_REQUESTED);
  TEST_ASSERT_EQUAL_INT(5,  EV_MODE_STARTED);
  TEST_ASSERT_EQUAL_INT(6,  EV_MODE_STOPPED);
  TEST_ASSERT_EQUAL_INT(7,  EV_VOICE_SCHEDULE_BOOT);
  TEST_ASSERT_EQUAL_INT(8,  EV_VOICE_PROMPT_FINISHED);
  TEST_ASSERT_EQUAL_INT(9,  EV_VOICE_BOOT_DONE);
  TEST_ASSERT_EQUAL_INT(10, EV_A2DP_CONNECTED);
  TEST_ASSERT_EQUAL_INT(11, EV_A2DP_DISCONNECTED);
  TEST_ASSERT_EQUAL_INT(12, EV_A2DP_PAIRING);
  TEST_ASSERT_EQUAL_INT(13, EV_SNAP_CONNECTED);
  TEST_ASSERT_EQUAL_INT(14, EV_SNAP_DISCONNECTED);
  TEST_ASSERT_EQUAL_INT(15, EV_DLNA_PLAY_REQUESTED);
  TEST_ASSERT_EQUAL_INT(16, EV_STATE_DIFF);
  TEST_ASSERT_EQUAL_INT(17, EV_WIFI_PROBE_START);
  TEST_ASSERT_EQUAL_INT(18, EV_WIFI_PROBE_RESULT);
  TEST_ASSERT_EQUAL_INT(19, EV_USB_MOUNTED);
  TEST_ASSERT_EQUAL_INT(20, EV_USB_STREAMING);
  TEST_ASSERT_EQUAL_INT(21, EV_USB_STOPPED);
  TEST_ASSERT_EQUAL_INT(22, EV_ARB_GRACE_EXPIRED);
  TEST_ASSERT_EQUAL_INT(23, EV_SPOTIFY_IDLE_TIMEOUT);
  TEST_ASSERT_EQUAL_INT(24, EV_MDNS_ANNOUNCE);
  TEST_ASSERT_EQUAL_INT(25, EV_COUNT_);
}

void test_event_payloads_are_pod(void) {
  /* `esp_event_post_to` does an internal `memcpy(len)` of the payload into
   * the loop's queue ring, so payload structs MUST be standard layout +
   * trivially copyable. C++17 type traits cover both properties. */
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_wifi_up_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_wifi_up_t>::value);
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_wifi_down_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_wifi_down_t>::value);
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_wifi_probe_result_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_wifi_probe_result_t>::value);
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_mode_change_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_mode_change_t>::value);
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_voice_prompt_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_voice_prompt_t>::value);
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_dlna_play_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_dlna_play_t>::value);
  TEST_ASSERT_TRUE(std::is_standard_layout<ev_state_diff_t>::value);
  TEST_ASSERT_TRUE(std::is_trivially_copyable<ev_state_diff_t>::value);
}

/* --- Phase 5: Mode FSM transition policy ----------------------------------
 *
 * Pins the Mode Manager's pure decision function so a careless edit to the
 * "reboot vs hot-swap" matrix shows up in CI before it reaches a flashed
 * device. Today every cross-mode transition rebooots; once `IProducer`
 * lands for snap / test-tone, the diagonal block of non-Bluetooth pairs
 * flips to HotSwap and these tests update accordingly.
 */

void test_mode_fsm_noop_for_same_source(void) {
  using geelen_idf::ModeTransitionResult;
  using namespace geelen_idf::mode_source;
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kBluetooth, kBluetooth));
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kSnapclient, kSnapclient));
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kDlna, kDlna));
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kTestTone, kTestTone));
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kUsb, kUsb));
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kAirPlay, kAirPlay));
  TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::Noop,
                        (int)geelen_idf::decideTransition(kSpotify, kSpotify));
}

void test_mode_fsm_bluetooth_either_side_reboots(void) {
  using geelen_idf::ModeTransitionResult;
  using namespace geelen_idf::mode_source;
  /* Any transition that crosses Bluetooth must reboot until Bluedroid
   * de-init becomes safe at runtime. */
  for (uint8_t other : {kSnapclient, kDlna, kTestTone, kUsb, kAirPlay, kSpotify}) {
    TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::RebootRequired,
                          (int)geelen_idf::decideTransition(kBluetooth, other));
    TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::RebootRequired,
                          (int)geelen_idf::decideTransition(other, kBluetooth));
  }
}

void test_mode_fsm_usb_either_side_reboots(void) {
  using geelen_idf::ModeTransitionResult;
  using namespace geelen_idf::mode_source;
  for (uint8_t other : {kSnapclient, kDlna, kTestTone}) {
    TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::RebootRequired,
                          (int)geelen_idf::decideTransition(kUsb, other));
    TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::RebootRequired,
                          (int)geelen_idf::decideTransition(other, kUsb));
  }
}

void test_mode_fsm_non_bluetooth_currently_reboots(void) {
  /* Today the non-Bluetooth diagonal also reboots because Snap / TestTone
   * lifecycles are owned by app_main rather than IProducer. The next
   * phase flips this branch to HotSwap; flipping the assertion is the
   * canary that the producer wiring landed. */
  using geelen_idf::ModeTransitionResult;
  using namespace geelen_idf::mode_source;
  for (uint8_t a : {kSnapclient, kDlna, kTestTone}) {
    for (uint8_t b : {kSnapclient, kDlna, kTestTone}) {
      if (a == b) continue;
      TEST_ASSERT_EQUAL_INT((int)ModeTransitionResult::RebootRequired,
                            (int)geelen_idf::decideTransition(a, b));
    }
  }
}

void test_mode_fsm_name_for_source(void) {
  using namespace geelen_idf::mode_source;
  TEST_ASSERT_EQUAL_STRING("Bluetooth",  geelen_idf::nameForSource(kBluetooth));
  TEST_ASSERT_EQUAL_STRING("Snapclient", geelen_idf::nameForSource(kSnapclient));
  TEST_ASSERT_EQUAL_STRING("DLNA",       geelen_idf::nameForSource(kDlna));
  TEST_ASSERT_EQUAL_STRING("TestTone",   geelen_idf::nameForSource(kTestTone));
  TEST_ASSERT_EQUAL_STRING("USB",        geelen_idf::nameForSource(kUsb));
  TEST_ASSERT_EQUAL_STRING("AirPlay",    geelen_idf::nameForSource(kAirPlay));
  TEST_ASSERT_EQUAL_STRING("Spotify",    geelen_idf::nameForSource(kSpotify));
  TEST_ASSERT_EQUAL_STRING("?",          geelen_idf::nameForSource(99));
}

static const char* kDlnaTestUdn = "uuid:5f9e4a40-80f3-da59-9448-geelenamp00";

static const char* kDlnaHostThenSt =
    "M-SEARCH * HTTP/1.1\r\n"
    "HOST: 239.255.255.250:1900\r\n"
    "MAN: \"ssdp:discover\"\r\n"
    "MX: 1\r\n"
    "ST: upnp:rootdevice\r\n"
    "\r\n";

void test_dlna_ssdp_host_line_is_not_st(void) {
  char st[128];
  TEST_ASSERT_TRUE(geelen_idf::dlnaParseHeader(kDlnaHostThenSt, "ST", st, sizeof(st)));
  TEST_ASSERT_EQUAL_STRING("upnp:rootdevice", st);
  const char* out[geelen_idf::kDlnaSsdpMaxTargets];
  const size_t n = geelen_idf::dlnaSearchTargets(
      st, kDlnaTestUdn, out, geelen_idf::kDlnaSsdpMaxTargets);
  TEST_ASSERT_EQUAL_size_t(1, n);
  TEST_ASSERT_EQUAL_STRING("upnp:rootdevice", out[0]);
}

void test_dlna_ssdp_st_before_host_and_lowercase(void) {
  const char* before =
      "M-SEARCH * HTTP/1.1\r\n"
      "ST: urn:schemas-upnp-org:device:MediaRenderer:1\r\n"
      "HOST: 239.255.255.250:1900\r\n"
      "\r\n";
  char st[128];
  TEST_ASSERT_TRUE(geelen_idf::dlnaParseHeader(before, "ST", st, sizeof(st)));
  TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:device:MediaRenderer:1", st);

  const char* lower =
      "M-SEARCH * HTTP/1.1\r\n"
      "HOST: 239.255.255.250:1900\r\n"
      "st: upnp:rootdevice\r\n"
      "\r\n";
  TEST_ASSERT_TRUE(geelen_idf::dlnaParseHeader(lower, "ST", st, sizeof(st)));
  TEST_ASSERT_EQUAL_STRING("upnp:rootdevice", st);
}

void test_dlna_ssdp_missing_st_yields_no_target(void) {
  const char* pkt =
      "M-SEARCH * HTTP/1.1\r\n"
      "HOST: 239.255.255.250:1900\r\n"
      "MAN: \"ssdp:discover\"\r\n"
      "\r\n";
  char st[128] = "stale";
  TEST_ASSERT_FALSE(geelen_idf::dlnaParseHeader(pkt, "ST", st, sizeof(st)));
  const char* out[geelen_idf::kDlnaSsdpMaxTargets];
  TEST_ASSERT_EQUAL_size_t(
      0, geelen_idf::dlnaSearchTargets("", kDlnaTestUdn, out, geelen_idf::kDlnaSsdpMaxTargets));
  TEST_ASSERT_EQUAL_size_t(
      0, geelen_idf::dlnaSearchTargets(nullptr, kDlnaTestUdn, out, geelen_idf::kDlnaSsdpMaxTargets));
}

void test_dlna_ssdp_media_renderer_is_one_target(void) {
  const char* st = "urn:schemas-upnp-org:device:MediaRenderer:1";
  const char* out[geelen_idf::kDlnaSsdpMaxTargets];
  const size_t n = geelen_idf::dlnaSearchTargets(
      st, kDlnaTestUdn, out, geelen_idf::kDlnaSsdpMaxTargets);
  TEST_ASSERT_EQUAL_size_t(1, n);
  TEST_ASSERT_EQUAL_STRING(st, out[0]);
}

void test_dlna_ssdp_all_yields_six_advertisements(void) {
  const char* out[geelen_idf::kDlnaSsdpMaxTargets];
  const size_t n = geelen_idf::dlnaSearchTargets(
      "ssdp:all", kDlnaTestUdn, out, geelen_idf::kDlnaSsdpMaxTargets);
  TEST_ASSERT_EQUAL_size_t(6, n);
  TEST_ASSERT_EQUAL_STRING("upnp:rootdevice", out[0]);
  TEST_ASSERT_EQUAL_STRING(kDlnaTestUdn, out[1]);
  TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:device:MediaRenderer:1", out[2]);
  TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:service:AVTransport:1", out[3]);
  TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:service:RenderingControl:1", out[4]);
  TEST_ASSERT_EQUAL_STRING("urn:schemas-upnp-org:service:ConnectionManager:1", out[5]);
}

void test_dlna_uuid_from_mac_is_rfc_uuid(void) {
  const uint8_t mac[6] = {0x80, 0xf3, 0xda, 0x59, 0x94, 0x48};
  char u[40];
  TEST_ASSERT_TRUE(geelen_idf::dlnaUuidFromMac(mac, u, sizeof(u)));
  TEST_ASSERT_EQUAL_STRING("5f9e4a40-80f3-4000-8000-80f3da599448", u);
  TEST_ASSERT_EQUAL_INT('4', u[14]);
  TEST_ASSERT_EQUAL_INT('8', u[19]);
  TEST_ASSERT_FALSE(geelen_idf::dlnaUuidFromMac(mac, u, 36));
}

void test_dlna_ssdp_media_server_yields_none(void) {
  const char* out[geelen_idf::kDlnaSsdpMaxTargets];
  const size_t n = geelen_idf::dlnaSearchTargets(
      "urn:schemas-upnp-org:device:MediaServer:1", kDlnaTestUdn, out,
      geelen_idf::kDlnaSsdpMaxTargets);
  TEST_ASSERT_EQUAL_size_t(0, n);
}

void test_event_payload_sizes(void) {
  /* Pin sizes so a future struct change is visible. The DLNA URI is the
   * largest payload by far; keeping it ≤ 256 bytes bounds the per-post
   * memcpy cost on the producer side and matches the rest of the firmware
   * which uses 256-char URI buffers (see s_current_uri in idf_dlna.cpp). */
  TEST_ASSERT_EQUAL_size_t(4, sizeof(ev_wifi_up_t));
  TEST_ASSERT_EQUAL_size_t(1, sizeof(ev_wifi_down_t));
  TEST_ASSERT_EQUAL_size_t(2, sizeof(ev_wifi_probe_result_t));
  TEST_ASSERT_EQUAL_size_t(2, sizeof(ev_mode_change_t));
  TEST_ASSERT_EQUAL_size_t(2, sizeof(ev_voice_prompt_t));
  TEST_ASSERT_EQUAL_size_t(256, sizeof(ev_dlna_play_t));
  TEST_ASSERT_EQUAL_size_t(8, sizeof(ev_state_diff_t));
}

int main(int argc, char** argv) {
  (void)argc;
  (void)argv;
  UNITY_BEGIN();
  RUN_TEST(test_gainDbToLinear_zero);
  RUN_TEST(test_gainDbToLinear_negative_40);
  RUN_TEST(test_gainDbToLinear_negative_12);
  RUN_TEST(test_gainDbToLinear_plus_6);
  RUN_TEST(test_parseSnapcastBaseHeader_too_short);
  RUN_TEST(test_parseSnapcastBaseHeader_exact_26);
  RUN_TEST(test_parseSnapcastBaseHeader_large_payload);
  RUN_TEST(test_buildSnapcastHelloFrame_roundtrip);
  RUN_TEST(test_buildSnapcastHelloFrame_out_too_small);
  RUN_TEST(test_buildSnapcastHelloFrame_null_inputs);
  RUN_TEST(test_eqBuildStageList_bell_bypass_zero_gain);
  RUN_TEST(test_eqBuildStageList_bell_three_db_one_stage);
  RUN_TEST(test_eqBuildStageList_lowpass_24_two_biquads);
  RUN_TEST(test_eqBuildStageList_lowpass_6_one_pole);
  RUN_TEST(test_eqLinearMagProduct_bell_boost_at_centre);
  RUN_TEST(test_eqPeakGainDb_max_of_l_and_r);
  RUN_TEST(test_eqHwSlotCost_bell_is_one);
  RUN_TEST(test_eqHwSlotCost_lp24_is_two);
  RUN_TEST(test_eqHwSlotCost_hp12_is_one);
  RUN_TEST(test_eqHwSlotTotal_eight_times_24_is_16);
  RUN_TEST(test_eqHwSlotTotal_seven_times_24_is_14);
  RUN_TEST(test_event_ids_are_stable);
  RUN_TEST(test_event_payloads_are_pod);
  RUN_TEST(test_dlna_ssdp_host_line_is_not_st);
  RUN_TEST(test_dlna_ssdp_st_before_host_and_lowercase);
  RUN_TEST(test_dlna_ssdp_missing_st_yields_no_target);
  RUN_TEST(test_dlna_ssdp_media_renderer_is_one_target);
  RUN_TEST(test_dlna_ssdp_all_yields_six_advertisements);
  RUN_TEST(test_dlna_ssdp_media_server_yields_none);
  RUN_TEST(test_dlna_uuid_from_mac_is_rfc_uuid);
  RUN_TEST(test_event_payload_sizes);
  RUN_TEST(test_mode_fsm_noop_for_same_source);
  RUN_TEST(test_mode_fsm_bluetooth_either_side_reboots);
  RUN_TEST(test_mode_fsm_usb_either_side_reboots);
  RUN_TEST(test_mode_fsm_non_bluetooth_currently_reboots);
  RUN_TEST(test_mode_fsm_name_for_source);
  RUN_TEST(test_q131_zero);
  RUN_TEST(test_q131_one_saturates);
  RUN_TEST(test_q131_neg_one_saturates);
  RUN_TEST(test_q131_half);
  RUN_TEST(test_q131_neg_half);
  RUN_TEST(test_q131_nan_is_zero);
  RUN_TEST(test_q131_roundtrip_quarter);
  RUN_TEST(test_q131_identity_biquad_b0);
  RUN_TEST(test_q5_27_identity_biquad_b0);
  RUN_TEST(test_tas5825m_feedback_a1_a2_negated);
  RUN_TEST(test_volume_pct_to_tas_mute);
  RUN_TEST(test_volume_pct_to_tas_unity);
  RUN_TEST(test_volume_pct_to_tas_31_is_about_minus_10db);
  RUN_TEST(test_volume_pct_to_tas_50_is_about_minus_6db);
  return UNITY_END();
}
