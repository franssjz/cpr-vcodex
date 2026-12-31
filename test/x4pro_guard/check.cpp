// Linux host harness. Real application parser, SD/HTTP update paths and
// ProBoot, with two memory-backed partitions and no device/network access.
#include <openssl/sha.h>
#include <sys/wait.h>
#include <unistd.h>

#include <cstdio>
#include <fstream>
#include <iterator>

#include "FirmwareFlasher.h"
#include "HttpDownloader.h"
#include "OtaUpdater.h"
#include "platform.h"
// Include in this one TU so the harness can simulate BSS reset while
// preserving only RTC memory between boot attempts.
#include "util/ProBoot.cpp"
#include "version.h"

const char CPR_CROSSPOINT_VERSION[] = "2.1.0";
extern "C" bool verifyRollbackLater();

void replaceStagedImage() {
  // Two byte flips preserve the segment XOR. Recompute the ESP trailer
  // so only binding to the bytes from the download catches the swap.
  stage[512] ^= 1;
  stage[513] ^= 1;
  SHA256(stage.data(), stage.size() - 32, stage.data() + stage.size() - 32);
}

int esp_ota_begin(const esp_partition_t* p, size_t n, esp_ota_handle_t* h) {
  ++begins;
  assert(p == &table[1 - run] && boot == run && states[run] == ESP_OTA_IMG_VALID);
  assert(n == image.size() && n <= p->size);
  if (fault == "erase") return -1;
  slots[1 - run].clear();
  states[1 - run] = ESP_OTA_IMG_ABORTED;
  *h = 1;
  return ESP_OK;
}
int esp_ota_write(esp_ota_handle_t, const void* p, size_t n) {
  auto& slot = slots[1 - run];
  const auto* src = static_cast<const uint8_t*>(p);
  if (slot.size() > 9000 && fault == "power-cut") esp_restart();
  if (slot.size() > 9000 && fault == "write") return -1;
  slot.insert(slot.end(), src, src + n);
  return 0;
}
int esp_partition_get_sha256(const esp_partition_t* p, uint8_t* out) {
  if (p == &table[run]) return fault == "running-image" ? -1 : ESP_OK;
  const auto& buf = slots[p - table];
  if (buf.size() < 32) return -1;
  SHA256(buf.data(), buf.size() - 32, out);
  if (fault == "readback") out[0] ^= 1;
  return 0;
}
int esp_ota_end(esp_ota_handle_t) {
  if (fault == "end") return -1;
  auto& slot = slots[1 - run];
  if (slot.size() != image.size()) return -1;
  uint8_t sum[32];
  SHA256(slot.data(), slot.size() - 32, sum);
  return std::memcmp(sum, slot.data() + slot.size() - 32, 32);
}
int esp_ota_set_boot_partition(const esp_partition_t* p) {
  assert(p == &table[1 - run] && slots[1 - run] == image);
  if (fault == "switch") return -1;
  if (fault == "lost-selector") return ESP_OK;
  ++commits;
  boot = 1 - run;
  states[boot] = fault == "early-valid" ? ESP_OTA_IMG_VALID : ESP_OTA_IMG_NEW;
  return 0;
}
std::string assetDigest() {
  uint8_t sha[32];
  SHA256(image.data(), image.size(), sha);
  std::string result;
  for (auto byte : sha) {
    constexpr char hex[] = "0123456789abcdef";
    result += hex[byte >> 4];
    result += hex[byte & 15];
  }
  return result;
}
bool HttpDownloader::fetchUrl(const std::string& url, const DataCallback& consume, const std::string&,
                              const std::string&) {
  if (url != "https://local.invalid/pro.bin") {
    std::string digest = assetDigest();
    const auto unrelated = R"({"name":"firmware.bin","digest":"sha256:)" + digest + R"("},)";
    if (fault == "digest") digest[0] = assetDigest()[0] == '0' ? '1' : '0';
    if (fault == "missing-digest") digest.clear();
    if (fault == "malformed-digest") digest[0] = 'Z';
    const std::string meta =
        R"({"tag_name":"2.1.1","assets":[)" + unrelated + R"({"name":"firmware-x4pro.bin","digest":"sha256:)" + digest +
        R"(","size":)" + std::to_string(image.size()) + R"(,"browser_download_url":"https://local.invalid/pro.bin"}]})";
    return consume(reinterpret_cast<const uint8_t*>(meta.data()), meta.size());
  }
  for (size_t pos = 0; pos < image.size();) {
    const auto n = std::min<size_t>(pos < 24 ? 1 : 4093, image.size() - pos);
    if (!consume(image.data() + pos, n)) return false;
    pos += n;
    if (fault == "disconnect" && pos > 9000) return false;
    if (fault == "short-http" && pos > 9000) return true;
    if (pos == image.size() && fault == "extra-http") return consume(image.data(), 1);
  }
  return true;
}
HttpDownloader::DownloadError HttpDownloader::fetchOtaImage(const std::string&, const DataCallback&, ProgressCallback) {
  std::abort();
}

// Model only the two transitions required of the factory bootloader.
static void reset() {
  if (states[boot] == ESP_OTA_IMG_PENDING_VERIFY) {
    states[boot] = ESP_OTA_IMG_ABORTED;
    boot = 1 - boot;
  }
  run = boot;
  if (states[run] == ESP_OTA_IMG_NEW) states[run] = ESP_OTA_IMG_PENDING_VERIFY;
}

void scenario(int original, bool network, const std::string& which) {
  run = boot = original;
  // Existing updates require a previous healthy trial and a subsequent boot.
  assert(ProBoot::receipt(43 + run, true));
  ProBoot::approvedSequence = 43 + run;
  fault = which;
  assert(verifyRollbackLater());
  const std::vector<uint8_t> good{9, 7, 5, 3, 1};
  slots[run] = good;
  slots[1 - run] = {8, 6, 4};
  const auto backup = slots[1 - run];
  if (fault == "repair" || fault == "rescue") {
    // Exercise the real retained counter across interrupted startup calls,
    // then boot the replacement slot. No prior streak may reject the repair.
    const auto saved = fault;
    fault.clear();
    for (int i = 0; i < 3; ++i) {
      ProBoot::begin();
      assert(!ProBoot::safeMode());
    }
    if (saved == "repair") {
      ProBoot::begin();
      assert(ProBoot::safeMode());
    }
    fault = saved;
  }
  if (fault == "pending") states[run] = ESP_OTA_IMG_PENDING_VERIFY;
  if (fault == "invalid") states[run] = ESP_OTA_IMG_ABORTED;
  if (fault == "staged") boot = 1 - run;
  if (fault == "mixed") {
    table[1 - run].size = table[run].size == 0x640000 ? 0x7e0000 : 0x640000;
    table[1].address = table[1].size + 0x10000;
  }
  if (fault == "sidecar" || fault == "bad-sum" || fault == "short-sum" || fault == "extra-sum") {
    const auto sum = assetDigest() + "\r\n";
    sidecar.assign(sum.begin(), sum.end());
    if (fault == "bad-sum") sidecar[4] ^= 1;
    if (fault == "short-sum") sidecar.resize(63);
    if (fault == "extra-sum") sidecar.back() = 'x';
  }
  if (fault == "layout") table[1 - run].address += 4096;
  if (fault == "otadata") table[2].address -= 4096;
  if (fault == "chip") image[12] = 5;
  if (fault == "hash") image.back() ^= 1;
  if (fault == "truncated") image.resize(image.size() - 4096);
  if (fault == "no-hash") image[23] = 0;
  if (fault == "overflow") std::memset(image.data() + 28, 255, 4);
  if (fault == "board" || fault == "untagged") {
    const std::string tag = "CROSSPOINT-BOARD-V1:x4pro;";
    auto it = std::search(image.begin(), image.end(), tag.begin(), tag.end());
    assert(it != image.end());
    *(it + (fault == "board" ? 20 : 0)) = 'z';
    SHA256(image.data(), image.size() - 32, image.data() + image.size() - 32);
  }
  const int selected = boot;
  bool accepted = false;
  const bool rescue = fault == "rescue";
  try {
    if (rescue) {
      ProBoot::begin();
      assert(false);
    } else if (network) {
      OtaUpdater ota;
      const auto status = ota.checkForUpdate();
      if (which == "missing-digest" || which == "malformed-digest") {
        assert(status == OtaUpdater::JSON_PARSE_ERROR && !begins && !commits && slots[1 - original] == backup);
        return;
      }
      assert(status == OtaUpdater::OK);
      struct Sample {
        OtaUpdater& ota;
        size_t last;
      } sample{ota, 0};
      accepted = ota.installUpdate(
                     [](void* context) {
                       auto& v = *static_cast<Sample*>(context);
                       assert(v.ota.getProcessedSize() >= v.last && v.ota.getProcessedSize() <= v.ota.getTotalSize());
                       v.last = v.ota.getProcessedSize();
                     },
                     &sample) == OtaUpdater::OK;
      if (accepted) assert(sample.last == 2 * image.size());
    } else if (which == "sd-replaced" || which == "sd-confirmed") {
      uint8_t expected[32];
      size_t size = 0;
      assert(firmware_flash::inspectProFile("/candidate.bin", table[1 - run].size, expected, size) ==
             firmware_flash::Result::OK);
      if (which == "sd-replaced") {
        image[512] ^= 1;
        image[513] ^= 1;
        SHA256(image.data(), image.size() - 32, image.data() + image.size() - 32);
      }
      accepted = firmware_flash::flashStagedPro("/candidate.bin", size, expected, nullptr, nullptr) ==
                 firmware_flash::Result::OK;
      assert(opens == 2 && slots[original] == good);
      if (which == "sd-replaced")
        assert(!accepted && !begins && !commits && slots[1 - original] == backup);
      else
        assert(accepted && commits == 1 && slots[1 - original] == image);
      return;
    } else {
      accepted =
          firmware_flash::flashFromSdPath("/candidate.bin", nullptr, nullptr, true) == firmware_flash::Result::OK;
    }
  } catch (Restart&) {
    assert(rescue || fault == "power-cut");
    accepted = rescue;
    if (rescue) assert(renamed && ProBoot::mountedEarly());
  }
  assert(slots[original] == good && !stageExists && opens <= 1);
  if (which == "lost-selector" || which == "early-valid" || which == "switch") {
    assert(!accepted && ProBoot::updatesLocked() && boot == (which == "early-valid" ? 1 - original : original));
    return;
  }
  if (which == "replaced") assert(opens == 1 && stage != image);
  if (which == "sidecar") {
    assert(accepted && commits == 1 && slots[1 - original] == image);
    return;
  }
  if (which == "digest" || which == "bad-sum" || which == "short-sum" || which == "extra-sum" || which == "mixed" ||
      which == "alias" || which == "pending" || which == "invalid" || which == "metadata" || which == "staged" ||
      which == "layout" || which == "otadata" || which == "third" || which == "chip" || which == "board" ||
      which == "hash" || which == "overflow" || which == "no-hash" || which == "untagged" || which == "swap-size" ||
      which == "truncated" || which == "full" || which == "read-only" || which == "close" || which == "short-http" ||
      which == "extra-http" || which == "disconnect" || which == "no-dir" || which == "missing" ||
      which == "replaced" || which == "seek" || which == "sha-start" || which == "sha-feed" || which == "sha-finish" ||
      which == "running-image" || which == "running-no-hash" || which == "duplicate" || which == "selector-crc" ||
      which == "future" || which == "selector-read" || which == "changed") {
    assert(!begins && slots[1 - original] == backup);
  }
  if (which == "power-cut") assert(begins == 1 && slots[1 - original].size() < image.size());
  if (which == "write" || which == "read") assert(aborts == 1);
  if (which != "ok" && which != "crash" && which != "timeout" && which != "confirm" && which != "unhealthy" &&
      which != "repair" && which != "confirm-read" && which != "alone" && which != "no-render" && !rescue) {
    assert(!accepted && !commits && boot == selected);
    return;
  }
  assert(accepted && commits == 1 && boot != original && states[boot] == ESP_OTA_IMG_NEW);
  reset();
  assert(states[run] == ESP_OTA_IMG_PENDING_VERIFY);
  if (which == "alone") states[original] = ESP_OTA_IMG_ABORTED;
  ProBoot::safe = false;
  ProBoot::mounted = false;
  ProBoot::begin();
  assert(!ProBoot::safeMode());
  if (which == "alone" || which == "confirm-read") {
    if (which == "confirm-read") ProBoot::homeRendered();
    ProBoot::finish(which != "alone");
    assert(!armed && !rejects && ProBoot::safeMode() && slots[original] == good);
    assert(marks == (which == "alone" ? 0 : 1));
    return;
  }
  assert(ProBoot::trial() && armed && !marks);
  if (which == "crash") {
    reset();
  } else {
    try {
      if (which == "timeout") timerCallback(nullptr);
      if (which != "no-render") ProBoot::homeRendered();
      ProBoot::finish(which != "unhealthy");
      assert((which == "ok" || which == "repair" || rescue) && !armed && !rejects && marks == 1);
    } catch (Restart&) {
      assert(which != "ok");
      reset();
    }
  }
  assert(states[run] == ESP_OTA_IMG_VALID && slots[original] == good);
  assert(run == ((which == "ok" || which == "repair" || rescue) ? 1 - original : original));
}
int main(int argc, char** argv) {
  assert(argc == 2);
  std::ifstream in(argv[1], std::ios::binary);
  image.assign(std::istreambuf_iterator<char>(in), {});
  assert(image.size() > 65536 && image[12] == 9);
  for (unsigned size : {0x640000, 0x7e0000})
    for (int original : {0, 1})
      for (bool network : {false, true}) {
        setLayout(size);
        for (auto which : {"sd-replaced", "sd-confirmed", "lost-selector",  "early-valid",
                           "mixed",       "digest",       "missing-digest", "malformed-digest",
                           "sidecar",     "bad-sum",      "short-sum",      "extra-sum",
                           "ok",          "alias",        "pending",        "invalid",
                           "third",       "layout",       "otadata",        "staged",
                           "metadata",    "chip",         "board",          "untagged",
                           "hash",        "no-hash",      "erase",          "write",
                           "end",         "power-cut",    "switch",         "crash",
                           "timeout",     "confirm",      "unhealthy",      "read",
                           "readback",    "swap-size",    "overflow",       "rescue",
                           "disconnect",  "repair",       "confirm-read",   "alone",
                           "no-render",   "truncated",    "full",           "read-only",
                           "close",       "short-http",   "extra-http",     "no-dir",
                           "missing",     "replaced",     "seek",           "sha-start",
                           "sha-feed",    "sha-finish",   "running-image",  "running-no-hash",
                           "duplicate",   "selector-crc", "future",         "selector-read",
                           "changed"}) {
          const std::string name(which);
          if (network && (name == "sd-replaced" || name == "sd-confirmed" || name == "rescue" || name == "sidecar" ||
                          name.find("-sum") != std::string::npos))
            continue;
          if (!network && name.find("digest") != std::string::npos) continue;
          if (!network && (name == "disconnect" || name == "full" || name == "read-only" || name == "close" ||
                           name == "short-http" || name == "extra-http" || name == "no-dir" || name == "missing" ||
                           name == "replaced"))
            continue;
          const auto pid = fork();
          assert(pid >= 0);
          if (pid == 0) {
            scenario(original, network, name);
            _exit(0);
          }
          int status;
          waitpid(pid, &status, 0);
          printf("%s %x app%d %s %s\n", status ? "FAIL" : "PASS", size, original, network ? "OTA" : "SD", which);
          fflush(stdout);
          if (status) return 1;
        }
      }
}
