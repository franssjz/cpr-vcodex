#if FREEINK_DEVICE_X4PRO
#include "ProBoot.h"

#include <Arduino.h>
#include <BoardConfig.h>
#include <HalStorage.h>
#include <Logging.h>
#include <esp_ota_ops.h>

#include <atomic>
#include <cstring>

#include "network/FirmwareBoardTag.h"
#include "network/FirmwareFlasher.h"
#include "network/ProOta.h"

#ifndef SIMULATOR
#include <Preferences.h>
#include <esp_app_desc.h>
#include <esp_system.h>
#include <esp_timer.h>
#if !CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE || !CONFIG_APP_ROLLBACK_ENABLE
#error X4 Pro requires rollback support in the app SDK
#endif
// Arduino calls this weak C hook before setup(). Do not let initArduino()
// accept a trial image before the panel, SD card and UI have run.
extern "C" bool verifyRollbackLater() { return true; }
#else
#include <cstdio>
#include <cstdlib>
#endif

namespace ProBoot {
namespace {
constexpr char recovery[] = "/CPR-X4PRO-RECOVERY.bin";
constexpr char consumed[] = "/CPR-X4PRO-RECOVERY.used";
constexpr uint32_t magic = 0x58504230;
constexpr unsigned limit = 3;
RTC_NOINIT_ATTR uint32_t attempts;
bool pending = false;
bool diagnostic = false;
uint32_t trialSequence = 0;
uint32_t approvedSequence = 0;
uint32_t fallbackSequence = 0;
bool safe = false;
bool mounted = false;
bool fallback = false;
bool rejected = false;
std::atomic<bool> painted{false};

#ifndef SIMULATOR
// A factory updater may pre-mark a new app VALID. Only trust a successful
// trial witnessed by this build in this slot, never a removable SD marker.
struct Receipt {
  uint32_t sequence;
  uint32_t address;
  uint32_t slotSize;
  uint8_t elf[32];
};
bool receipt(uint32_t sequence, bool save) {
  const auto* app = esp_app_get_description();
  const auto* slot = esp_ota_get_running_partition();
  if (!app || !ProOta::stockSlot(slot)) return false;
  Receipt expected{sequence, slot->address, slot->size, {}};
  if (!std::memcmp(expected.elf, app->app_elf_sha256, sizeof(expected.elf))) return false;
  std::memcpy(expected.elf, app->app_elf_sha256, sizeof(expected.elf));
  Preferences prefs;
  if (!prefs.begin("cpr-pro", !save)) return false;
  const char* key = slot->subtype == ESP_PARTITION_SUBTYPE_APP_OTA_0 ? "trial0" : "trial1";
  Receipt stored{};
  const bool ok = (!save || prefs.putBytes(key, &expected, sizeof(expected)) == sizeof(expected)) &&
                  prefs.getBytesLength(key) == sizeof(stored) &&
                  prefs.getBytes(key, &stored, sizeof(stored)) == sizeof(stored) &&
                  !std::memcmp(&expected, &stored, sizeof(stored));
  prefs.end();
  return ok;
}

bool sameTrial() {
  ProOta::Selection now;
  return trialSequence && ProOta::inspect(now) && now.sequence == trialSequence &&
         now.state == ESP_OTA_IMG_PENDING_VERIFY && (!fallback || now.previousValid == fallbackSequence);
}

// IDF checks loadability, but an S3 image for another board can also be
// loadable. Inspect only the declared segments, never stale bytes after EOF.
bool compatibleBackup() {
  const auto* part = esp_ota_get_next_update_partition(nullptr);
  if (!ProOta::stockSlot(part) || !esp_ota_check_rollback_is_possible()) return false;
  uint8_t header[24];
  if (esp_partition_read(part, 0, header, sizeof(header)) != ESP_OK || header[0] != 0xe9 || !header[1] ||
      header[1] > 16 || header[12] != 9 || header[13] || header[23] != 1)
    return false;
  board_tag::Scanner scanner;
  uint8_t block[256];
  size_t sinceYield = 0;
  size_t offset = sizeof(header);
  for (unsigned i = 0; i < header[1]; ++i) {
    uint32_t segment[2];
    if (part->size - offset < sizeof(segment) || esp_partition_read(part, offset, segment, sizeof(segment)) != ESP_OK)
      return false;
    offset += sizeof(segment);
    size_t left = segment[1];
    if ((left & 3) || left > part->size - offset) return false;
    while (left) {
      const auto n = left < sizeof(block) ? left : sizeof(block);
      if (esp_partition_read(part, offset, block, n) != ESP_OK) return false;
      scanner.feed(block, n);
      if (scanner.mismatch()) return false;
      offset += n;
      left -= n;
      sinceYield += n;
      if (sinceYield >= 65536) {
        delay(1);
        sinceYield = 0;
      }
    }
  }
  return (offset | 15U) + 33 <= part->size && scanner.matched();
}

esp_timer_handle_t deadline = nullptr;
void timeout(void*) {
  // Only armed for a real bootloader trial with a verified fallback.
  esp_restart();
}
void disarm() {
  if (!deadline) return;
  esp_timer_stop(deadline);
  esp_timer_delete(deadline);
  deadline = nullptr;
}
bool arm() {
  esp_timer_create_args_t args{};
  args.callback = timeout;
  args.name = "pro-trial";
  return esp_timer_create(&args, &deadline) == ESP_OK && esp_timer_start_once(deadline, 90000000ULL) == ESP_OK;
}
bool held(unsigned ms) {
  const auto pin = BoardConfig::ACTIVE.input.down;
  pinMode(pin, INPUT_PULLUP);
  const auto start = millis();
  do {
    if (digitalRead(pin) != LOW) return false;
    delay(10);
  } while (millis() - start < ms);
  return true;
}
#else
void disarm() {}
bool arm() { return !fault("timer"); }
bool held(unsigned ms) { return fault("down") || (ms < 1000 && fault("release")); }
#endif
}  // namespace

#ifdef SIMULATOR
bool fault(const char* stage) {
  const char* value = std::getenv("CPR_SIM_FAULT");
  return value && !std::strcmp(value, stage);
}
#endif

// Do not carry a crash streak from the old slot into a newly staged repair.
void updateStaged() {
  attempts = 0;
  approvedSequence = 0;
}
void enterRecovery() { safe = true; }
bool trial() { return pending; }
bool checking() { return pending || diagnostic; }
bool authorized(uint32_t sequence) { return sequence && sequence == approvedSequence && !checking() && !rejected; }
bool updatesLocked() { return !authorized(approvedSequence); }
bool safeMode() { return safe; }
bool mountedEarly() { return mounted; }
void homeRendered() {
#ifdef SIMULATOR
  if (fault("render")) return;
#endif
  painted.store(true);
}

void fail(const char* reason) {
  LOG_ERR("PRO", "Boot rejected: %s", reason);
  safe = true;
  if (!checking() || rejected) return;
  rejected = true;
  disarm();
  if (fallback) {
#ifndef SIMULATOR
    // On success the IDF never returns. Do not retry a failing metadata
    // write in a reboot loop or invalidate the only bootable image.
    if (sameTrial() && compatibleBackup() && sameTrial()) esp_ota_mark_app_invalid_rollback_and_reboot();
#else
    if (!fault("rollback")) {
      LOG_INF("PRO", "SIM rollback requested");
      std::fflush(nullptr);
      std::_Exit(42);
    }
#endif
  }
  LOG_ERR("PRO", "Rollback unavailable, preserving both slots");
}

void begin() {
  approvedSequence = trialSequence = 0;
#ifndef SIMULATOR
  const auto reset = esp_reset_reason();
  const bool interrupted = reset == ESP_RST_PANIC || reset == ESP_RST_WDT || reset == ESP_RST_INT_WDT ||
                           reset == ESP_RST_TASK_WDT || reset == ESP_RST_CPU_LOCKUP || reset == ESP_RST_SW;
  if (!interrupted) attempts = 0;
  ProOta::Selection selection;
  const bool known = ProOta::inspect(selection);
  pending = known && selection.state == ESP_OTA_IMG_PENDING_VERIFY;
  if (pending) trialSequence = selection.sequence;
  fallbackSequence = selection.previousValid;
  fallback = pending && fallbackSequence && compatibleBackup();
  if (known && selection.state == ESP_OTA_IMG_VALID && receipt(selection.sequence, false))
    approvedSequence = selection.sequence;
#else
  pending = std::getenv("CPR_SIM_TRIAL") != nullptr;
  fallback = pending && !fault("no-backup");
  if (!pending && !std::getenv("CPR_SIM_FIRST_INSTALL")) approvedSequence = 1;
  if (const char* prior = std::getenv("CPR_SIM_FAILED_BOOTS"))
    attempts = magic + static_cast<unsigned>(std::atoi(prior));
#endif
  diagnostic = !pending && !approvedSequence;
  if (diagnostic) LOG_ERR("PRO", "Unverified first boot, updates locked");
  if (attempts < magic || attempts > magic + limit) attempts = magic;
  safe = attempts == magic + limit;
  if (!safe) ++attempts;
  LOG_INF("PRO", "Boot attempt %u trial=%d safe=%d", unsigned(attempts - magic), pending, safe);

  // Never write even a user-supplied rescue image over a trial's fallback.
  if (checking()) {
    const bool down = held(100);
#ifndef SIMULATOR
    // A non-rollback installer may have left NEW/UNDEFINED, or pre-confirmed
    // the image. Never erase either slot in that case. An explicit long hold
    // followed by release can reselect the older VALID image through IDF.
    if (diagnostic && down && known && fallbackSequence &&
        (selection.state == ESP_OTA_IMG_NEW || selection.state == ESP_OTA_IMG_UNDEFINED ||
         selection.state == ESP_OTA_IMG_VALID) &&
        held(6000)) {
      const auto start = millis();
      while (millis() - start < 5000 && held(20)) delay(5);
      // A stuck key or a transient high during a long hold is not consent.
      if (millis() - start >= 5000) return fail("recovery key stuck");
      for (int i = 0; i < 10; ++i) {
        if (digitalRead(BoardConfig::ACTIVE.input.down) == LOW) return fail("recovery key bounce");
        delay(10);
      }
      ProOta::Selection now;
      if (ProOta::runningImageValid() && compatibleBackup() && ProOta::inspect(now) &&
          now.sequence == selection.sequence && now.state == selection.state && now.previousValid == fallbackSequence) {
        const auto* backup = esp_ota_get_next_update_partition(nullptr);
        // Reject only our own selector. Staging the previous app as NEW
        // would erase its VALID record and expose it to a second trial.
        if (esp_ota_mark_app_invalid_rollback() == ESP_OK && esp_ota_get_boot_partition() == backup) esp_restart();
      }
    }
#endif
    if (safe || down) return fail("recovery requested");
    if (fallback && !arm()) return fail("timer");
#ifndef SIMULATOR
    if (!ProOta::runningImageValid()) return fail("running image");
#else
    if (fault("running-image")) return fail("running image");
#endif
    return;
  }

  // GPIO7 is non-strapping. Check it before touch, display, settings,
  // plugins or any reader resources. No SD file alone authorizes a write.
  if (!held(100)) return;
  safe = true;
  mounted = Storage.begin();
#ifndef SIMULATOR
  if (!ProOta::canWrite(esp_ota_get_next_update_partition(nullptr))) return;
#endif
  if (updatesLocked() || !mounted || !Storage.exists(recovery) || Storage.exists(consumed) || !held(3000)) return;
  if (!Storage.rename(recovery, consumed)) return;
  const auto result = firmware_flash::flashFromSdPath(consumed, nullptr, nullptr);
  LOG_INF("PRO", "Headless recovery result %s", firmware_flash::resultName(result));
  if (result != firmware_flash::Result::OK) return;
#ifndef SIMULATOR
  // Let the user release the key before a new trial evaluates it.
  const auto start = millis();
  while (millis() - start < 10000 && held(50)) delay(20);
  if (held(50)) return;  // stuck key: leave the staged image alone until a manual reboot
  esp_restart();
#else
  std::fflush(nullptr);
  std::_Exit(43);
#endif
}

void finish(bool ready) {
  if (safe || rejected) return;
  if (checking()) {
    if (!ready || !painted.load() || !Storage.ready()) return fail("self-test");
    if (diagnostic) {
      diagnostic = false;
      attempts = 0;
      LOG_INF("PRO", "Diagnostic passed, firmware writes remain locked");
      return;
    }
#ifndef SIMULATOR
    // A deadline must not restart the chip in the middle of confirmation.
    disarm();
    if (!sameTrial() || esp_ota_mark_app_valid_cancel_rollback() != ESP_OK) {
      return fail("confirm");
    }
    // Never mark an already confirmed image invalid on a transient read error.
    ProOta::Selection confirmed;
    if (!ProOta::inspect(confirmed) || confirmed.sequence != trialSequence || confirmed.state != ESP_OTA_IMG_VALID) {
      fallback = false;
      return fail("confirmation readback");
    }
    // Keep the old image protected for this whole session. Only a subsequent
    // verified boot can open the update paths. Failure to save stays locked.
    if (!fallback || confirmed.previousValid != fallbackSequence || !receipt(trialSequence, true))
      LOG_ERR("PRO", "No verified trial receipt, firmware writes remain locked");
#else
    if (fault("confirm")) return fail("confirm");
    disarm();
#endif
    pending = false;
    LOG_INF("PRO", "Trial confirmed after Home render");
  }
  attempts = 0;
}
}  // namespace ProBoot
#endif
