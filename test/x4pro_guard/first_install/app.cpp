// Use the production ProBoot policy with the local host HAL. Reboot resets
// ordinary RAM. This adapter does not emulate rendering, timers or hardware.
#include "platform.h"
#include "util/ProBoot.cpp"

int esp_partition_get_sha256(const esp_partition_t* p, uint8_t*) {
  assert(p == &table[run]);
  return fault == "running-image" ? -1 : ESP_OK;
}

namespace firmware_flash {
Result flashFromSdPath(const char*, ProgressCb, void*, bool) {
  std::abort();  // A first boot must never enter the headless installer here.
}
const char* resultName(Result) { return ""; }
}  // namespace firmware_flash

extern "C" int first_boot(int slot, unsigned state, bool backup, int event, uint8_t* sectors, unsigned size) {
  setLayout(size);
  using namespace ProBoot;
  assert(verifyRollbackLater() && (slot == 0 || slot == 1));
  descriptor.app_elf_sha256[0] = 17;
  proofs[0].clear();
  proofs[1].clear();
  stateAddress = nullptr;
  bootSectors = sectors;
  run = boot = slot;
  states[run] = static_cast<esp_ota_img_states_t>(state);
  states[1 - run] = backup ? ESP_OTA_IMG_VALID : ESP_OTA_IMG_ABORTED;
  attempts = ticks = marks = rejects = 0;
  pending = safe = mounted = fallback = rejected = armed = false;
  deadline = nullptr;
  painted.store(false);
  ::fault = event == 3 ? "rescue" : event == 4 ? "confirm" : "";
  if (event == 6) ::fault = "running-image";
  if (event == 7) ::fault = "selector-read";
  if (event == 8) ::fault = "duplicate";
  if (event == 9) ::fault = "selector-crc";
  if (event == 10) ::fault = "late-crc";
  if (event == 11) ::fault = "future";
  if (event == 12) ::fault = "receipt-write";
  if (event == 13) ::fault = "no-nvs";
  holdMs = event >= 23 ? 6500 : 0;
  if (event == 24) ::fault = "backup-board";
  if (event == 25) ::fault = "backup-legacy";
  if (event == 26) ::fault = "backup-read";
  if (event == 27) ::fault = "backup-chip";
  if (event == 28) ::fault = "backup-length";
  if (event == 29) ::fault = "backup-duplicate";
  if (event == 30) ::fault = "return-write";
  if (event == 31) holdMs = 18000;
  if (event == 32) ::fault = "running-image";
  if (event == 33) ::fault = "selector-crc";
  if (event == 34) {
    ::fault = "backup-board";
    holdMs = 0;
  }
  if (event == 36) ::fault = "bounce";
  if (event == 35) holdMs = 0;
  try {
    begin();
    if (sectors && trial() && !safeMode() && event != 4) {
      // The host HAL updates states[] on confirmation. Keep its two physical
      // sectors in sync when ProBoot subsequently re-reads them.
      for (int offset : {0, 4096}) {
        uint32_t seq;
        std::memcpy(&seq, sectors + offset, sizeof(seq));
        if (seq == trialSequence) {
          static_assert(sizeof(uint32_t) == sizeof(states[run]));
          // Bind the live selector state to the HAL write below.
          stateAddress = sectors + offset + 24;
        }
      }
      assert(stateAddress);
    }
    if (!trial()) {
      assert(updatesLocked() && !ProOta::canWrite(&table[1 - run]));
      if (safeMode()) return 2;
      if (event != 2) homeRendered();
      finish(event != 1);
      assert(!marks && !rejects && !armed && updatesLocked());
      return safeMode() ? 2 : 5;
    }
    if (event == 5 && armed) timerCallback(nullptr);
    if (event != 2) homeRendered();
    finish(event != 1);
    assert(!armed);
    if (marks && !safeMode()) {
      // The first process must be unable to erase its fallback even after
      // confirmation. A later healthy boot must match all three fields.
      assert(updatesLocked() && !ProOta::canWrite(&table[1 - run]));
      if (event == 14) ::fault = "changed";
      if (event == 15) descriptor.app_elf_sha256[0]++;
      if (event == 16) std::swap(proofs[0], proofs[1]);
      if (event == 17) ::fault = "receipt-read";
      if (event == 18) proofs[run].resize(3);
      if (event == 19) ::fault = "selector-crc";
      if (event == 20) ::fault = "duplicate";
      if (event == 21) ::fault = "future";
      if (event == 22) ::fault = "selector-read";
      if (event == 35) setLayout(size == 0x640000 ? 0x7e0000 : 0x640000);
      painted.store(false);
      begin();
      const bool allowed = backup && event < 12;
      assert(updatesLocked() != allowed && ProOta::canWrite(&table[1 - run]) == allowed);
      assert(!ProOta::canWrite(&table[run]));
      return 1;
    }
    assert(safeMode());
    return 2;
  } catch (Restart&) {
    assert(!begins && !commits);
    if (rejects) assert(boot == 1 - slot && states[boot] == ESP_OTA_IMG_VALID);
    return rejects ? 3 : 4;
  }
}
