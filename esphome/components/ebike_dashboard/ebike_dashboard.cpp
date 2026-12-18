#ifdef USE_ESP32

#include "ebike_dashboard.h"
#include "dashboard_html.h"
#include "esphome/core/log.h"
#include "esphome/core/version.h"
#include <cinttypes>
#include <cstdio>
#include <cstring>
#include "esp_heap_caps.h"
#include "esp_idf_version.h"
#include "esp_timer.h"
#include "freertos/FreeRTOS.h"
#include "freertos/idf_additions.h"
#include "freertos/task.h"

// Per-core idle task run time; needs the run time stats that __init__.py
// enables and ESP-IDF >= 5.2 for the per-core accessor.
#if defined(CONFIG_FREERTOS_GENERATE_RUN_TIME_STATS) && ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 2, 0)
#define EBIKE_DASHBOARD_CPU_LOAD
#endif

namespace esphome {
namespace ebike_dashboard {

static const char *const TAG = "ebike_dashboard";
static const char *const CONFIG_MARKER = "/*CONFIG*/";
static constexpr int NUM_CORES = portNUM_PROCESSORS < 2 ? portNUM_PROCESSORS : 2;
static constexpr uint32_t CPU_SAMPLE_INTERVAL_MS = 2000;

// Entity names end up inside a <script> block: escape quotes/backslashes and
// '<' (so a name can never close the script tag).
static void append_js_string(std::string &out, const char *s) {
  out += '"';
  for (; *s != '\0'; s++) {
    char c = *s;
    if (c == '"' || c == '\\') {
      out += '\\';
      out += c;
    } else if (c == '<') {
      out += "\\u003c";
    } else if (static_cast<uint8_t>(c) < 0x20) {
      out += ' ';
    } else {
      out += c;
    }
  }
  out += '"';
}

static void append_entity(std::string &out, const char *key, EntityBase *entity) {
  if (entity == nullptr)
    return;
  out += ',';
  out += key;
  out += ':';
  append_js_string(out, entity->get_name().c_str());
}

static bool url_is(AsyncWebServerRequest *request, const char *path) {
#if ESPHOME_VERSION_CODE >= VERSION_CODE(2026, 2, 0)
  char url_buf[AsyncWebServerRequest::URL_BUF_SIZE];
  return request->url_to(url_buf) == path;
#else
  return request->url() == path;
#endif
}

void EbikeDashboard::setup() {
  if (this->system_stats_) {
    this->sys_path_ = std::string(this->path_) + "/sys";
    this->sample_cpu_();
    this->set_interval(CPU_SAMPLE_INTERVAL_MS, [this]() { this->sample_cpu_(); });
  }
  this->base_->add_handler(this);
}

void EbikeDashboard::sample_cpu_() {
#ifdef EBIKE_DASHBOARD_CPU_LOAD
  // Both counters are 1 MHz esp_timer based and wrap after ~71 min as
  // uint32_t; unsigned deltas over the 2 s interval are unaffected.
  uint32_t now = static_cast<uint32_t>(esp_timer_get_time());
  uint32_t elapsed = now - this->last_time_;
  for (int core = 0; core < NUM_CORES; core++) {
    uint32_t idle = static_cast<uint32_t>(ulTaskGetIdleRunTimeCounterForCore(core));
    if (this->last_time_ != 0 && elapsed > 0) {
      uint64_t idle_pct = static_cast<uint64_t>(idle - this->last_idle_[core]) * 100 / elapsed;
      this->cpu_load_[core] = static_cast<int8_t>(idle_pct >= 100 ? 0 : 100 - idle_pct);
    }
    this->last_idle_[core] = idle;
  }
  this->last_time_ = now;
#endif
}

void EbikeDashboard::dump_config() {
  ESP_LOGCONFIG(TAG, "eBike Dashboard:");
  ESP_LOGCONFIG(TAG, "  Path: %s", this->path_);
  ESP_LOGCONFIG(TAG, "  History: %u s", (unsigned) this->history_s_);
  if (this->system_stats_) {
    ESP_LOGCONFIG(TAG, "  System stats: %s", this->sys_path_.c_str());
#ifndef EBIKE_DASHBOARD_CPU_LOAD
    ESP_LOGCONFIG(TAG, "  CPU load: not available (needs ESP-IDF >= 5.2 with run time stats)");
#endif
  }
}

bool EbikeDashboard::canHandle(AsyncWebServerRequest *request) const {
  if (request->method() != HTTP_GET)
    return false;
  if (url_is(request, this->path_))
    return true;
  return this->system_stats_ && url_is(request, this->sys_path_.c_str());
}

void EbikeDashboard::handleRequest(AsyncWebServerRequest *request) {
  if (this->system_stats_ && url_is(request, this->sys_path_.c_str())) {
    this->send_sys_(request);
  } else {
    this->send_page_(request);
  }
}

void EbikeDashboard::send_sys_(AsyncWebServerRequest *request) {
  char cpu[16] = "null";
  if (this->cpu_load_[0] >= 0) {
    if (NUM_CORES > 1 && this->cpu_load_[1] >= 0) {
      snprintf(cpu, sizeof(cpu), "[%d,%d]", this->cpu_load_[0], this->cpu_load_[1]);
    } else {
      snprintf(cpu, sizeof(cpu), "[%d]", this->cpu_load_[0]);
    }
  }
  char buf[192];
  snprintf(buf, sizeof(buf),
           "{\"cpu\":%s,\"heap_free\":%u,\"heap_total\":%u,\"heap_min\":%u,\"heap_block\":%u,"
           "\"uptime\":%" PRIu32 "}",
           cpu, (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_total_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL),
           (unsigned) heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL),
           static_cast<uint32_t>(esp_timer_get_time() / 1000000));
  AsyncWebServerResponse *response = request->beginResponse(200, "application/json", std::string(buf));
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

void EbikeDashboard::send_page_(AsyncWebServerRequest *request) {
  std::string cfg = "var CFG={history:";
  cfg += std::to_string(this->history_s_);
  if (this->system_stats_) {
    cfg += ",sys:";
    append_js_string(cfg, this->sys_path_.c_str());
  }
  append_entity(cfg, "speed", this->speed_);
  append_entity(cfg, "cadence", this->cadence_);
  append_entity(cfg, "power", this->power_);
  append_entity(cfg, "torque", this->torque_);
  append_entity(cfg, "battery", this->battery_);
  append_entity(cfg, "odometer", this->odometer_);
  append_entity(cfg, "connected", this->connected_);
  cfg += "};";

  const char *marker = strstr(DASHBOARD_HTML, CONFIG_MARKER);
  std::string page;
  page.reserve(sizeof(DASHBOARD_HTML) + cfg.size());
  page.append(DASHBOARD_HTML, marker - DASHBOARD_HTML);
  page += cfg;
  page.append(marker + strlen(CONFIG_MARKER));

  AsyncWebServerResponse *response = request->beginResponse(200, "text/html", page);
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

}  // namespace ebike_dashboard
}  // namespace esphome

#endif  // USE_ESP32
