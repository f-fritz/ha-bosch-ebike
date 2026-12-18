#ifdef USE_ESP32

#include "bosch_ebike_ldi.h"
#include "esphome/core/log.h"
#include "esphome/core/helpers.h"
#include "esphome/core/application.h"
#include <strings.h>  // strcasecmp

extern "C" {
#include "esp_bt.h"
#include "esp_log.h"
#include "nvs_flash.h"
#include "nimble/nimble_port.h"
#include "nimble/nimble_port_freertos.h"
#include "host/ble_hs.h"
#include "host/ble_uuid.h"
#include "host/ble_gap.h"
#include "host/ble_gatt.h"
#include "nimble/hci_common.h"  // BLE_HCI_ADV_FILT_* advertising filter policies
#include "host/util/util.h"
#include "services/gap/ble_svc_gap.h"
#include "services/gatt/ble_svc_gatt.h"
// NVS-backed bond store (provided by NimBLE's ble_store_config helper)
void ble_store_config_init(void);
}

namespace esphome {
namespace bosch_ebike_ldi {

static const char *const TAG = "bosch_ebike_ldi";

// Spec V1.0: 0000xxxx-eaa2-11e9-81b4-2a2ae2dbcce4 with xxxx=eb20/eb21.
// NimBLE expects 128-bit UUIDs in little-endian byte order.
const uint8_t LDI_SERVICE_UUID128[16] = {
    0xe4, 0xcc, 0xdb, 0xe2, 0x2a, 0x2a, 0xb4, 0x81,
    0xe9, 0x11, 0xa2, 0xea, 0x20, 0xeb, 0x00, 0x00,
};
const uint8_t LDI_LIVE_DATA_CHR_UUID128[16] = {
    0xe4, 0xcc, 0xdb, 0xe2, 0x2a, 0x2a, 0xb4, 0x81,
    0xe9, 0x11, 0xa2, 0xea, 0x21, 0xeb, 0x00, 0x00,
};

// Proprietary Bosch service carrying the battery's lifetime energy counter
// (data ID 0x009c). Not part of the LDI spec; reverse-engineered from a Flow
// app capture, see esphome/ENERGY.md. 0000001x-eaa2-11e9-81b4-2a2ae2dbcce4.
static const uint8_t LEGACY_SERVICE_UUID128[16] = {
    0xe4, 0xcc, 0xdb, 0xe2, 0x2a, 0x2a, 0xb4, 0x81,
    0xe9, 0x11, 0xa2, 0xea, 0x10, 0x00, 0x00, 0x00,
};
static const uint8_t LEGACY_NOTIFY_CHR_UUID128[16] = {
    0xe4, 0xcc, 0xdb, 0xe2, 0x2a, 0x2a, 0xb4, 0x81,
    0xe9, 0x11, 0xa2, 0xea, 0x11, 0x00, 0x00, 0x00,
};
static const uint8_t LEGACY_WRITE_CHR_UUID128[16] = {
    0xe4, 0xcc, 0xdb, 0xe2, 0x2a, 0x2a, 0xb4, 0x81,
    0xe9, 0x11, 0xa2, 0xea, 0x12, 0x00, 0x00, 0x00,
};
static constexpr uint16_t LEGACY_ID_ENERGY_DELIVERED = 0x009c;
// Distance per assist mode: active mode IDs in slot order (0x184e), slot
// names (0x180c, slot 0 = OFF), and one parameterised read of 0x108c per mode
// that returns {1: {1: distance_m, 2: energy}}. Slot 0 is always OFF with
// the mode ID "0". The distances add up to the odometer. Field 2 is most
// likely the motor energy in Wh (plausible Wh/km per mode, does not change
// when the bike is pushed); unverified.
static constexpr uint16_t LEGACY_ID_ACTIVE_MODES = 0x184e;
static constexpr uint16_t LEGACY_ID_MODE_NAMES = 0x180c;
static constexpr uint16_t LEGACY_ID_MODE_DISTANCE = 0x108c;
// Further battery / drive unit values (enum ExtraValue in the header), all
// plain reads with the value in protobuf field 1 (varint). Names from a USB
// diagnosis report (bosch-bes3-reader); scales checked against the owner's
// values where possible (operating hours, capacity from the cloud, full
// charge cycles, SoH). Marked "unverified" where only the USB tool's
// interpretation exists.
struct ExtraDef {
  uint16_t id;
  float scale;  // raw * scale = published value
  const char *name;
};
static const ExtraDef EXTRA_DEFS[EXTRA_COUNT] = {
    {0x1819, 1.0f, "operating hours (h)"},                     // EXTRA_OPERATING_HOURS
    {0x00b4, 0.1f, "battery capacity (Wh)"},                   // EXTRA_CAPACITY
    {0x00d8, 1.0f, "battery health (%)"},                      // EXTRA_HEALTH
    {0x0096, 0.1f, "full charge cycles"},                      // EXTRA_CHARGE_CYCLES
    {0x00b0, 0.1f, "full charge cycles on bike"},              // EXTRA_CYCLES_ON_BIKE
    {0x00b1, 0.1f, "full charge cycles off bike"},             // EXTRA_CYCLES_OFF_BIKE
    {0x0092, 0.1f, "remaining energy (Wh)"},                   // EXTRA_REMAINING_ENERGY
    {0x0091, 0.1f, "remaining energy for rider (Wh)"},         // EXTRA_REMAINING_ENERGY_RIDER
    {0x008c, 0.001f, "pack voltage (V, mV raw unverified)"},   // EXTRA_PACK_VOLTAGE
    {0x009d, 1.0f, "time in thermal protection (s, unverified)"},  // EXTRA_THERMAL_PROTECTION
    {0x1809, 1.0f, "current assist mode slot"},                // EXTRA_ASSIST_MODE
};
// The bike only runs this protocol on connections where IT is the peripheral
// (like with the Flow app or nRF Connect), never on the LDI accessory link
// where the bike is the central. So the bridge connects to the bike itself,
// phone-style (bridge = central), reads the value and disconnects again.
// NimBLE (and the BLE spec) allow only one connection to the same device, and
// the bike uses the same address for both, so the LDI link is paused for the
// read: drop it, read, then advertise again so the bike reconnects (~5 s).
// The pause is hidden from Home Assistant (connected state and last values
// stay as they are).
// Send the handshake after the bike's control frames, or after this delay.
static constexpr uint32_t LEGACY_HANDSHAKE_FALLBACK_MS = 2000;
// First read this long after the bike connected to the bridge (LDI setup and
// the one-time GATT scan are done by then). Until a read has succeeded on
// this connection, failed reads are retried every g_energy_retry_interval_ms
// (at most g_energy_retry_count times); after that every
// g_energy_read_interval_ms. Set from the YAML in setup() (energy_* options).
static uint32_t g_energy_first_delay_ms = 12000;
static uint32_t g_energy_retry_interval_ms = 10000;
static uint8_t g_energy_retry_count = 5;
static uint32_t g_energy_read_interval_ms = 60 * 1000;
static constexpr int32_t ENERGY_CONNECT_TIMEOUT_MS = 8000;
// Hard limit for one connect/read/disconnect session.
static constexpr uint32_t ENERGY_SESSION_TIMEOUT_MS = 20000;
// Wait this long for the LDI link to go down before giving up the read.
static constexpr uint32_t ENERGY_PAUSE_TIMEOUT_MS = 5000;
// If the bike has not reconnected via LDI this long after a read, report it
// as disconnected after all.
static constexpr uint32_t ENERGY_RESUME_TIMEOUT_MS = 60000;

// AD type for 128-bit Service Solicitation list (BT Core Suppl. Part A §1.10).
static constexpr uint8_t AD_TYPE_SOL_UUIDS128 = 0x15;

// Singleton pointer so static C-callbacks can reach the instance.
static BoschEbikeLdi *g_instance = nullptr;

// ---- Forward decls for static callbacks -------------------------------------
static void ble_host_task(void *param);
static void on_stack_reset(int reason);
static void on_stack_sync();
static int gap_event_handler(struct ble_gap_event *event, void *arg);
static int on_disc_svc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *svc, void *arg);
static int on_disc_chr(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr, void *arg);
static int on_disc_dsc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       uint16_t chr_val_handle,
                       const struct ble_gatt_dsc *dsc, void *arg);
static int on_cccd_write(uint16_t conn_handle, const struct ble_gatt_error *error,
                         struct ble_gatt_attr *attr, void *arg);
static int on_chr_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                       struct ble_gatt_attr *attr, void *arg);
static int on_mtu_exchange(uint16_t conn_handle, const struct ble_gatt_error *error,
                           uint16_t mtu, void *arg);
// One-time diagnostic full-GATT scan (issue #42): enumerate every service and
// characteristic the bike exposes over the LDI accessory link, logged once per
// boot. Read-only; runs after the eb20/eb21 live-data path is already up.
static int on_diag_svc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *svc, void *arg);
static int on_diag_chr(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr, void *arg);
static bool g_diag_scan_done = false;
// Lifetime-energy path on the proprietary 0x0010 service, over the bridge's
// own phone-style connection to the bike (see LEGACY_ID_ENERGY_DELIVERED).
static int energy_gap_event(struct ble_gap_event *event, void *arg);
static int on_energy_mtu(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t mtu, void *arg);
static void start_legacy_discovery(uint16_t conn_handle);
// Last outcome of the lifetime-energy path, kept across sessions and shown in
// dump_config(), so it is visible whenever a log viewer attaches.
static const char *g_energy_status = "waiting for bike connection";
static uint32_t g_energy_rx_notifies = 0;
static int on_legacy_svc(uint16_t conn_handle, const struct ble_gatt_error *error,
                         const struct ble_gatt_svc *svc, void *arg);
static int on_legacy_chr(uint16_t conn_handle, const struct ble_gatt_error *error,
                         const struct ble_gatt_chr *chr, void *arg);
static int on_legacy_dsc(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t chr_val_handle,
                         const struct ble_gatt_dsc *dsc, void *arg);
static int on_legacy_cccd_write(uint16_t conn_handle, const struct ble_gatt_error *error,
                                struct ble_gatt_attr *attr, void *arg);
static void on_legacy_notify(const uint8_t *buf, size_t len);

// ---- Per-connection discovery state -----------------------------------------
struct ConnectionContext {
  uint16_t conn_handle{BLE_HS_CONN_HANDLE_NONE};
  uint16_t live_chr_val_handle{0};
  uint16_t live_chr_end_handle{0};
  uint16_t live_svc_start_handle{0};
  uint16_t live_svc_end_handle{0};
  bool encrypted{false};
};
static ConnectionContext g_conn;

// State of the phone-style energy connection (bridge = central). Written from
// the NimBLE task; loop() starts sessions, sends requests and ends them.
struct EnergyContext {
  uint16_t conn_handle{BLE_HS_CONN_HANDLE_NONE};
  bool connecting{false};
  uint32_t started_ms{0};
  uint16_t svc_start_handle{0};
  uint16_t svc_end_handle{0};
  uint16_t notify_handle{0};
  uint16_t write_handle{0};
  uint16_t cccd_handle{0};
  bool ready{false};          // notifications enabled
  bool ctrl_seen{false};      // bike sent control frames
  uint32_t ready_ms{0};
  bool handshake_sent{false};
  bool got_energy{false};     // 0x009c received
  bool done{false};           // everything wanted received, session ending
  uint8_t txn{0};
  size_t rx_len{0};           // bytes reassembled in g_legacy_rx
};
static EnergyContext g_energy;
// Reassembly buffer for 0x0010 messages.
static uint8_t g_legacy_rx[512];

// Assist modes read in the current session. Reset when a session starts,
// not on disconnect, so loop() can publish them after the link is gone.
static constexpr uint8_t MAX_MODE_SLOTS = 8;
struct ModeSlot {
  char id[24];
  char name[24];
  uint32_t distance_m;
  uint32_t energy;  // 0x108c field 2, probably Wh
};
struct ModesContext {
  ModeSlot slots[MAX_MODE_SLOTS];
  uint8_t count{0};             // slots incl. OFF, known once ids_received
  bool ids_received{false};
  bool names_received{false};
  uint8_t name_count{0};
  uint16_t distance_mask{0};    // bit i = distance for slot i received
};
static ModesContext g_modes;
// Extra values read in the current session (reset at session start).
struct ExtrasContext {
  uint32_t values[EXTRA_COUNT];
  uint16_t received_mask{0};
  uint16_t unavailable_mask{0};  // bike answered with an error code
};
static ExtrasContext g_extras;
// Outcome of the last session, kept past the disconnect for loop().
static bool g_session_ok = false;
// Log the full mode list / extra values at INFO only once per boot.
static bool g_modes_logged = false;
static bool g_extras_logged = false;
// Data IDs the bike refused, logged once per boot each.
static uint16_t g_extras_refusal_logged = 0;
// The bike's identity address, learned from the LDI connection. The bike
// uses the same public address when advertising to phones.
static ble_addr_t g_bike_addr;
static bool g_bike_addr_valid = false;
// Read cycle, driven from loop(): pause LDI -> energy session -> resume LDI.
enum class EnergyPhase { IDLE, PAUSING_LDI, SESSION, RESUMING };
static EnergyPhase g_energy_phase = EnergyPhase::IDLE;
static uint32_t g_energy_phase_ms = 0;
// True while the LDI link is down on purpose: its disconnect then neither
// restarts advertising nor reports "disconnected" to Home Assistant.
static bool g_ldi_paused_for_energy = false;
// When the next read may start (millis()), and progress on this connection.
static uint32_t g_energy_next_ms = 0;
static uint8_t g_energy_failed_reads = 0;
static bool g_energy_read_ok_since_connect = false;

// ---- Helpers ----------------------------------------------------------------
static void log_hex(const char *prefix, const uint8_t *buf, size_t len) {
  // Log up to 64 bytes inline to keep the log readable.
  char hex[3 * 64 + 1];
  size_t to_print = len < 64 ? len : 64;
  for (size_t i = 0; i < to_print; i++) {
    snprintf(&hex[i * 3], 4, "%02x ", buf[i]);
  }
  hex[to_print > 0 ? (to_print * 3 - 1) : 0] = '\0';
  ESP_LOGD(TAG, "%s len=%u: %s%s", prefix, (unsigned) len, hex, len > 64 ? " …" : "");
}

// Build raw advertising payload including Service Solicitation 128-bit (AD 0x15).
// NimBLE's ble_hs_adv_fields struct cannot represent solicitation, so we build
// the byte sequence by hand and pass it to ble_gap_adv_set_data().
static int build_adv_payload(uint8_t *buf, size_t buf_len, size_t *out_len,
                             const std::string &name, bool pairing) {
  size_t pos = 0;
  // 1) Flags. Pairing window: LE General Discoverable + BR/EDR Not Supported
  //    (0x06) so a Flow app can find and add the bridge. Private reconnect
  //    mode: BR/EDR Not Supported only (0x04) -> NOT discoverable, so other
  //    users' Flow apps do not list it.
  if (pos + 3 > buf_len) return -1;
  buf[pos++] = 0x02; buf[pos++] = 0x01; buf[pos++] = (uint8_t) (pairing ? 0x06 : 0x04);

  // 2) Appearance (LE): Cycling generic = 0x0480
  if (pos + 4 > buf_len) return -1;
  buf[pos++] = 0x03; buf[pos++] = 0x19;
  buf[pos++] = (uint8_t) (LDI_APPEARANCE_CYCLING & 0xff);
  buf[pos++] = (uint8_t) ((LDI_APPEARANCE_CYCLING >> 8) & 0xff);

  // 3) Service Solicitation – 128-bit (AD type 0x15), UUID in little-endian.
  //    ONLY in the pairing window: the solicitation is exactly what makes a
  //    Flow app recognise us as a pairable Bosch accessory. In private
  //    reconnect mode we omit it; the bonded bike reconnects by our address.
  if (pairing) {
    if (pos + 2 + 16 > buf_len) return -1;
    buf[pos++] = 1 + 16; buf[pos++] = AD_TYPE_SOL_UUIDS128;
    memcpy(&buf[pos], LDI_SERVICE_UUID128, 16);
    pos += 16;
  }

  // 4) Complete Local Name (truncate if needed; total adv payload max 31 bytes).
  size_t remaining = buf_len - pos;
  size_t name_max = remaining >= 2 ? remaining - 2 : 0;
  size_t name_len = name.size() < name_max ? name.size() : name_max;
  if (name_len > 0) {
    buf[pos++] = (uint8_t) (1 + name_len);
    buf[pos++] = 0x09;  // Complete Local Name
    memcpy(&buf[pos], name.data(), name_len);
    pos += name_len;
  }

  *out_len = pos;
  return 0;
}

// Cache for static use in start_advertising().
extern std::string g_device_name_cache;

// Pairing window. While > 0 and not yet elapsed, advertise discoverable with
// the LDI solicitation (Flow app can add the bridge). Otherwise advertise
// privately so other users' Flow apps never see it. Set by start_pairing()
// and, on first boot without a bond, by on_stack_sync().
static constexpr uint32_t PAIRING_WINDOW_MS = 5 * 60 * 1000;  // 5 minutes
static uint32_t g_pairing_until_ms = 0;

// Master advertising toggle (HA switch). Default on. When off, the bridge only
// advertises inside a pairing window (boot / button); otherwise it stays fully
// silent (no background reconnect). The boot window always overrides this.
static bool g_adv_enabled = true;

// True once the NimBLE host has synced (on_stack_sync ran). Until then NO GAP
// or bond-store call is safe. The 'eBike Advertising' switch restores its
// persisted state during early boot (RESTORE_DEFAULT_ON) and would otherwise
// call ble_gap_*/the bond store before the stack is ready -> boot crash on the
// 2nd boot once the NVS store is populated (Issue #41).
static bool g_ble_synced = false;

static bool pairing_window_open() {
  return g_pairing_until_ms != 0 && (int32_t) (g_pairing_until_ms - millis()) > 0;
}

// Periodic advertising watchdog (forum reports from wulf and Friedhofsblond,
// issue #59 thread): start_advertising() already re-arms on every disconnect,
// failed connect attempt, and pairing-window expiry, but a bridge left
// running for a long time with nothing in that list happening (e.g. a
// Sonoff charge-limiter that just sits there advertising privately for
// days) has no periodic check that it is actually still advertising. If
// any NimBLE/controller edge case silently stops it without going through
// one of those paths, the bridge would stay invisible indefinitely with no
// log to explain why - both reports describe exactly this symptom (a bike
// failing to reconnect until the advertising is manually restarted via the
// "eBike Advertising" switch). Checked every ADV_WATCHDOG_INTERVAL_MS while
// disconnected; a no-op almost always, since ble_gap_adv_active() normally
// reports true already.
static constexpr uint32_t ADV_WATCHDOG_INTERVAL_MS = 30000;
static uint32_t g_last_adv_watchdog_ms = 0;

// Periodic forced re-arm (Friedhofsblond, forum follow-up to issue #59). The
// watchdog above only fires when ble_gap_adv_active() reports FALSE, so it is
// blind to the failure that was actually reported: the switch is on, NimBLE
// still considers itself to be advertising, and yet a waking bike never
// connects - until the user flips the "eBike Advertising" switch off and on.
// That switch does something the watchdog never does: a real
// ble_gap_adv_stop() followed by start_advertising(), which also rebuilds the
// bond whitelist. So do exactly that on a slow timer while disconnected. The
// gap is a few milliseconds and there is no connection to disturb.
// start_advertising() resets the clock, so this only triggers when
// advertising has been running untouched for the full interval.
static constexpr uint32_t ADV_REARM_INTERVAL_MS = 300000;  // 5 min
static uint32_t g_last_adv_rearm_ms = 0;

// Upper bound for reading bonded peers (well above NimBLE's default 3 bonds).
static constexpr int MAX_BOND_PROBE = 8;

// Number of bikes currently bonded in the NVS store.
static int bonded_peer_count() {
  ble_addr_t addrs[MAX_BOND_PROBE];
  int num = 0;
  if (ble_store_util_bonded_peers(addrs, &num, MAX_BOND_PROBE) != 0)
    return 0;
  return num;
}

// Restrict who may scan/connect to the bonded bike(s) only.
static void apply_bond_whitelist() {
  ble_addr_t addrs[MAX_BOND_PROBE];
  int num = 0;
  if (ble_store_util_bonded_peers(addrs, &num, MAX_BOND_PROBE) == 0 && num > 0)
    ble_gap_wl_set(addrs, num);
}

static int start_advertising() {
  const bool pairing = pairing_window_open();

  // Outside a pairing window, advertise only if the master switch is on AND a
  // bike is bonded (private reconnect). Otherwise stay fully silent. A pairing
  // window (boot / button) always advertises, regardless of the switch.
  if (!pairing && (!g_adv_enabled || bonded_peer_count() == 0)) {
    ESP_LOGI(TAG, "Idle (advertising %s, pairing window closed). Press 'Pairing starten' to add a bike.",
             g_adv_enabled ? "on but no bond" : "disabled");
    return 0;
  }

  uint8_t adv_buf[31];
  size_t adv_len = 0;
  if (build_adv_payload(adv_buf, sizeof(adv_buf), &adv_len, g_device_name_cache, pairing) != 0) {
    ESP_LOGE(TAG, "adv payload build failed");
    return -1;
  }

  int rc = ble_gap_adv_set_data(adv_buf, adv_len);
  if (rc != 0) {
    ESP_LOGE(TAG, "ble_gap_adv_set_data failed: %d", rc);
    return rc;
  }

  struct ble_gap_adv_params adv_params = {};
  adv_params.conn_mode = BLE_GAP_CONN_MODE_UND;
  adv_params.itvl_min = 0;  // use default (~1.28 s)
  adv_params.itvl_max = 0;
  if (pairing) {
    adv_params.disc_mode = BLE_GAP_DISC_MODE_GEN;
    adv_params.filter_policy = BLE_HCI_ADV_FILT_NONE;
  } else {
    // Private reconnect: not discoverable, only the bonded bike may connect.
    adv_params.disc_mode = BLE_GAP_DISC_MODE_NON;
    apply_bond_whitelist();
    adv_params.filter_policy = BLE_HCI_ADV_FILT_BOTH;
  }

  rc = ble_gap_adv_start(BLE_OWN_ADDR_PUBLIC, nullptr, BLE_HS_FOREVER,
                         &adv_params, gap_event_handler, nullptr);
  if (rc != 0) {
    ESP_LOGE(TAG, "ble_gap_adv_start failed: %d", rc);
  } else {
    // Any successful (re)start restarts the forced-re-arm clock, so the
    // periodic re-arm in loop() only fires after advertising has genuinely
    // been left alone for the whole interval.
    g_last_adv_rearm_ms = millis();
    ESP_LOGI(TAG, "Advertising started (%s), name='%s'",
             pairing ? "PAIRING: discoverable + solicitation eb20"
                     : "private reconnect: non-discoverable, whitelist, no solicitation",
             g_device_name_cache.c_str());
  }
  return rc;
}

// Definition of the cache declared above.
std::string g_device_name_cache;

// ---- Stack lifecycle --------------------------------------------------------
static void on_stack_reset(int reason) {
  ESP_LOGW(TAG, "BLE stack reset, reason=%d", reason);
}

static void on_stack_sync() {
  int rc = ble_hs_util_ensure_addr(0);
  if (rc != 0) {
    ESP_LOGE(TAG, "ensure_addr failed: %d", rc);
    return;
  }
  ble_svc_gap_device_name_set(g_device_name_cache.c_str());
  ble_svc_gap_device_appearance_set(LDI_APPEARANCE_CYCLING);
  // Open the pairing window for ~5 min after EVERY boot (not only when no bond
  // exists). This lets the user (re-)pair or add a bike right after power-up
  // without needing the HA button. When it elapses, loop() switches the bridge
  // to private (non-discoverable, whitelist) advertising so it is no longer
  // visible to other users' Flow apps. A successful connect closes it early.
  g_pairing_until_ms = millis() + PAIRING_WINDOW_MS;
  ESP_LOGI(TAG, "Boot pairing window open for %u min",
           (unsigned) (PAIRING_WINDOW_MS / 60000));
  g_ble_synced = true;  // host is up now; switch/button BLE calls are safe
  start_advertising();
}

static void ble_host_task(void *param) {
  nimble_port_run();
  nimble_port_freertos_deinit();
}

// ---- GAP event handler ------------------------------------------------------
static int gap_event_handler(struct ble_gap_event *event, void *arg) {
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
      ESP_LOGI(TAG, "GAP CONNECT status=%d conn_handle=%u",
               event->connect.status, event->connect.conn_handle);
      if (event->connect.status == 0) {
        // Remember the bike's address: the phone-style energy connection
        // connects to it directly.
        struct ble_gap_conn_desc desc;
        if (ble_gap_conn_find(event->connect.conn_handle, &desc) == 0) {
          const uint8_t *id = desc.peer_id_addr.val;
          const uint8_t *ota = desc.peer_ota_addr.val;
          ESP_LOGI(TAG, "Bike address: identity %02x:%02x:%02x:%02x:%02x:%02x (type %u), "
                        "over-the-air %02x:%02x:%02x:%02x:%02x:%02x (type %u)",
                   id[5], id[4], id[3], id[2], id[1], id[0], desc.peer_id_addr.type,
                   ota[5], ota[4], ota[3], ota[2], ota[1], ota[0], desc.peer_ota_addr.type);
          g_bike_addr = desc.peer_id_addr;
          g_bike_addr_valid = true;
        }
        g_conn.conn_handle = event->connect.conn_handle;
        g_conn.encrypted = false;
        // A bike connected -> pairing succeeded; close the discoverable window
        // so we drop to private advertising on the next disconnect.
        g_pairing_until_ms = 0;
        if (g_instance) g_instance->on_connect_state_change(true);

        // Workaround for LDI-001: bike doesn't initiate DLE. We do.
        ble_gap_set_data_len(event->connect.conn_handle, 251, 2120);
      } else {
        // Connection failed – resume advertising.
        start_advertising();
      }
      return 0;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
      ESP_LOGW(TAG, "GAP DISCONNECT reason=0x%02x",
               event->disconnect.reason);
      g_conn = ConnectionContext{};
      if (g_ldi_paused_for_energy) {
        // Dropped on purpose for an energy read; loop() resumes it afterwards.
        ESP_LOGI(TAG, "LDI link paused for the energy read");
        return 0;
      }
      if (g_instance) g_instance->on_connect_state_change(false);
      start_advertising();
      return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
      ESP_LOGI(TAG, "Encryption changed status=%d conn_handle=%u",
               event->enc_change.status, event->enc_change.conn_handle);
      if (event->enc_change.status == 0) {
        // IMPORTANT: use the conn_handle from the event itself, NOT
        // g_conn.conn_handle. On bond-resume reconnects NimBLE delivers
        // ENC_CHANGE before BLE_GAP_EVENT_CONNECT to user-space, so our
        // global state may still hold the previous (NONE) handle. The
        // event handle is always valid.
        uint16_t handle = event->enc_change.conn_handle;
        g_conn.conn_handle = handle;
        g_conn.encrypted = true;
        // Workaround for LDI-001/003: initiate MTU ourselves.
        int rc = ble_gattc_exchange_mtu(handle, on_mtu_exchange, nullptr);
        if (rc != 0) {
          ESP_LOGE(TAG, "exchange_mtu start failed: %d (handle=%u)", rc, handle);
        }
      } else {
        ESP_LOGE(TAG, "Pairing failed; consider clearing bonding on both sides.");
      }
      return 0;
    }
    case BLE_GAP_EVENT_MTU: {
      ESP_LOGI(TAG, "MTU updated channel=%u mtu=%u",
               event->mtu.channel_id, event->mtu.value);
      return 0;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
      // The eBike is GATT server – it sends notifications on eb21.
      uint16_t handle = event->notify_rx.attr_handle;
      uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
      uint8_t buf[256];
      uint16_t copy_len = len < sizeof(buf) ? len : sizeof(buf);
      os_mbuf_copydata(event->notify_rx.om, 0, copy_len, buf);
      log_hex("NOTIFY_RX raw", buf, copy_len);
      ESP_LOGI(TAG, "NOTIFY handle=0x%04x len=%u indication=%d",
               handle, len, event->notify_rx.indication);
      if (g_instance) g_instance->on_live_data_notify(buf, copy_len);
      return 0;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
      // Existing bond – delete and let the bike re-pair.
      struct ble_gap_conn_desc desc;
      if (ble_gap_conn_find(event->repeat_pairing.conn_handle, &desc) == 0) {
        ble_store_util_delete_peer(&desc.peer_id_addr);
      }
      return BLE_GAP_REPEAT_PAIRING_RETRY;
    }
    case BLE_GAP_EVENT_PASSKEY_ACTION: {
      // Just-Works LESC – no passkey expected. Confirm if asked.
      struct ble_sm_io pkey = {};
      if (event->passkey.params.action == BLE_SM_IOACT_NUMCMP) {
        pkey.action = BLE_SM_IOACT_NUMCMP;
        pkey.numcmp_accept = 1;
        ble_sm_inject_io(event->passkey.conn_handle, &pkey);
      }
      return 0;
    }
    case BLE_GAP_EVENT_SUBSCRIBE: {
      ESP_LOGD(TAG, "GAP SUBSCRIBE attr=0x%04x reason=%d notify=%d indicate=%d",
               event->subscribe.attr_handle, event->subscribe.reason,
               event->subscribe.cur_notify, event->subscribe.cur_indicate);
      return 0;
    }
    case BLE_GAP_EVENT_DATA_LEN_CHG: {
      ESP_LOGI(TAG, "DLE updated tx_max=%u rx_max=%u",
               event->data_len_chg.max_tx_octets,
               event->data_len_chg.max_rx_octets);
      return 0;
    }
    default:
      ESP_LOGV(TAG, "GAP event type=%d", event->type);
      return 0;
  }
}

// ---- GATT discovery callbacks ----------------------------------------------
static int on_mtu_exchange(uint16_t conn_handle, const struct ble_gatt_error *error,
                           uint16_t mtu, void *arg) {
  if (error != nullptr && error->status != 0) {
    ESP_LOGE(TAG, "MTU exchange failed status=0x%x", error->status);
    return 0;
  }
  ESP_LOGI(TAG, "MTU exchange complete mtu=%u – starting service discovery", mtu);

  ble_uuid128_t svc_uuid;
  svc_uuid.u.type = BLE_UUID_TYPE_128;
  memcpy(svc_uuid.value, LDI_SERVICE_UUID128, 16);
  int rc = ble_gattc_disc_svc_by_uuid(conn_handle, &svc_uuid.u, on_disc_svc, nullptr);
  if (rc != 0) {
    ESP_LOGE(TAG, "disc_svc_by_uuid failed: %d", rc);
  }
  return 0;
}

static int on_disc_svc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *svc, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) {
    if (g_conn.live_svc_start_handle == 0) {
      ESP_LOGE(TAG, "Service eb20 NOT found on peer. Is the eBike v19+?");
      return 0;
    }
    // Service found – discover its characteristics.
    ble_uuid128_t chr_uuid;
    chr_uuid.u.type = BLE_UUID_TYPE_128;
    memcpy(chr_uuid.value, LDI_LIVE_DATA_CHR_UUID128, 16);
    int rc = ble_gattc_disc_chrs_by_uuid(conn_handle,
                                         g_conn.live_svc_start_handle,
                                         g_conn.live_svc_end_handle,
                                         &chr_uuid.u, on_disc_chr, nullptr);
    if (rc != 0) ESP_LOGE(TAG, "disc_chrs_by_uuid failed: %d", rc);
    return 0;
  }
  if (error->status != 0) {
    ESP_LOGE(TAG, "disc_svc error 0x%x", error->status);
    return 0;
  }
  if (svc != nullptr) {
    g_conn.live_svc_start_handle = svc->start_handle;
    g_conn.live_svc_end_handle = svc->end_handle;
    ESP_LOGI(TAG, "Service eb20 found, handles 0x%04x-0x%04x",
             svc->start_handle, svc->end_handle);
  }
  return 0;
}

static int on_disc_chr(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) {
    if (g_conn.live_chr_val_handle == 0) {
      ESP_LOGE(TAG, "Characteristic eb21 NOT found on peer.");
      return 0;
    }
    // Find the CCCD via descriptor discovery.
    int rc = ble_gattc_disc_all_dscs(conn_handle,
                                     g_conn.live_chr_val_handle,
                                     g_conn.live_chr_end_handle,
                                     on_disc_dsc, nullptr);
    if (rc != 0) ESP_LOGE(TAG, "disc_all_dscs failed: %d", rc);
    return 0;
  }
  if (error->status != 0) {
    ESP_LOGE(TAG, "disc_chr error 0x%x", error->status);
    return 0;
  }
  if (chr != nullptr) {
    g_conn.live_chr_val_handle = chr->val_handle;
    g_conn.live_chr_end_handle = g_conn.live_svc_end_handle;
    ESP_LOGI(TAG, "Char eb21 found val_handle=0x%04x props=0x%02x",
             chr->val_handle, chr->properties);
  }
  return 0;
}

static int on_disc_dsc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       uint16_t chr_val_handle,
                       const struct ble_gatt_dsc *dsc, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) return 0;
  if (error->status != 0) {
    ESP_LOGE(TAG, "disc_dsc error 0x%x", error->status);
    return 0;
  }
  // CCCD has UUID 0x2902.
  if (dsc != nullptr && dsc->uuid.u.type == BLE_UUID_TYPE_16 &&
      dsc->uuid.u16.value == 0x2902) {
    ESP_LOGI(TAG, "CCCD at handle 0x%04x – enabling notifications", dsc->handle);
    uint8_t value[2] = {0x01, 0x00};  // notifications
    int rc = ble_gattc_write_flat(conn_handle, dsc->handle, value, sizeof(value),
                                  on_cccd_write, nullptr);
    if (rc != 0) ESP_LOGE(TAG, "CCCD write start failed: %d", rc);
  }
  return 0;
}

static int on_cccd_write(uint16_t conn_handle, const struct ble_gatt_error *error,
                         struct ble_gatt_attr *attr, void *arg) {
  if (error != nullptr && error->status != 0) {
    ESP_LOGE(TAG, "CCCD write failed status=0x%x", error->status);
    return 0;
  }
  ESP_LOGI(TAG, "CCCD written – issuing initial read for full snapshot");

  // Per Spec §2.2.3.2 a Read returns the latest values of ALL available
  // LiveData fields. Notifications only carry changed fields, so without
  // this read we'd never see steady-state values like battery_soc or speed=0.
  if (g_conn.live_chr_val_handle != 0) {
    int rc = ble_gattc_read(conn_handle, g_conn.live_chr_val_handle,
                            on_chr_read, nullptr);
    if (rc != 0) {
      ESP_LOGE(TAG, "ble_gattc_read failed: %d", rc);
    }
  }
  return 0;
}

static int on_chr_read(uint16_t conn_handle, const struct ble_gatt_error *error,
                       struct ble_gatt_attr *attr, void *arg) {
  if (error != nullptr && error->status != 0) {
    ESP_LOGE(TAG, "Initial read failed status=0x%x", error->status);
    return 0;
  }
  if (attr == nullptr || attr->om == nullptr) {
    ESP_LOGW(TAG, "Initial read returned no payload");
    return 0;
  }
  uint16_t len = OS_MBUF_PKTLEN(attr->om);
  uint8_t buf[256];
  uint16_t copy_len = len < sizeof(buf) ? len : sizeof(buf);
  os_mbuf_copydata(attr->om, 0, copy_len, buf);
  log_hex("INITIAL_READ raw", buf, copy_len);
  ESP_LOGI(TAG, "Initial read got %u bytes – parsing as full snapshot", len);
  if (g_instance) g_instance->on_live_data_notify(buf, copy_len);

  // One-time diagnostic: enumerate ALL GATT services + characteristics so any
  // undocumented surface beyond eb20/eb21 shows up in the log (issue #42). Runs
  // once per boot, here (after the live-data path is up), so it never competes
  // with the connect/discovery/read procedures above. Read-only.
  if (!g_diag_scan_done) {
    ESP_LOGI(TAG, "Running one-time full GATT scan (diagnostic, issue #42)");
    int rc = ble_gattc_disc_all_svcs(conn_handle, on_diag_svc, nullptr);
    if (rc == 0) {
      g_diag_scan_done = true;
    } else {
      ESP_LOGW(TAG, "diag disc_all_svcs start failed: %d (will retry on reconnect)", rc);
    }
  }
  return 0;
}

static int on_diag_svc(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_svc *svc, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) {
    // All services listed; now enumerate every characteristic on the device.
    int rc = ble_gattc_disc_all_chrs(conn_handle, 0x0001, 0xffff, on_diag_chr, nullptr);
    if (rc != 0) ESP_LOGW(TAG, "diag disc_all_chrs start failed: %d", rc);
    return 0;
  }
  if (error->status != 0) {
    ESP_LOGW(TAG, "diag disc_all_svcs error 0x%x", error->status);
    return 0;
  }
  if (svc != nullptr) {
    char buf[BLE_UUID_STR_LEN];
    ble_uuid_to_str(&svc->uuid.u, buf);
    ESP_LOGI(TAG, "GATT scan: service %s handles 0x%04x-0x%04x",
             buf, svc->start_handle, svc->end_handle);
  }
  return 0;
}

static int on_diag_chr(uint16_t conn_handle, const struct ble_gatt_error *error,
                       const struct ble_gatt_chr *chr, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) {
    ESP_LOGI(TAG, "GATT scan complete");
    return 0;
  }
  if (error->status != 0) {
    ESP_LOGW(TAG, "diag disc_all_chrs error 0x%x", error->status);
    return 0;
  }
  if (chr != nullptr) {
    char buf[BLE_UUID_STR_LEN];
    ble_uuid_to_str(&chr->uuid.u, buf);
    ESP_LOGI(TAG, "GATT scan: characteristic %s def=0x%04x val=0x%04x props=0x%02x",
             buf, chr->def_handle, chr->val_handle, chr->properties);
  }
  return 0;
}

// ---- Lifetime energy (proprietary 0x0010 service) ---------------------------
// Discovery: service 0x0010 -> chars 0x0011 (notify) / 0x0012 (write) -> CCCD
// of 0x0011. The handshake and data requests are sent from loop(), see
// BoschEbikeLdi::loop(). Protocol details: esphome/ENERGY.md.
static bool uuid128_eq(const ble_uuid_any_t &uuid, const uint8_t *value) {
  return uuid.u.type == BLE_UUID_TYPE_128 && memcmp(uuid.u128.value, value, 16) == 0;
}

static void start_legacy_discovery(uint16_t conn_handle) {
  g_energy_status = "discovering service 0x0010";
  ble_uuid128_t svc_uuid;
  svc_uuid.u.type = BLE_UUID_TYPE_128;
  memcpy(svc_uuid.value, LEGACY_SERVICE_UUID128, 16);
  int rc = ble_gattc_disc_svc_by_uuid(conn_handle, &svc_uuid.u, on_legacy_svc, nullptr);
  if (rc != 0) ESP_LOGW(TAG, "Energy: disc_svc_by_uuid(0x0010) failed: %d", rc);
}

static int on_legacy_svc(uint16_t conn_handle, const struct ble_gatt_error *error,
                         const struct ble_gatt_svc *svc, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) {
    if (g_energy.svc_start_handle == 0) {
      g_energy_status = "service 0x0010 not found";
      ESP_LOGW(TAG, "Energy: service 0x0010 not found on the bike");
      return 0;
    }
    int rc = ble_gattc_disc_all_chrs(conn_handle, g_energy.svc_start_handle,
                                     g_energy.svc_end_handle, on_legacy_chr, nullptr);
    if (rc != 0) ESP_LOGW(TAG, "Energy: disc_all_chrs failed: %d", rc);
    return 0;
  }
  if (error->status != 0) {
    g_energy_status = "service discovery failed";
    ESP_LOGW(TAG, "Energy: disc_svc error 0x%x", error->status);
    return 0;
  }
  if (svc != nullptr) {
    g_energy.svc_start_handle = svc->start_handle;
    g_energy.svc_end_handle = svc->end_handle;
    ESP_LOGI(TAG, "Energy: service 0x0010 found, handles 0x%04x-0x%04x",
             svc->start_handle, svc->end_handle);
  }
  return 0;
}

static int on_legacy_chr(uint16_t conn_handle, const struct ble_gatt_error *error,
                         const struct ble_gatt_chr *chr, void *arg) {
  if (error == nullptr) return 0;
  if (error->status == BLE_HS_EDONE) {
    if (g_energy.notify_handle == 0 || g_energy.write_handle == 0) {
      g_energy_status = "characteristics 0x0011/0x0012 not found";
      ESP_LOGW(TAG, "Energy: characteristics 0x0011/0x0012 not found (notify=0x%04x write=0x%04x)",
               g_energy.notify_handle, g_energy.write_handle);
      return 0;
    }
    int rc = ble_gattc_disc_all_dscs(conn_handle, g_energy.notify_handle,
                                     g_energy.svc_end_handle, on_legacy_dsc, nullptr);
    if (rc != 0) ESP_LOGW(TAG, "Energy: disc_all_dscs failed: %d", rc);
    return 0;
  }
  if (error->status != 0) {
    ESP_LOGW(TAG, "Energy: disc_chr error 0x%x", error->status);
    return 0;
  }
  if (chr == nullptr) return 0;
  if (uuid128_eq(chr->uuid, LEGACY_NOTIFY_CHR_UUID128)) {
    g_energy.notify_handle = chr->val_handle;
    ESP_LOGI(TAG, "Energy: notify char 0x0011 val_handle=0x%04x props=0x%02x",
             chr->val_handle, chr->properties);
  } else if (uuid128_eq(chr->uuid, LEGACY_WRITE_CHR_UUID128)) {
    g_energy.write_handle = chr->val_handle;
    ESP_LOGI(TAG, "Energy: write char 0x0012 val_handle=0x%04x props=0x%02x",
             chr->val_handle, chr->properties);
  }
  return 0;
}

static int on_legacy_dsc(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t chr_val_handle,
                         const struct ble_gatt_dsc *dsc, void *arg) {
  if (error == nullptr || error->status == BLE_HS_EDONE) return 0;
  if (error->status != 0) {
    ESP_LOGW(TAG, "Energy: disc_dsc error 0x%x", error->status);
    return 0;
  }
  // The first CCCD after the 0x0011 value handle belongs to 0x0011. Like the
  // Flow app, write 0x0000 first and then 0x0001: in the capture the bike
  // sent its control frames right after that off->on transition.
  if (dsc != nullptr && g_energy.cccd_handle == 0 &&
      dsc->uuid.u.type == BLE_UUID_TYPE_16 && dsc->uuid.u16.value == 0x2902) {
    g_energy.cccd_handle = dsc->handle;
    uint8_t value[2] = {0x00, 0x00};
    int rc = ble_gattc_write_flat(conn_handle, dsc->handle, value, sizeof(value),
                                  on_legacy_cccd_write, nullptr);
    if (rc != 0) ESP_LOGW(TAG, "Energy: CCCD write start failed: %d", rc);
  }
  return 0;
}

static int on_legacy_cccd_write(uint16_t conn_handle, const struct ble_gatt_error *error,
                                struct ble_gatt_attr *attr, void *arg) {
  if (error != nullptr && error->status != 0) {
    g_energy_status = "enabling notifications on 0x0011 failed";
    ESP_LOGW(TAG, "Energy: CCCD write failed status=0x%x (bonding/encryption required?)",
             error->status);
    return 0;
  }
  if (arg == nullptr) {
    // First step done (notifications off); now switch them on.
    uint8_t value[2] = {0x01, 0x00};
    int rc = ble_gattc_write_flat(conn_handle, g_energy.cccd_handle, value, sizeof(value),
                                  on_legacy_cccd_write, (void *) 1);
    if (rc != 0) ESP_LOGW(TAG, "Energy: CCCD enable write start failed: %d", rc);
    return 0;
  }
  ESP_LOGI(TAG, "Energy: notifications enabled on 0x0011");
  g_energy_status = "notifications enabled, waiting for control frames";
  g_energy.ready_ms = millis();
  g_energy.ready = true;
  return 0;
}

// ---- Minimal protobuf reader -------------------------------------------------
struct PbField {
  uint32_t field;
  uint8_t wire_type;
  uint64_t value;           // wire type 0
  const uint8_t *data;      // wire type 2
  size_t len;               // wire type 2
};

static bool pb_varint(const uint8_t *&p, const uint8_t *end, uint64_t &out) {
  uint64_t v = 0;
  for (int shift = 0; p < end && shift < 64; shift += 7) {
    uint8_t b = *p++;
    v |= uint64_t(b & 0x7f) << shift;
    if (!(b & 0x80)) {
      out = v;
      return true;
    }
  }
  return false;
}

// Reads the next field; false at the end or on malformed input.
static bool pb_next(const uint8_t *&p, const uint8_t *end, PbField &f) {
  if (p >= end) return false;
  uint64_t key;
  if (!pb_varint(p, end, key)) return false;
  f.field = uint32_t(key >> 3);
  f.wire_type = uint8_t(key & 7);
  f.data = nullptr;
  f.len = 0;
  switch (f.wire_type) {
    case 0:
      return pb_varint(p, end, f.value);
    case 1:
      if (end - p < 8) return false;
      p += 8;
      return true;
    case 2: {
      uint64_t n;
      if (!pb_varint(p, end, n) || n > uint64_t(end - p)) return false;
      f.data = p;
      f.len = size_t(n);
      p += n;
      return true;
    }
    case 5:
      if (end - p < 4) return false;
      p += 4;
      return true;
    default:
      return false;
  }
}

static void copy_pb_string(char *dst, size_t dst_size, const PbField &f) {
  size_t n = f.len < dst_size - 1 ? f.len : dst_size - 1;
  memcpy(dst, f.data, n);
  dst[n] = '\0';
}

static void legacy_write(const uint8_t *data, size_t len, const char *what);

// One 0x108c read per slot; the slot index is the transaction counter, so the
// response status 0x5N tells which slot it belongs to.
static void legacy_send_mode_distance_reads() {
  for (uint8_t i = 0; i < g_modes.count; i++) {
    const char *id = g_modes.slots[i].id;
    size_t id_len = strlen(id);
    uint8_t req[2 + 7 + sizeof(g_modes.slots[i].id)];
    size_t n = 0;
    req[n++] = 0x30;
    req[n++] = uint8_t(7 + id_len);
    req[n++] = 0x40;
    req[n++] = 0x80;
    req[n++] = 0x90;  // 0x108c with bit 15 set
    req[n++] = 0x8c;
    req[n++] = uint8_t(0x40 | i);
    req[n++] = 0x0a;  // protobuf field 1, length-delimited: the mode ID
    req[n++] = uint8_t(id_len);
    memcpy(&req[n], id, id_len);
    n += id_len;
    legacy_write(req, n, "Energy TX mode distance read");
  }
}

// 0x184e: repeated {1: {1: mode ID}} in slot order (without OFF).
static void handle_active_modes(const uint8_t *p, const uint8_t *end) {
  if (g_modes.ids_received) return;
  g_modes.count = 1;
  strcpy(g_modes.slots[0].id, "0");
  PbField f;
  while (pb_next(p, end, f)) {
    if (f.field != 1 || f.wire_type != 2 || g_modes.count >= MAX_MODE_SLOTS) continue;
    const uint8_t *q = f.data, *qe = f.data + f.len;
    PbField g;
    if (pb_next(q, qe, g) && g.field == 1 && g.wire_type == 2)
      copy_pb_string(g_modes.slots[g_modes.count++].id, sizeof(g_modes.slots[0].id), g);
  }
  g_modes.ids_received = true;
  ESP_LOGD(TAG, "Energy: %u assist mode slots (incl. OFF)", g_modes.count);
  legacy_send_mode_distance_reads();
}

// 0x180c: repeated string, slot 0 = OFF.
static void handle_mode_names(const uint8_t *p, const uint8_t *end) {
  uint8_t i = 0;
  PbField f;
  while (pb_next(p, end, f) && i < MAX_MODE_SLOTS) {
    if (f.field == 1 && f.wire_type == 2)
      copy_pb_string(g_modes.slots[i++].name, sizeof(g_modes.slots[0].name), f);
  }
  g_modes.name_count = i;
  g_modes.names_received = true;
}

// 0x108c response: {1: {1: distance_m, 2: energy}}.
static void handle_mode_distance(uint8_t slot, const uint8_t *p, const uint8_t *end) {
  if (slot >= g_modes.count) return;
  PbField f;
  while (pb_next(p, end, f)) {
    if (f.field != 1 || f.wire_type != 2) continue;
    const uint8_t *q = f.data, *qe = f.data + f.len;
    PbField g;
    while (pb_next(q, qe, g)) {
      if (g.field == 1 && g.wire_type == 0) {
        g_modes.slots[slot].distance_m = uint32_t(g.value);
        g_modes.distance_mask |= uint16_t(1u << slot);
      } else if (g.field == 2 && g.wire_type == 0) {
        g_modes.slots[slot].energy = uint32_t(g.value);
      }
    }
  }
}

static bool modes_complete() {
  return g_modes.ids_received && g_modes.names_received &&
         g_modes.distance_mask == uint16_t((1u << g_modes.count) - 1);
}

// Protobuf payload of 0x009c: field 1 (tag 0x08), unsigned varint, Wh.
static bool decode_field1_varint(const uint8_t *p, size_t len, uint32_t &out) {
  if (len < 2 || p[0] != 0x08) return false;
  uint32_t v = 0;
  for (size_t i = 1, shift = 0; i < len && shift < 35; i++, shift += 7) {
    v |= uint32_t(p[i] & 0x7f) << shift;
    if (!(p[i] & 0x80)) {
      out = v;
      return true;
    }
  }
  return false;
}

// One reassembled message from the bike. Push: [0x80|id_hi][id_lo][pb...].
// Response: [id_hi][id_lo][3-byte header][pb...].
static void process_legacy_message(const uint8_t *d, size_t len) {
  if (len < 2) return;
  uint16_t id;
  const uint8_t *payload;
  size_t payload_len;
  if (d[0] & 0x80) {
    id = ((d[0] & 0x7f) << 8) | d[1];
    payload = d + 2;
    payload_len = len - 2;
  } else {
    if (len < 5) return;
    id = (d[0] << 8) | d[1];
    payload = d + 5;
    payload_len = len - 5;
  }
  const uint8_t *end = payload + payload_len;
  // Error reply: bit 7 of the requester byte is cleared and the payload is an
  // error code (e.g. 2 = NO_ROUTE_FOUND for a component that does not exist).
  // Mark the value as unavailable so the session does not wait for it.
  if (!(d[0] & 0x80) && !(d[2] & 0x80)) {
    uint8_t code = payload_len > 0 ? payload[0] : 0;
    for (uint8_t i = 0; i < EXTRA_COUNT; i++) {
      if (id != EXTRA_DEFS[i].id) continue;
      g_extras.unavailable_mask |= uint16_t(1u << i);
      if (!(g_extras_refusal_logged & (1u << i))) {
        g_extras_refusal_logged |= uint16_t(1u << i);
        ESP_LOGW(TAG, "Energy: bike refused 0x%04x (%s), error code %u - sensor stays unavailable",
                 id, EXTRA_DEFS[i].name, code);
      }
      return;
    }
    if (id == LEGACY_ID_ACTIVE_MODES) {
      g_modes.ids_received = true;  // count stays 0 -> no distance reads
    } else if (id == LEGACY_ID_MODE_NAMES) {
      g_modes.names_received = true;
    } else if (id == LEGACY_ID_MODE_DISTANCE) {
      g_modes.distance_mask |= uint16_t(1u << (d[4] & 0x0f));
    } else if (id == LEGACY_ID_ENERGY_DELIVERED) {
      g_energy.got_energy = true;  // nothing more will come
    }
    ESP_LOGW(TAG, "Energy: bike refused 0x%04x, error code %u", id, code);
    return;
  }
  if (id == LEGACY_ID_ACTIVE_MODES && payload_len > 0) {
    handle_active_modes(payload, end);
    return;
  }
  if (id == LEGACY_ID_MODE_NAMES && payload_len > 0) {
    handle_mode_names(payload, end);
    return;
  }
  if (id == LEGACY_ID_MODE_DISTANCE && !(d[0] & 0x80)) {
    // Response status 0x5N: N = slot index used as transaction counter.
    handle_mode_distance(d[4] & 0x0f, payload, end);
    return;
  }
  for (uint8_t i = 0; i < EXTRA_COUNT; i++) {
    if (id != EXTRA_DEFS[i].id || (d[0] & 0x80)) continue;
    // Read response, status 0x1N. Protobuf omits fields that are 0, so an
    // empty payload means the value is 0.
    if ((d[4] & 0xf0) != 0x10) return;
    uint32_t v = 0;
    if (payload_len > 0 && !decode_field1_varint(payload, payload_len, v)) return;
    g_extras.values[i] = v;
    g_extras.received_mask |= uint16_t(1u << i);
    ESP_LOGD(TAG, "Energy: 0x%04x = %u", id, (unsigned) v);
    return;
  }
  if (id != LEGACY_ID_ENERGY_DELIVERED) {
    ESP_LOGV(TAG, "Energy: ignoring data ID 0x%04x", id);
    return;
  }
  uint32_t wh;
  if (!decode_field1_varint(payload, payload_len, wh)) {
    ESP_LOGD(TAG, "Energy: 0x009c message without value (len=%u, likely an ack)",
             (unsigned) payload_len);
    return;
  }
  ESP_LOGI(TAG, "Energy: lifetime energy delivered = %u Wh", (unsigned) wh);
  g_energy.got_energy = true;
  if (g_instance) g_instance->on_energy_delivered_wh(wh);
}

// An ATT value holds [type][len][data] frames: 0x10 control, 0x20 fragment
// (more follows), 0x30 data / last fragment.
static void on_legacy_notify(const uint8_t *buf, size_t len) {
  g_energy_rx_notifies++;
  size_t i = 0;
  while (i + 2 <= len) {
    uint8_t type = buf[i];
    uint8_t flen = buf[i + 1];
    const uint8_t *d = &buf[i + 2];
    if (i + 2 + flen > len) {
      ESP_LOGW(TAG, "Energy: truncated frame, dropping");
      g_energy.rx_len = 0;
      return;
    }
    if (type == 0x10) {
      g_energy.ctrl_seen = true;
    } else if (type == 0x20 || type == 0x30) {
      if (g_energy.rx_len + flen > sizeof(g_legacy_rx)) {
        ESP_LOGW(TAG, "Energy: message too long, dropping");
        g_energy.rx_len = 0;
      } else {
        memcpy(&g_legacy_rx[g_energy.rx_len], d, flen);
        g_energy.rx_len += flen;
        if (type == 0x30) {
          process_legacy_message(g_legacy_rx, g_energy.rx_len);
          g_energy.rx_len = 0;
        }
      }
    } else {
      ESP_LOGV(TAG, "Energy: unknown frame type 0x%02x", type);
    }
    i += 2 + flen;
  }
}

// 0x0012 only supports write-without-response (properties 0x04 in the
// capture), so the bike gives no feedback on these writes.
static void legacy_write(const uint8_t *data, size_t len, const char *what) {
  log_hex(what, data, len);
  int rc = ble_gattc_write_no_rsp_flat(g_energy.conn_handle, g_energy.write_handle, data, len);
  if (rc != 0) ESP_LOGW(TAG, "Energy: %s write failed: %d", what, rc);
}

// Plain read of a data ID (request op 0x0N, response status 0x1N).
static void legacy_send_read(uint16_t id, const char *what) {
  const uint8_t req[] = {0x30, 0x05, 0x40, 0x80, uint8_t(0x80 | (id >> 8)), uint8_t(id & 0xff),
                         uint8_t(g_energy.txn++ & 0x0f)};
  legacy_write(req, sizeof(req), what);
}

// Replays what the Flow app sent: the bike's protocol/MTU control frames
// echoed back and channels 1-7 opened, then the data reads. After the
// handshake the bike also sends requests of its own (IDs 0x2002, 0x2010,
// 0x2030, 0x2100); nRF Connect ignored them and the read was still answered,
// so the bridge ignores them too.
static void legacy_send_handshake(bool want_energy, bool want_modes, bool want_names,
                                  uint16_t extra_mask) {
  const uint8_t handshake[] = {
      0x10, 0x02, 0x01, 0x03,
      0x10, 0x03, 0x04, 0x00, 0xf4,
      0x10, 0x02, 0x03, 0x01, 0x10, 0x02, 0x03, 0x02, 0x10, 0x02, 0x03, 0x03,
      0x10, 0x02, 0x03, 0x04, 0x10, 0x02, 0x03, 0x05, 0x10, 0x02, 0x03, 0x06,
      0x10, 0x02, 0x03, 0x07,
  };
  ESP_LOGI(TAG, "Energy: sending handshake (%s)",
           g_energy.ctrl_seen ? "after control frames" : "no control frames, fallback");
  legacy_write(handshake, sizeof(handshake), "Energy TX handshake");
  if (want_energy) legacy_send_read(LEGACY_ID_ENERGY_DELIVERED, "Energy TX read 0x009c");
  if (want_modes) {
    // The 0x108c reads follow once 0x184e has listed the modes.
    legacy_send_read(LEGACY_ID_ACTIVE_MODES, "Energy TX read 0x184e");
    legacy_send_read(LEGACY_ID_MODE_NAMES, "Energy TX read 0x180c");
  } else if (want_names) {
    // Only the names, to turn the current assist mode slot into a name.
    legacy_send_read(LEGACY_ID_MODE_NAMES, "Energy TX read 0x180c");
  }
  for (uint8_t i = 0; i < EXTRA_COUNT; i++) {
    if (extra_mask & (1u << i)) legacy_send_read(EXTRA_DEFS[i].id, "Energy TX read extra");
  }
  g_energy_status = "handshake and reads sent, no answer yet";
}

// ---- Phone-style energy connection (bridge = central) ----------------------
// Uses only the existing bond from the LDI pairing: with LE Secure Connections
// the same key is valid in both connection directions. The bridge never pairs
// anew on this connection, so the bike's bond for the LDI link cannot be
// replaced by accident.
static bool bike_bond_present() {
  struct ble_store_key_sec key = {};
  key.peer_addr = g_bike_addr;
  struct ble_store_value_sec value;
  return ble_store_read_peer_sec(&key, &value) == 0 && value.ltk_present;
}

static void energy_terminate(const char *why) {
  ESP_LOGI(TAG, "Energy: closing connection to bike (%s)", why);
  int rc = ble_gap_terminate(g_energy.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
  if (rc != 0) ESP_LOGW(TAG, "Energy: terminate failed: %d", rc);
}

static bool energy_start_session() {
  g_energy = EnergyContext{};
  g_modes = ModesContext{};
  g_extras = ExtrasContext{};
  g_session_ok = false;
  g_energy.started_ms = millis();
  // Set before connecting: the CONNECT event (NimBLE task) may clear it at once.
  g_energy.connecting = true;
  const uint8_t *a = g_bike_addr.val;
  ESP_LOGI(TAG, "Energy: connecting to bike %02x:%02x:%02x:%02x:%02x:%02x (phone-style connection)",
           a[5], a[4], a[3], a[2], a[1], a[0]);
  g_energy_status = "connecting to bike";
  int rc = ble_gap_connect(BLE_OWN_ADDR_PUBLIC, &g_bike_addr, ENERGY_CONNECT_TIMEOUT_MS,
                           nullptr, energy_gap_event, nullptr);
  if (rc != 0) {
    g_energy.connecting = false;
    g_energy_status = "could not start connection to bike";
    ESP_LOGW(TAG, "Energy: ble_gap_connect failed: %d", rc);
    return false;
  }
  return true;
}

// Ends a read cycle: let the bike reconnect via LDI and plan the next read.
static void energy_finish_cycle(bool ok) {
  uint32_t now = millis();
  if (ok) {
    g_energy_read_ok_since_connect = true;
    g_energy_failed_reads = 0;
  } else if (g_energy_failed_reads < 255) {
    g_energy_failed_reads++;
  }
  bool fast_retry = !ok && !g_energy_read_ok_since_connect &&
                    g_energy_failed_reads <= g_energy_retry_count;
  g_energy_next_ms = now + (fast_retry ? g_energy_retry_interval_ms : g_energy_read_interval_ms);
  ESP_LOGI(TAG, "Energy: read %s, next attempt in %u s - resuming LDI advertising",
           ok ? "succeeded" : "failed", (unsigned) ((g_energy_next_ms - now) / 1000));
  g_ldi_paused_for_energy = false;
  g_energy_phase = EnergyPhase::RESUMING;
  g_energy_phase_ms = now;
  if (g_conn.conn_handle == BLE_HS_CONN_HANDLE_NONE) start_advertising();
}

static int on_energy_mtu(uint16_t conn_handle, const struct ble_gatt_error *error,
                         uint16_t mtu, void *arg) {
  if (error != nullptr && error->status != 0)
    ESP_LOGW(TAG, "Energy: MTU exchange failed status=0x%x, continuing", error->status);
  else
    ESP_LOGI(TAG, "Energy: MTU %u", mtu);
  start_legacy_discovery(conn_handle);
  return 0;
}

static int energy_gap_event(struct ble_gap_event *event, void *arg) {
  switch (event->type) {
    case BLE_GAP_EVENT_CONNECT: {
      g_energy.connecting = false;
      if (event->connect.status != 0) {
        g_energy_status = "bike did not accept the connection";
        ESP_LOGW(TAG, "Energy: connection to bike failed, status=%d", event->connect.status);
        return 0;
      }
      g_energy.conn_handle = event->connect.conn_handle;
      ESP_LOGI(TAG, "Energy: connected to bike (conn_handle=%u), encrypting with existing bond",
               event->connect.conn_handle);
      g_energy_status = "connected, encrypting";
      int rc = ble_gap_security_initiate(event->connect.conn_handle);
      if (rc != 0) {
        ESP_LOGW(TAG, "Energy: security_initiate failed: %d", rc);
        g_energy_status = "could not start encryption";
        energy_terminate("encryption not started");
      }
      return 0;
    }
    case BLE_GAP_EVENT_ENC_CHANGE: {
      if (event->enc_change.status != 0) {
        // 0x206 = bike has no key for us in this direction ("PIN or key missing").
        ESP_LOGW(TAG, "Energy: encryption failed, status=0x%x", event->enc_change.status);
        g_energy_status = "bike rejected encryption with the existing bond";
        energy_terminate("encryption failed");
        return 0;
      }
      ESP_LOGI(TAG, "Energy: link encrypted");
      g_energy_status = "encrypted, discovering";
      int rc = ble_gattc_exchange_mtu(event->enc_change.conn_handle, on_energy_mtu, nullptr);
      if (rc != 0) start_legacy_discovery(event->enc_change.conn_handle);
      return 0;
    }
    case BLE_GAP_EVENT_NOTIFY_RX: {
      uint16_t len = OS_MBUF_PKTLEN(event->notify_rx.om);
      uint8_t buf[256];
      uint16_t copy_len = len < sizeof(buf) ? len : sizeof(buf);
      os_mbuf_copydata(event->notify_rx.om, 0, copy_len, buf);
      if (event->notify_rx.attr_handle == g_energy.notify_handle) {
        log_hex("Energy RX", buf, copy_len);
        on_legacy_notify(buf, copy_len);
      }
      return 0;
    }
    case BLE_GAP_EVENT_DISCONNECT: {
      ESP_LOGI(TAG, "Energy: connection to bike closed, reason=0x%x", event->disconnect.reason);
      g_energy = EnergyContext{};
      return 0;
    }
    case BLE_GAP_EVENT_REPEAT_PAIRING: {
      // Never re-pair here: that would replace the bond the LDI link uses.
      ESP_LOGW(TAG, "Energy: bike asked to pair again - refusing to keep the LDI bond intact");
      g_energy_status = "bike wanted a new pairing (refused)";
      return BLE_GAP_REPEAT_PAIRING_IGNORE;
    }
    default:
      ESP_LOGV(TAG, "Energy: GAP event type=%d", event->type);
      return 0;
  }
}

// ---- ESPHome Component lifecycle -------------------------------------------
void BoschEbikeLdi::setup() {
  g_instance = this;
  g_device_name_cache = this->device_name_;
  g_energy_first_delay_ms = this->energy_first_delay_ms_;
  g_energy_retry_interval_ms = this->energy_retry_interval_ms_;
  g_energy_retry_count = this->energy_retry_count_;
  g_energy_read_interval_ms = this->energy_read_interval_ms_;

  ESP_LOGI(TAG, "Initializing Bosch eBike LDI bridge (v0.1)");

  // NVS is already initialized by ESPHome before our setup() runs.
  esp_err_t ret = nimble_port_init();
  if (ret != ESP_OK) {
    ESP_LOGE(TAG, "nimble_port_init failed: %d", ret);
    this->mark_failed();
    return;
  }

  ble_hs_cfg.reset_cb = on_stack_reset;
  ble_hs_cfg.sync_cb = on_stack_sync;
  ble_hs_cfg.sm_io_cap = BLE_HS_IO_NO_INPUT_OUTPUT;
  ble_hs_cfg.sm_bonding = 1;
  ble_hs_cfg.sm_sc = 1;
  ble_hs_cfg.sm_mitm = 0;
  ble_hs_cfg.sm_our_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_hs_cfg.sm_their_key_dist = BLE_SM_PAIR_KEY_DIST_ENC | BLE_SM_PAIR_KEY_DIST_ID;
  ble_hs_cfg.store_status_cb = ble_store_util_status_rr;

  ble_svc_gap_init();
  ble_svc_gatt_init();
  ble_store_config_init();  // NVS-backed bond store

  nimble_port_freertos_init(ble_host_task);
}

void BoschEbikeLdi::loop() {
  if (this->connection_dirty_) {
    this->connection_dirty_ = false;
    bool s = this->pending_connected_state_;
    if (s != this->last_published_connected_) {
      this->last_published_connected_ = s;
      if (this->connected_sensor_ != nullptr) {
        this->connected_sensor_->publish_state(s);
      }
      ESP_LOGI(TAG, "Connection state -> %s", s ? "connected" : "disconnected");
      // Bike just switched on: read the lifetime energy shortly after.
      if (s) {
        g_energy_next_ms = millis() + g_energy_first_delay_ms;
        g_energy_failed_reads = 0;
        g_energy_read_ok_since_connect = false;
      }
    }
  }
  if (this->data_dirty_) {
    this->data_dirty_ = false;
    this->publish_decoded_();
  }
  // Diagnostic: seconds since the last live data from the bike, every 10 s.
  // Shows stalls that "Connected" does not (NAN until the first data).
  if (this->live_data_age_sensor_ != nullptr && millis() - this->last_age_publish_ms_ >= 10000) {
    this->last_age_publish_ms_ = millis();
    uint32_t last = this->last_live_data_ms_;
    this->live_data_age_sensor_->publish_state(last == 0 ? NAN : (millis() - last) / 1000.0f);
  }
  if (this->energy_dirty_) {
    this->energy_dirty_ = false;
    if (this->energy_delivered_sensor_ != nullptr)
      this->energy_delivered_sensor_->publish_state(this->energy_delivered_wh_ / 1000.0f);
  }

  // Lifetime energy: pause LDI -> phone-style read -> resume LDI. See
  // LEGACY_ID_ENERGY_DELIVERED for why the LDI link has to pause.
  if (this->wants_phone_style_reads_() && g_ble_synced) {
    this->energy_loop_();
  }

  // Pairing window auto-expiry: once it lapses and we are not connected, drop
  // back to private (non-discoverable, whitelist) advertising so the bridge
  // stops being visible to other users' Flow apps.
  if (g_pairing_until_ms != 0 && (int32_t) (g_pairing_until_ms - millis()) <= 0) {
    g_pairing_until_ms = 0;
    if (!this->last_published_connected_) {
      ESP_LOGI(TAG, "Pairing window expired -> private reconnect advertising");
      ble_gap_adv_stop();
      start_advertising();
    }
  }

  // Advertising watchdog - see its declaration above for the full rationale.
  if (g_ble_synced && !this->last_published_connected_) {
    uint32_t now = millis();
    if (now - g_last_adv_watchdog_ms >= ADV_WATCHDOG_INTERVAL_MS) {
      g_last_adv_watchdog_ms = now;
      const bool pairing = pairing_window_open();
      bool should_advertise = pairing || (g_adv_enabled && bonded_peer_count() > 0);
      if (should_advertise && !ble_gap_adv_active()) {
        ESP_LOGW(TAG, "Advertising watchdog: expected to be advertising but was not - restarting");
        start_advertising();
      } else if (should_advertise && !pairing &&
                 now - g_last_adv_rearm_ms >= ADV_REARM_INTERVAL_MS) {
        // Advertising claims to be active but nothing has connected for a
        // long time. Force the same stop+start the manual switch performs,
        // which also refreshes the bond whitelist. Skipped while a pairing
        // window is open so an in-progress pairing is never interrupted.
        ESP_LOGI(TAG, "Advertising re-arm: still disconnected after %u min - restarting advertising",
                 (unsigned) (ADV_REARM_INTERVAL_MS / 60000));
        ble_gap_adv_stop();
        start_advertising();
      }
    }
  }
}

void BoschEbikeLdi::energy_loop_() {
  uint32_t now = millis();
  switch (g_energy_phase) {
    case EnergyPhase::IDLE: {
      // Only while the bike is on, i.e. connected to the bridge via LDI.
      if (!this->last_published_connected_ || g_conn.conn_handle == BLE_HS_CONN_HANDLE_NONE ||
          !g_bike_addr_valid || (int32_t) (now - g_energy_next_ms) < 0)
        return;
      if (!bike_bond_present()) {
        g_energy_status = "no bond with the bike found";
        ESP_LOGW(TAG, "Energy: no bond with the bike in the store - not reading");
        g_energy_next_ms = now + g_energy_read_interval_ms;
        return;
      }
      ESP_LOGI(TAG, "Energy: pausing the LDI link for a read");
      g_ldi_paused_for_energy = true;
      g_energy_phase = EnergyPhase::PAUSING_LDI;
      g_energy_phase_ms = now;
      int rc = ble_gap_terminate(g_conn.conn_handle, BLE_ERR_REM_USER_CONN_TERM);
      if (rc != 0) {
        ESP_LOGW(TAG, "Energy: could not pause the LDI link: %d", rc);
        energy_finish_cycle(false);
      }
      return;
    }
    case EnergyPhase::PAUSING_LDI: {
      if (g_conn.conn_handle == BLE_HS_CONN_HANDLE_NONE) {
        if (energy_start_session()) {
          g_energy_phase = EnergyPhase::SESSION;
        } else {
          energy_finish_cycle(false);
        }
      } else if (now - g_energy_phase_ms >= ENERGY_PAUSE_TIMEOUT_MS) {
        ESP_LOGW(TAG, "Energy: LDI link did not go down - skipping this read");
        energy_finish_cycle(false);
      }
      return;
    }
    case EnergyPhase::SESSION: {
      const bool active = g_energy.connecting || g_energy.conn_handle != BLE_HS_CONN_HANDLE_NONE;
      if (!active) {
        // Session over (values read and disconnected, or failed).
        energy_finish_cycle(g_session_ok);
      } else if (now - g_energy.started_ms >= 2 * ENERGY_SESSION_TIMEOUT_MS) {
        // Terminate/cancel did not produce a disconnect event; give up on it.
        ESP_LOGW(TAG, "Energy: session stuck - abandoning it");
        g_energy = EnergyContext{};
        energy_finish_cycle(false);
      } else if (g_energy.done) {
        // Already terminating; wait for the disconnect.
      } else if ((this->energy_delivered_sensor_ == nullptr || g_energy.got_energy) &&
                 (!this->wants_modes_() || modes_complete()) &&
                 (this->assist_mode_text_sensor_ == nullptr || g_modes.names_received) &&
                 ((g_extras.received_mask | g_extras.unavailable_mask) & this->extra_read_mask_()) ==
                     this->extra_read_mask_()) {
        g_energy.done = true;
        g_session_ok = true;
        g_energy_status = "last read succeeded";
        this->publish_mode_distances_();
        this->publish_extra_values_();
        energy_terminate("values received");
      } else if (now - g_energy.started_ms >= ENERGY_SESSION_TIMEOUT_MS) {
        if (strcmp(g_energy_status, "timed out without a value") != 0) {
          ESP_LOGW(TAG, "Energy: session timed out (energy %s, modes: ids %d names %d distances 0x%x of %u, "
                        "extras 0x%03x of 0x%03x)",
                   g_energy.got_energy ? "received" : "missing", g_modes.ids_received,
                   g_modes.names_received, g_modes.distance_mask, g_modes.count,
                   g_extras.received_mask, this->extra_read_mask_());
          g_energy_status = "timed out without a value";
          // Publish whatever did arrive.
          this->publish_mode_distances_();
          this->publish_extra_values_();
          if (g_energy.connecting) {
            ble_gap_conn_cancel();
          } else {
            energy_terminate("timeout");
          }
        }
      } else if (g_energy.ready && !g_energy.handshake_sent &&
                 (g_energy.ctrl_seen || now - g_energy.ready_ms >= LEGACY_HANDSHAKE_FALLBACK_MS)) {
        g_energy.handshake_sent = true;
        legacy_send_handshake(this->energy_delivered_sensor_ != nullptr, this->wants_modes_(),
                              this->assist_mode_text_sensor_ != nullptr, this->extra_read_mask_());
      }
      return;
    }
    case EnergyPhase::RESUMING: {
      if (g_conn.conn_handle != BLE_HS_CONN_HANDLE_NONE) {
        ESP_LOGI(TAG, "Energy: bike reconnected via LDI after %u ms",
                 (unsigned) (now - g_energy_phase_ms));
        g_energy_phase = EnergyPhase::IDLE;
      } else if (now - g_energy_phase_ms >= ENERGY_RESUME_TIMEOUT_MS) {
        // Bike did not come back (probably switched off): report it honestly.
        ESP_LOGW(TAG, "Energy: bike did not reconnect via LDI - reporting disconnected");
        g_energy_phase = EnergyPhase::IDLE;
        this->on_connect_state_change(false);
      }
      return;
    }
  }
}

// Publishes each configured assist-mode sensor whose mode (display name,
// case-insensitive, or mode ID) was found with a distance in this session.
// Slot index of the active mode with this display name (case-insensitive) or
// mode ID, or -1.
static int find_mode_slot(const std::string &key) {
  for (uint8_t i = 0; i < g_modes.count; i++) {
    const ModeSlot &m = g_modes.slots[i];
    if (strcasecmp(key.c_str(), m.name) == 0 || strcmp(key.c_str(), m.id) == 0) return i;
  }
  return -1;
}

// Publishes each configured assist-mode distance / energy sensor whose mode
// was found with a value in this session.
void BoschEbikeLdi::publish_mode_distances_() {
  if (!this->wants_modes_() || !g_modes.ids_received) return;
  for (uint8_t i = 0; i < g_modes.count; i++) {
    const ModeSlot &m = g_modes.slots[i];
    bool have = g_modes.distance_mask & (1u << i);
    if (!g_modes_logged) {
      ESP_LOGI(TAG, "Energy: assist mode slot %u: name '%s', mode ID '%s', distance %s%.1f km, energy %u Wh",
               i, m.name, m.id, have ? "" : "(missing) ", m.distance_m / 1000.0f, (unsigned) m.energy);
    } else {
      ESP_LOGD(TAG, "Energy: assist mode '%s' (%s): %.1f km, %u Wh", m.name, m.id,
               m.distance_m / 1000.0f, (unsigned) m.energy);
    }
  }
  auto publish = [](std::vector<std::pair<std::string, sensor::Sensor *>> &list, bool energy) {
    for (auto &entry : list) {
      int i = find_mode_slot(entry.first);
      if (i < 0) {
        if (!g_modes_logged)
          ESP_LOGW(TAG, "Energy: no active assist mode named '%s' - see the mode list above",
                   entry.first.c_str());
        continue;
      }
      if (!(g_modes.distance_mask & (1u << i))) continue;
      const ModeSlot &m = g_modes.slots[i];
      entry.second->publish_state(energy ? float(m.energy) : m.distance_m / 1000.0f);
    }
  };
  publish(this->mode_distance_sensors_, false);
  publish(this->mode_energy_sensors_, true);
  g_modes_logged = true;
}

// Data IDs the configured battery / drive unit sensors need.
uint16_t BoschEbikeLdi::extra_read_mask_() const {
  uint16_t mask = 0;
  for (uint8_t i = 0; i < EXTRA_COUNT; i++) {
    if (this->extra_sensors_[i] != nullptr) mask |= uint16_t(1u << i);
  }
  if (this->assist_mode_text_sensor_ != nullptr) mask |= uint16_t(1u << EXTRA_ASSIST_MODE);
  return mask;
}

bool BoschEbikeLdi::wants_modes_() const {
  return !this->mode_distance_sensors_.empty() || !this->mode_energy_sensors_.empty();
}

bool BoschEbikeLdi::wants_phone_style_reads_() const {
  return this->energy_delivered_sensor_ != nullptr || this->wants_modes_() ||
         this->extra_read_mask_() != 0;
}

void BoschEbikeLdi::publish_extra_values_() {
  for (uint8_t i = 0; i < EXTRA_COUNT; i++) {
    if (!(g_extras.received_mask & (1u << i))) continue;
    float value = g_extras.values[i] * EXTRA_DEFS[i].scale;
    if (!g_extras_logged) {
      ESP_LOGI(TAG, "Energy: 0x%04x %s: raw %u -> %.3f", EXTRA_DEFS[i].id, EXTRA_DEFS[i].name,
               (unsigned) g_extras.values[i], value);
    } else {
      ESP_LOGD(TAG, "Energy: %s = %.3f", EXTRA_DEFS[i].name, value);
    }
    if (this->extra_sensors_[i] != nullptr) this->extra_sensors_[i]->publish_state(value);
  }
  // Current assist mode as text: slot index -> name from 0x180c.
  if (this->assist_mode_text_sensor_ != nullptr && (g_extras.received_mask & (1u << EXTRA_ASSIST_MODE))) {
    uint32_t slot = g_extras.values[EXTRA_ASSIST_MODE];
    if (slot < g_modes.name_count) {
      this->assist_mode_text_sensor_->publish_state(g_modes.slots[slot].name);
    } else {
      char buf[16];
      snprintf(buf, sizeof(buf), "slot %u", (unsigned) slot);
      this->assist_mode_text_sensor_->publish_state(buf);
    }
  }
  if (g_extras.received_mask != 0) g_extras_logged = true;
}

void BoschEbikeLdi::publish_decoded_() {
  // Convert raw scales into HA-friendly units. Only fields that changed since
  // the last publish are sent: the bike notifies ~2x per second and most
  // fields repeat, while ESPHome does not dedupe - every publish_state() is
  // its own MQTT message / API frame. published_ is cleared on disconnect, so
  // everything is sent again after a reconnect.
  const LiveData &n = this->latest_;
  const LiveData &p = this->published_;
  auto changed = [](bool present, bool was_present, auto now, auto before) {
    return present && (!was_present || now != before);
  };
  if (this->speed_sensor_ && changed(n.speed_present, p.speed_present, n.speed_raw, p.speed_raw)) {
    this->speed_sensor_->publish_state(n.speed_raw / 100.0f);
  }
  if (this->cadence_sensor_ && changed(n.cadence_present, p.cadence_present, n.cadence, p.cadence)) {
    this->cadence_sensor_->publish_state(n.cadence);
  }
  if (this->rider_power_sensor_ && changed(n.rider_power_present, p.rider_power_present, n.rider_power, p.rider_power)) {
    this->rider_power_sensor_->publish_state(n.rider_power);
  }
  // Rider torque at the crank, computed: P = torque * omega, so
  // torque = rider power / (cadence * 2*pi/60). Below MIN_TORQUE_CADENCE_RPM
  // the division blows up on rounding noise, so it reads 0 there.
  static constexpr int32_t MIN_TORQUE_CADENCE_RPM = 10;
  if (this->rider_torque_sensor_ && n.rider_power_present && n.cadence_present &&
      (changed(n.rider_power_present, p.rider_power_present, n.rider_power, p.rider_power) ||
       changed(n.cadence_present, p.cadence_present, n.cadence, p.cadence))) {
    float torque = n.cadence >= MIN_TORQUE_CADENCE_RPM
                       ? n.rider_power / (n.cadence * 2.0f * 3.14159265f / 60.0f)
                       : 0.0f;
    this->rider_torque_sensor_->publish_state(torque);
  }
  if (this->ambient_brightness_sensor_ && changed(n.ambient_brightness_present, p.ambient_brightness_present, n.ambient_brightness_raw, p.ambient_brightness_raw)) {
    this->ambient_brightness_sensor_->publish_state(n.ambient_brightness_raw / 1000.0f);
  }
  if (this->battery_soc_sensor_ && changed(n.battery_soc_present, p.battery_soc_present, n.battery_soc, p.battery_soc)) {
    this->battery_soc_sensor_->publish_state(n.battery_soc);
  }
  if (this->odometer_sensor_ && changed(n.odometer_present, p.odometer_present, n.odometer, p.odometer)) {
    // publish in km (one decimal will be obvious in HA)
    this->odometer_sensor_->publish_state(n.odometer / 1000.0f);
  }

  if (this->light_sensor_ && changed(n.bike_light_present, p.bike_light_present, n.bike_light, p.bike_light)) {
    // 1 = OFF, 2 = ON, 0 = INVALID -> treat invalid as off
    this->light_sensor_->publish_state(n.bike_light == 2);
  }
  if (this->system_locked_sensor_ && changed(n.system_locked_present, p.system_locked_present, n.system_locked, p.system_locked)) {
    // HA device_class=lock: ON=unlocked, OFF=locked. We invert here so
    // the user sees "Abgeschlossen" when the bike is actually locked.
    this->system_locked_sensor_->publish_state(!n.system_locked);
  }
  if (this->charger_connected_sensor_ && changed(n.charger_connected_present, p.charger_connected_present, n.charger_connected, p.charger_connected)) {
    this->charger_connected_sensor_->publish_state(n.charger_connected);
  }
  if (this->light_reserve_sensor_ && changed(n.light_reserve_present, p.light_reserve_present, n.light_reserve, p.light_reserve)) {
    this->light_reserve_sensor_->publish_state(n.light_reserve);
  }
  if (this->diagnosis_active_sensor_ && changed(n.diagnosis_active_present, p.diagnosis_active_present, n.diagnosis_active, p.diagnosis_active)) {
    this->diagnosis_active_sensor_->publish_state(n.diagnosis_active);
  }
  if (this->bike_in_motion_sensor_ && changed(n.bike_not_driving_present, p.bike_not_driving_present, n.bike_not_driving, p.bike_not_driving)) {
    // Spec field is "bike_not_driving" – we expose the inverse, "in motion"
    this->bike_in_motion_sensor_->publish_state(!n.bike_not_driving);
  }

  this->published_ = n;
}

void BoschEbikeLdi::dump_config() {
  ESP_LOGCONFIG(TAG, "Bosch eBike LDI Bridge:");
  ESP_LOGCONFIG(TAG, "  Device name: %s", this->device_name_.c_str());
  ESP_LOGCONFIG(TAG, "  Service UUID: 0000eb20-eaa2-11e9-81b4-2a2ae2dbcce4");
  ESP_LOGCONFIG(TAG, "  Live Data Char: 0000eb21-eaa2-11e9-81b4-2a2ae2dbcce4");
  ESP_LOGCONFIG(TAG, "  Appearance: 0x0480 (Cycling)");
  ESP_LOGCONFIG(TAG, "  Status: v0.6 – advertising watchdog (issue #59)");
  if (this->wants_phone_style_reads_()) {
    ESP_LOGCONFIG(TAG, "  Phone-style reads (energy, assist modes): %s", g_energy_status);
    ESP_LOGCONFIG(TAG, "    First read: %u s after connect, retries: %u x every %u s, then every %u s",
                  (unsigned) (g_energy_first_delay_ms / 1000), (unsigned) g_energy_retry_count,
                  (unsigned) (g_energy_retry_interval_ms / 1000),
                  (unsigned) (g_energy_read_interval_ms / 1000));
    ESP_LOGCONFIG(TAG, "    Energy sensor: %s, last value: %u Wh",
                  this->energy_delivered_sensor_ != nullptr ? "yes" : "no",
                  (unsigned) this->energy_delivered_wh_);
    ESP_LOGCONFIG(TAG, "    Assist mode sensors: %u distance, %u energy, current mode %s",
                  (unsigned) this->mode_distance_sensors_.size(),
                  (unsigned) this->mode_energy_sensors_.size(),
                  this->assist_mode_text_sensor_ != nullptr ? "yes" : "no");
    for (auto &entry : this->mode_distance_sensors_)
      ESP_LOGCONFIG(TAG, "      distance: mode '%s'", entry.first.c_str());
    for (auto &entry : this->mode_energy_sensors_)
      ESP_LOGCONFIG(TAG, "      energy: mode '%s'", entry.first.c_str());
    for (uint8_t i = 0; i < EXTRA_COUNT; i++) {
      if (this->extra_sensors_[i] == nullptr) continue;
      ESP_LOGCONFIG(TAG, "    0x%04x %s%s", EXTRA_DEFS[i].id, EXTRA_DEFS[i].name,
                    (g_extras.unavailable_mask & (1u << i)) ? " - refused by the bike" : "");
    }
    ESP_LOGCONFIG(TAG, "    Notifications received: %u", (unsigned) g_energy_rx_notifies);
  } else {
    ESP_LOGCONFIG(TAG, "  Phone-style reads: no sensors configured that need them");
  }
}

float BoschEbikeLdi::get_setup_priority() const {
  return setup_priority::AFTER_WIFI;
}

void BoschEbikeLdi::on_connect_state_change(bool connected) {
  this->pending_connected_state_ = connected;
  this->connection_dirty_ = true;
  if (!connected) {
    // Reset "present" flags so stale values don't get re-published on reconnect.
    this->latest_ = LiveData{};
    this->published_ = LiveData{};
  }
}

void BoschEbikeLdi::on_live_data_notify(const uint8_t *data, size_t len) {
  LiveData snapshot;
  if (!decode_live_data(data, len, snapshot)) {
    ESP_LOGW(TAG, "Protobuf decode failed (len=%u)", (unsigned) len);
    return;
  }
  this->last_live_data_ms_ = millis();

  // Merge into latest_: only overwrite fields that were actually present
  // in this notification (per Spec §2.2.4.3).
  if (snapshot.speed_present)              { latest_.speed_present = true;              latest_.speed_raw = snapshot.speed_raw; }
  if (snapshot.cadence_present)            { latest_.cadence_present = true;            latest_.cadence = snapshot.cadence; }
  if (snapshot.rider_power_present)        { latest_.rider_power_present = true;        latest_.rider_power = snapshot.rider_power; }
  if (snapshot.ambient_brightness_present) { latest_.ambient_brightness_present = true; latest_.ambient_brightness_raw = snapshot.ambient_brightness_raw; }
  if (snapshot.battery_soc_present)        { latest_.battery_soc_present = true;        latest_.battery_soc = snapshot.battery_soc; }
  if (snapshot.time_present)               { latest_.time_present = true;               latest_.time = snapshot.time; }
  if (snapshot.odometer_present)           { latest_.odometer_present = true;           latest_.odometer = snapshot.odometer; }
  if (snapshot.bike_light_present)         { latest_.bike_light_present = true;         latest_.bike_light = snapshot.bike_light; }
  if (snapshot.system_locked_present)      { latest_.system_locked_present = true;      latest_.system_locked = snapshot.system_locked; }
  if (snapshot.charger_connected_present)  { latest_.charger_connected_present = true;  latest_.charger_connected = snapshot.charger_connected; }
  if (snapshot.light_reserve_present)      { latest_.light_reserve_present = true;      latest_.light_reserve = snapshot.light_reserve; }
  if (snapshot.diagnosis_active_present)   { latest_.diagnosis_active_present = true;   latest_.diagnosis_active = snapshot.diagnosis_active; }
  if (snapshot.bike_not_driving_present)   { latest_.bike_not_driving_present = true;   latest_.bike_not_driving = snapshot.bike_not_driving; }

  this->data_dirty_ = true;
}

void BoschEbikeLdi::on_energy_delivered_wh(uint32_t wh) {
  this->energy_delivered_wh_ = wh;
  this->energy_dirty_ = true;
}

void BoschEbikeLdi::clear_bonding() {
  ESP_LOGW(TAG, "Clearing all bonded peers from NVS");
  ble_store_clear();
}

void BoschEbikeLdi::start_pairing() {
  g_pairing_until_ms = millis() + PAIRING_WINDOW_MS;
  ESP_LOGI(TAG, "Pairing window opened for %u min - discoverable for Flow app",
           (unsigned) (PAIRING_WINDOW_MS / 60000));
  // Re-advertise in pairing mode now (drop any private advertising first).
  // Only touch GAP once the stack is up; before sync on_stack_sync() handles it.
  if (g_ble_synced) {
    ble_gap_adv_stop();
    start_advertising();
  }
}

bool BoschEbikeLdi::is_pairing() { return pairing_window_open(); }

void BoschEbikeLdi::set_advertising_enabled(bool enabled) {
  g_adv_enabled = enabled;
  ESP_LOGI(TAG, "Advertising master switch -> %s", enabled ? "ON" : "OFF");
  // Re-evaluate immediately (no effect while connected; advertising is off
  // during a connection and the new state applies on the next disconnect).
  // Guard on g_ble_synced: the HA switch restores its persisted state during
  // early boot, before the NimBLE stack is up — calling GAP/the bond store then
  // crashes (Issue #41). on_stack_sync() applies the current g_adv_enabled.
  if (g_ble_synced && !this->last_published_connected_) {
    ble_gap_adv_stop();
    start_advertising();
  }
}

bool BoschEbikeLdi::advertising_enabled() { return g_adv_enabled; }

}  // namespace bosch_ebike_ldi
}  // namespace esphome

#endif  // USE_ESP32
