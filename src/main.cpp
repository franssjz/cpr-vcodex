#include <Arduino.h>
#include <BoardConfig.h>
#include <Epub.h>
#include <FontCacheManager.h>
#include <FontDecompressor.h>
#include <GfxRenderer.h>
#include <HalClock.h>
#include <HalDisplay.h>
#include <HalFrontlight.h>
#include <HalGPIO.h>
#include <HalMemory.h>
#include <HalPowerManager.h>
#include <HalStorage.h>
#include <HalSystem.h>
#include <HalTiltSensor.h>
#include <I18n.h>
#include <Logging.h>
#include <Memory.h>
#include <SPI.h>
#include <TrustedTime.h>
#include <VectorFontSupport.h>
#include <WiFi.h>
#include <XteinkDetect.h>
#ifdef CROSSPOINT_PACKED_BUILTIN_FONTS
#include <BuiltinFontsShared.generated.h>
#else
#include <builtinFonts/all.h>
#endif
#include <esp_ota_ops.h>
#if FREEINK_CAP_TOUCH
#include <esp_sntp.h>
#endif

#include <cstring>
#include <ctime>

#include "AchievementsStore.h"
#include "CrossPointSettings.h"
#include "CrossPointState.h"
#include "FavoritesStore.h"
#include "FlashcardsStore.h"
#include "KOReaderCredentialStore.h"
#include "MappedInputManager.h"
#include "OpdsServerStore.h"
#include "ReadingStatsStore.h"
#include "RecentBooksStore.h"
#include "SdCardFontGlobals.h"
#include "SdCardFontSystem.h"
#include "SilentRestart.h"
#include "UiFontSelection.h"
#include "WifiCredentialStore.h"
#include "activities/Activity.h"
#include "activities/ActivityManager.h"
#include "activities/apps/FlashcardsAppActivity.h"
#include "activities/reader/KOReaderSyncActivity.h"
#include "activities/settings/KOReaderAuthActivity.h"
#include "activities/settings/OtaUpdateActivity.h"
#include "activities/settings/SdFirmwareUpdateActivity.h"
#include "components/UITheme.h"
#include "fontIds.h"
#include "network/KOReaderSyncRecovery.h"
#include "platform/UsbSerialJtagHandoff.h"
#include "util/BootRecovery.h"
#include "util/ButtonNavigator.h"
#include "util/CprVcodexLogs.h"
#include "util/PluginEvents.h"
#include "util/ProBoot.h"
#include "util/ReaderSchedule.h"
#include "util/ScreenshotUtil.h"
#include "util/TimeUtils.h"
#include "util/Timezones.h"
#include "version.h"

#if CROSSPOINT_VECTOR_FONTS
// Rendering (incl. FreeType TTF rasterization) runs on the Arduino loop task.
// The default 8 KB stack overflows inside FreeType's FT_Open_Face / variable-font
// parsing. This runtime override applies even with the prebuilt (dio_opi) core,
// where CONFIG_ARDUINO_LOOP_STACK_SIZE from sdkconfig is baked in and ignored.
// Vector-font boards only: without TTF the stock loop stack has always sufficed,
// and non-PSRAM boards need the 16KB back in DRAM.
SET_LOOP_TASK_STACK_SIZE(24 * 1024)
#endif

GfxRenderer renderer(display);
MappedInputManager mappedInputManager(gpio, renderer);
ActivityManager activityManager(renderer, mappedInputManager);
FontDecompressor fontDecompressor;
SdCardFontSystem sdFontSystem;
FontCacheManager fontCacheManager(renderer.getFontMap(), renderer.getSdCardFonts(), renderer.getTtfFonts());
static unsigned long allowSleepAt = 0;
static unsigned long lastX4ProPowerClickAt = 0;

namespace {
constexpr unsigned long X4PRO_POWER_DOUBLE_CLICK_MS = 500;
constexpr unsigned long X4PRO_POWER_CLICK_MAX_HOLD_MS = 300;
}  // namespace

// A wake hold must never become an in-app power-button action.  Boot may continue
// while the button is held; swallow the one release that ends that wake gesture.
static bool wakePowerReleasePending = false;

// Fonts
EpdFont bookerly14RegularFont(&bookerly_14_regular);
EpdFont bookerly14BoldFont(&bookerly_14_bold);
EpdFont bookerly14ItalicFont(&bookerly_14_italic);
EpdFont bookerly14BoldItalicFont(&bookerly_14_bolditalic);
EpdFontFamily bookerly14FontFamily(&bookerly14RegularFont, &bookerly14BoldFont, &bookerly14ItalicFont,
                                   &bookerly14BoldItalicFont);
#ifndef OMIT_FONTS
EpdFont bookerly10RegularFont(&bookerly_10_regular);
EpdFont bookerly10BoldFont(&bookerly_10_bold);
EpdFont bookerly10ItalicFont(&bookerly_10_italic);
EpdFont bookerly10BoldItalicFont(&bookerly_10_bolditalic);
EpdFontFamily bookerly10FontFamily(&bookerly10RegularFont, &bookerly10BoldFont, &bookerly10ItalicFont,
                                   &bookerly10BoldItalicFont);
EpdFont bookerly12RegularFont(&bookerly_12_regular);
EpdFont bookerly12BoldFont(&bookerly_12_bold);
EpdFont bookerly12ItalicFont(&bookerly_12_italic);
EpdFont bookerly12BoldItalicFont(&bookerly_12_bolditalic);
EpdFontFamily bookerly12FontFamily(&bookerly12RegularFont, &bookerly12BoldFont, &bookerly12ItalicFont,
                                   &bookerly12BoldItalicFont);
EpdFont bookerly16RegularFont(&bookerly_16_regular);
EpdFont bookerly16BoldFont(&bookerly_16_bold);
EpdFont bookerly16ItalicFont(&bookerly_16_italic);
EpdFont bookerly16BoldItalicFont(&bookerly_16_bolditalic);
EpdFontFamily bookerly16FontFamily(&bookerly16RegularFont, &bookerly16BoldFont, &bookerly16ItalicFont,
                                   &bookerly16BoldItalicFont);
EpdFont bookerly18RegularFont(&bookerly_18_regular);
EpdFont bookerly18BoldFont(&bookerly_18_bold);
EpdFont bookerly18ItalicFont(&bookerly_18_italic);
EpdFont bookerly18BoldItalicFont(&bookerly_18_bolditalic);
EpdFontFamily bookerly18FontFamily(&bookerly18RegularFont, &bookerly18BoldFont, &bookerly18ItalicFont,
                                   &bookerly18BoldItalicFont);

EpdFont notosans10RegularFont(&notosans_10_regular);
EpdFont notosans10BoldFont(&notosans_10_bold);
EpdFont notosans10ItalicFont(&notosans_10_italic);
EpdFont notosans10BoldItalicFont(&notosans_10_bolditalic);
EpdFontFamily notosans10FontFamily(&notosans10RegularFont, &notosans10BoldFont, &notosans10ItalicFont,
                                   &notosans10BoldItalicFont);
EpdFont notosans12RegularFont(&notosans_12_regular);
EpdFont notosans12BoldFont(&notosans_12_bold);
EpdFont notosans12ItalicFont(&notosans_12_italic);
EpdFont notosans12BoldItalicFont(&notosans_12_bolditalic);
EpdFontFamily notosans12FontFamily(&notosans12RegularFont, &notosans12BoldFont, &notosans12ItalicFont,
                                   &notosans12BoldItalicFont);
EpdFont notosans14RegularFont(&notosans_14_regular);
EpdFont notosans14BoldFont(&notosans_14_bold);
EpdFont notosans14ItalicFont(&notosans_14_italic);
EpdFont notosans14BoldItalicFont(&notosans_14_bolditalic);
EpdFontFamily notosans14FontFamily(&notosans14RegularFont, &notosans14BoldFont, &notosans14ItalicFont,
                                   &notosans14BoldItalicFont);
EpdFont notosans16RegularFont(&notosans_16_regular);
EpdFont notosans16BoldFont(&notosans_16_bold);
EpdFont notosans16ItalicFont(&notosans_16_italic);
EpdFont notosans16BoldItalicFont(&notosans_16_bolditalic);
EpdFontFamily notosans16FontFamily(&notosans16RegularFont, &notosans16BoldFont, &notosans16ItalicFont,
                                   &notosans16BoldItalicFont);
EpdFont notosans18RegularFont(&notosans_18_regular);
EpdFont notosans18BoldFont(&notosans_18_bold);
EpdFont notosans18ItalicFont(&notosans_18_italic);
EpdFont notosans18BoldItalicFont(&notosans_18_bolditalic);
EpdFontFamily notosans18FontFamily(&notosans18RegularFont, &notosans18BoldFont, &notosans18ItalicFont,
                                   &notosans18BoldItalicFont);

#endif  // OMIT_FONTS

EpdFont smallFont(&notosans_8_regular);
EpdFontFamily smallFontFamily(&smallFont);

EpdFont ui10RegularFont(&ubuntu_10_regular);
EpdFont ui10BoldFont(&ubuntu_10_bold);
EpdFontFamily ui10FontFamily(&ui10RegularFont, &ui10BoldFont);

EpdFont ui12RegularFont(&ubuntu_12_regular);
EpdFont ui12BoldFont(&ubuntu_12_bold);
EpdFontFamily ui12FontFamily(&ui12RegularFont, &ui12BoldFont);

namespace {

bool shouldUseNotoUiFonts(const Language lang) {
#ifdef OMIT_FONTS
  (void)lang;
  return false;
#else
  return lang == Language::VI;
#endif
}

void applyUiFontsForLanguage(const Language lang) {
  renderer.insertFont(SMALL_FONT_ID, smallFontFamily);

#ifdef OMIT_FONTS
  (void)lang;
  renderer.insertFont(UI_10_FONT_ID, ui10FontFamily);
  renderer.insertFont(UI_12_FONT_ID, ui12FontFamily);
#else
  if (shouldUseNotoUiFonts(lang)) {
    // Keep Vietnamese UI at 10 pt for both slots to preserve existing layouts
    // while still providing full glyph coverage.
    renderer.insertFont(UI_10_FONT_ID, notosans10FontFamily);
    renderer.insertFont(UI_12_FONT_ID, notosans10FontFamily);
    LOG_INF("MAIN", "UI fonts: Noto Sans 8/10/10 for language %s", I18N.getLanguageName(lang));
    return;
  }

  renderer.insertFont(UI_10_FONT_ID, ui10FontFamily);
  renderer.insertFont(UI_12_FONT_ID, ui12FontFamily);
#endif

  LOG_INF("MAIN", "UI fonts: default UI stack for language %s", I18N.getLanguageName(lang));
}

}  // namespace

void refreshUiFontsForCurrentLanguage() { applyUiFontsForLanguage(I18N.getLanguage()); }
void useLanguageSelectionUiFonts() {
  // The built-in Ubuntu UI faces cover every language name, including Hebrew
  // and Vietnamese. The Noto Sans reader face used for Vietnamese UI lacks Hebrew.
  applyUiFontsForLanguage(Language::EN);
}

// Definitions for SilentRestart.h. RTC_NOINIT survives ESP.restart() but not power loss.
RTC_NOINIT_ATTR uint32_t silentRebootMagic;
RTC_NOINIT_ATTR uint32_t silentRebootTarget;
RTC_NOINIT_ATTR uint32_t silentRebootPayload;
RTC_NOINIT_ATTR KOReaderRecovery::Record koReaderRebootRecord;
constexpr uint32_t SILENT_REBOOT_MAGIC = 0xC1EAB007;
constexpr uint32_t SILENT_REBOOT_TARGET_HOME = 0;
constexpr uint32_t SILENT_REBOOT_TARGET_READER = 1;
constexpr uint32_t SILENT_REBOOT_TARGET_OTA = 2;
constexpr uint32_t SILENT_REBOOT_TARGET_SETTINGS = 3;
constexpr uint32_t SILENT_REBOOT_TARGET_JOIN_NETWORK = 4;
constexpr uint32_t SILENT_REBOOT_TARGET_KOREADER = 5;
constexpr uint32_t SILENT_REBOOT_TARGET_MAX = SILENT_REBOOT_TARGET_KOREADER;
constexpr uint32_t SILENT_REBOOT_LIGHT_ON = 1U << 0;

// How the device is coming back to life, resolved once at boot. Both resume
// flows suppress the splash and leave the panel holding its pre-boot frame; a
// plain boot shows the splash. See setup() for the resolution.
enum class BootResume : uint8_t {
  Splash,          // cold boot, flash, panic, or plain reboot
  Silent,          // heap-defrag ESP.restart() (RTC flag; lost on power loss)
  SplashlessWake,  // wake from deep sleep with the splash suppressed by the SD flag
};

// Latched true once enterDeepSleep() commits to sleeping, before it tears down
// the current activity. WiFi activities call silentRestart() in onExit() to
// clear heap fragmentation on the way out, but deep sleep is a full chip reset
// on wake and already clears the heap, so rebooting here would just power the
// device back up against the user's sleep gesture. Never cleared:
// startDeepSleep() does not return, so a set latch only ends at the wakeup reset.
static bool deepSleepInProgress = false;

#if FREEINK_CAP_TOUCH
static bool finishWifiSessionWithoutRestart() {
  if (!BoardConfig::hasTouch()) return false;
  // Preserve the fork's peripheral state across Wi-Fi activity exits.
  if (esp_sntp_enabled()) esp_sntp_stop();
  WiFi.mode(WIFI_OFF);
  delay(100);
  return true;
}
#endif

// A silent restart is internal maintenance, so the light must come back exactly
// as the user left it. SETTINGS.frontlightOn is the saved preference and
// legitimately diverges from the live state (a wake with Restore Light on Wake
// off leaves the light off while the saved "was on" preference is kept), so
// carry the live state across the reboot instead of re-deriving it from
// settings. Cleared with the magic in setup().
static void armSilentReboot(const uint32_t target) {
  silentRebootTarget = target;
  silentRebootPayload = Frontlight.isOn() ? SILENT_REBOOT_LIGHT_ON : 0;
  silentRebootMagic = SILENT_REBOOT_MAGIC;
}

// Returns instead of rebooting when sleep supersedes the reboot; callers keep
// running in that case.
static void silentRestartTo(const uint32_t target, const char* targetName) {
  if (deepSleepInProgress) return;  // sleeping supersedes the heap-defrag reboot
#if FREEINK_CAP_TOUCH
  if (finishWifiSessionWithoutRestart()) return;
#endif
  armSilentReboot(target);
  LOG_DBG("MAIN", "Silent restart (target=%s)", targetName);
  // E-ink retains the previous frame until the target's first paint lands
  // (~2-3s). Without an overlay, users don't see the reboot and fire input
  // through to the new activity. On Home, Select on the default
  // selectorIndex=0 opens the most-recent book, looking like a trampoline back
  // to the reader they just exited.
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
}

void silentRestart() { silentRestartTo(SILENT_REBOOT_TARGET_HOME, "home"); }

void silentRestartToReader() { silentRestartTo(SILENT_REBOOT_TARGET_READER, "reader"); }

void silentRestartToSettings() { silentRestartTo(SILENT_REBOOT_TARGET_SETTINGS, "settings"); }

void silentRestartToJoinNetwork() {
  if (deepSleepInProgress) return;
#if FREEINK_CAP_TOUCH
  // A software reset would cycle touch/frontlight rails; those boards proceed
  // into Join Network without the fresh-heap reboot (return, don't stop WiFi —
  // this runs on the way *in*, unlike the exit-time silentRestart()).
  if (BoardConfig::hasTouch()) return;
#endif
  armSilentReboot(SILENT_REBOOT_TARGET_JOIN_NETWORK);
  LOG_DBG("MAIN", "Silent restart (target=join-network)");
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
}

void restartToHomeAfterStorageHandoff() {
  if (deepSleepInProgress) return;  // sleeping supersedes the storage handoff reboot
  armSilentReboot(SILENT_REBOOT_TARGET_HOME);
  LOG_DBG("MAIN", "Restart after storage handoff (target=home)");
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  handoffUsbOtgToSerialJtag();
  ESP.restart();
}

void silentRestartToOta() {
  if (deepSleepInProgress) return;
  // Adapted from CrossInk's silentRestartToNetwork(OTA). The token is consumed
  // once in setup(), so an interrupted boot cannot loop back into the updater.
  armSilentReboot(SILENT_REBOOT_TARGET_OTA);
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
}

static bool supportsKOReaderRecovery() {
  // Restrict the workaround to the no-PSRAM X3/X4. In particular, a reset must
  // not cycle the externally powered touch/frontlight rails on other boards.
  return !BoardConfig::hasTouch() && (BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX3 ||
                                      BoardConfig::ACTIVE.board == BoardConfig::Board::XteinkX4);
}

static const KOReaderProfile* validatedKOReaderRecoveryProfile(const KOReaderRecoveryRequest& request) {
  if (!KOReaderRecovery::validRequest(request)) return nullptr;
  const auto* profile = KOREADER_STORE.getProfile(request.profileIndex);
  if (!profile || profile->username.empty() || profile->password.empty()) return nullptr;
  const uint32_t identity =
      KOReaderRecovery::profileIdentity(profile->username, KOReaderCredentialStore::resolveBaseUrl(profile->serverUrl));
  return KOReaderRecovery::matchesProfile(request, KOREADER_STORE.getCount(), KOREADER_STORE.getActiveIndex(), identity)
             ? profile
             : nullptr;
}

bool silentRestartToKOReader(const KOReaderRecoveryRequest& request) {
  koReaderRebootRecord = {};
  if (deepSleepInProgress || !supportsKOReaderRecovery() || !validatedKOReaderRecoveryProfile(request)) return false;
  // A restart must never discard an unsaved credential edit. Existing profile
  // storage owns the password; the RTC record contains only an identity check.
  if (!KOREADER_STORE.saveToFile()) {
    LOG_ERR("KOSync", "Cannot save profile before memory recovery; keeping failure screen");
    return false;
  }
  if (!KOReaderRecovery::arm(koReaderRebootRecord, request)) return false;
  armSilentReboot(SILENT_REBOOT_TARGET_KOREADER);
  LOG_INF("KOSync", "Restarting once after rejected TLS preflight (operation=%u)",
          static_cast<unsigned>(request.operation));
  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  delay(50);
  ESP.restart();
  return true;
}

void toggleFrontlight() {
  if (!Frontlight.present()) return;
  const bool lightOn = !Frontlight.isOn();
  Frontlight.setOn(lightOn);
  SETTINGS.frontlightOn = lightOn ? 1 : 0;
  SETTINGS.saveToFile();
  LOG_INF("LIGHT", "Frontlight toggled %s", lightOn ? "on" : "off");
}

bool handleX4ProFrontlightDoubleClick() {
  if (!BoardConfig::isX4Pro() || !SETTINGS.doubleClickPwrLight || !gpio.wasReleased(HalGPIO::BTN_POWER)) {
    return false;
  }

  const unsigned long now = millis();
  if (gpio.getPowerButtonHeldTime() > X4PRO_POWER_CLICK_MAX_HOLD_MS) {
    lastX4ProPowerClickAt = 0;
    return false;
  }

  if (lastX4ProPowerClickAt == 0 || now - lastX4ProPowerClickAt > X4PRO_POWER_DOUBLE_CLICK_MS) {
    lastX4ProPowerClickAt = now;
    return false;
  }

  lastX4ProPowerClickAt = 0;
  toggleFrontlight();
  return true;
}

constexpr char SLEEP_FRAME_FILE[] = "/.crosspoint/sleep_frame.bin";

static void saveSleepFrameBuffer() {
  HalFile file;
  if (!Storage.openFileForWrite("SLP", SLEEP_FRAME_FILE, file)) return;
  file.write(renderer.getFrameBuffer(), renderer.getBufferSize());
  file.close();
}

static bool loadSleepFrameBuffer() {
  HalFile file;
  if (!Storage.openFileForRead("SLP", SLEEP_FRAME_FILE, file)) return false;
  const size_t bufferSize = display.getBufferSize();
  const size_t bytesRead = file.read(display.getFrameBuffer(), bufferSize);
  file.close();
  if (bytesRead != bufferSize) {
    Storage.remove(SLEEP_FRAME_FILE);
    return false;
  }
  Storage.remove(SLEEP_FRAME_FILE);
  return true;
}

// Plugin-event delivery on the way into deep sleep. sleep.enter is delivered
// now — over the live connection, or by bringing WiFi up when a plugin
// subscribes (e.g. fetching a fresh /sleep.bmp so THIS sleep shows it — the
// drain runs before goToSleep() renders the sleep screen). The connect path
// is bounded (join deadline + drain event budget), skipped on low battery,
// and sleep is never blocked on the network: a failed join or delivery just
// sleeps with the previous image and the queued events retry on the next
// drain (at-least-once). The caller's WiFi shutdown tears the radio down
// either way. Deferrable events already queued (reader.exit) ride along in
// the same drain.
static void deliverSleepPluginEvents() {
  // Activity-owned state must be queued before sleep.enter and before this
  // same-sleep drain. The hook is idempotent with ordinary activity teardown.
  activityManager.prepareForSleep();

  // Sleeping straight out of a book is the common flow, but the reader's own
  // reader.exit only fires later, inside goToSleep() — after this drain. Carry
  // the book and progress on sleep.enter itself so a sync handler bound to it
  // pushes current progress on THIS connection, not the next one.
  pluginevents::Var vars[2];
  size_t varCount = 0;
  char percent[8];
  const ScreenshotInfo info = activityManager.getScreenshotInfo();
  if (info.readerType != ScreenshotInfo::ReaderType::None && !APP_STATE.openEpubPath.empty()) {
    snprintf(percent, sizeof(percent), "%d", info.progressPercent);
    vars[varCount++] = {"book", APP_STATE.openEpubPath.c_str()};
    vars[varCount++] = {"percent", percent};
  }
  pluginevents::emit(pluginevents::Event::SleepEnter, vars, varCount);
  if (WiFi.status() == WL_CONNECTED) {
    pluginevents::drain(&renderer);
    return;
  }
  // Any connect-flagged queued event justifies the join, not only
  // sleep.enter: reader.session is queued while reading and delivered on this
  // same sleep, and a progress-sync plugin usually subscribes to it alone.
  if (!pluginevents::wantsConnectAny()) return;
  if (powerManager.getBatteryPercentage() < 20) return;
  const auto cred = WIFI_STORE.findCredential(WIFI_STORE.getLastConnectedSsid());
  if (!cred) return;

  GUI.drawPopup(renderer, tr(STR_LOADING_POPUP));
  WiFi.mode(WIFI_STA);
  WiFi.begin(cred->ssid.c_str(), cred->password.c_str());
  const unsigned long joinDeadline = millis() + 10000;
  while (WiFi.status() != WL_CONNECTED && millis() < joinDeadline) {
    delay(100);
  }
  if (WiFi.status() == WL_CONNECTED) {
    trustedtime::startSync();  // snap the clock floor while the network is up
    pluginevents::drain(&renderer);
  } else {
    LOG_DBG("MAIN", "Sleep-event WiFi join timed out; deferring delivery");
  }
}

// Enter deep sleep mode
void enterDeepSleep(bool fromTimeout = false) {
  HalPowerManager::Lock powerLock;  // Ensure we are at normal CPU frequency for sleep preparation
  APP_STATE.lastSleepFromReader = activityManager.isReaderActivity();
  APP_STATE.flashcardResumePath.clear();

  // Sleep may end in a power-off (battery death, latch); persist the clock
  // floor now so a later cold boot resumes from it.
  trustedtime::note();

  deliverSleepPluginEvents();

  const bool isQuickResumeSleep =
      SETTINGS.sleepScreen == CrossPointSettings::SLEEP_SCREEN_MODE::QUICK_RESUME ||
      (fromTimeout &&
       SETTINGS.quickResumeSleepScreen == CrossPointSettings::QUICK_RESUME_SLEEP_SCREEN::QUICK_RESUME_AFTER_TIMEOUT);
  // Every sleep mode leaves a complete retained frame on the e-ink panel. Keep
  // it visible until the first useful reader or home paint replaces it.
  APP_STATE.showBootScreen = false;

  // Commit to sleeping before goToSleep() runs the outgoing activity's onExit():
  // a WiFi activity would otherwise silentRestart() here and reboot instead.
  deepSleepInProgress = true;
  activityManager.goToSleep(fromTimeout);

  // Persist only after the sleep screen has been rendered. Serializing state
  // while a reader is still alive fragments the heap immediately before the
  // large contiguous allocation required by PNGdec (custom PNG sleep images).
  APP_STATE.saveToFile();

  if (isQuickResumeSleep) {
    saveSleepFrameBuffer();
  } else if (Storage.exists(SLEEP_FRAME_FILE)) {
    // A stale Quick Resume frame must not replace the selected sleep screen during wake.
    Storage.remove(SLEEP_FRAME_FILE);
  }

  // Tear down WiFi so the modem power domain isn't held alive across deep sleep.
  // Wake from deep sleep is effectively a chip reset, so no state needs to survive.
  if (WiFi.getMode() != WIFI_MODE_NULL) {
    WiFi.disconnect(true);
    WiFi.mode(WIFI_OFF);
  }

  halTiltSensor.deepSleep();
  display.deepSleep();
  Storage.prepareForDeepSleep();
  LOG_DBG("MAIN", "Entering deep sleep");

  powerManager.startDeepSleep(gpio);
}

void ensureSdFontLoaded() {
  if (Storage.ready()) {
    sdFontSystem.ensureLoaded(renderer);
  }
}

#if FREEINK_DEVICE_X4PRO
namespace {
bool proRecoveryLoop = false;
bool proFontsReady = false;
}  // namespace
#endif

void setupDisplayAndFonts(bool seamless = false, bool loadReaderResources = true) {
#if !FREEINK_MCU_C3
  // C3 resolves its controller in HalGPIO::begin() before SPI claims the
  // display pins. X4 Pro skips that C3-only path, so probe here before
  // display.begin() selects and initializes its panel driver.
  static bool controllerResolved = false;
  if (!controllerResolved) {
    controllerResolved = true;
    if (freeink::applyXteinkDisplayController()) {
      LOG_DBG("MAIN", "Panel controller: UltraChip UC81xx variant detected");
    }
  }
#endif

  display.begin(seamless);
  renderer.begin();
  renderer.setDarkMode(SETTINGS.darkMode);
  activityManager.begin();
  LOG_DBG("MAIN", "Display initialized");

  // Initialize font decompressor for compressed reader fonts
  const bool fontsReady = fontDecompressor.init();
#if FREEINK_DEVICE_X4PRO
  proFontsReady = fontsReady;
#endif
  if (!fontsReady) {
    LOG_ERR("MAIN", "Font decompressor init failed");
  }
  fontCacheManager.setFontDecompressor(&fontDecompressor);
  renderer.setFontCacheManager(&fontCacheManager);
  renderer.insertFont(BOOKERLY_14_FONT_ID, bookerly14FontFamily);
#ifndef OMIT_FONTS
  renderer.insertFont(BOOKERLY_10_FONT_ID, bookerly10FontFamily);
  renderer.insertFont(BOOKERLY_12_FONT_ID, bookerly12FontFamily);
  renderer.insertFont(BOOKERLY_16_FONT_ID, bookerly16FontFamily);
  renderer.insertFont(BOOKERLY_18_FONT_ID, bookerly18FontFamily);

  renderer.insertFont(NOTOSANS_10_FONT_ID, notosans10FontFamily);
  renderer.insertFont(NOTOSANS_12_FONT_ID, notosans12FontFamily);
  renderer.insertFont(NOTOSANS_14_FONT_ID, notosans14FontFamily);
  renderer.insertFont(NOTOSANS_16_FONT_ID, notosans16FontFamily);
  renderer.insertFont(NOTOSANS_18_FONT_ID, notosans18FontFamily);
#endif  // OMIT_FONTS
  refreshUiFontsForCurrentLanguage();

#if FREEINK_DEVICE_X4PRO
  // The rescue picker must work even when SD fonts or their catalog are bad.
  if (ProBoot::safeMode() || ProBoot::checking()) return;
#endif
  // Register the resolver even on a network boot, so restoring the selected
  // font afterward works without another reboot. Defer its SD data until then.
  if (Storage.ready()) {
    sdFontSystem.begin(renderer, loadReaderResources);
  }

  LOG_DBG("MAIN", "Fonts setup");
}

void setup() {
  BoardConfig::holdPowerRails();

#ifdef ENABLE_SERIAL_LOG
#ifdef CROSSPOINT_WAIT_FOR_USB_SERIAL
  // Development builds preserve reliable early CDC logs; release builds let
  // enumeration proceed asynchronously so users do not pay this startup cost.
  delay(250);
#endif
  Serial.begin(115200);
#if LOG_SERIAL_HAS_TX_TIMEOUT
  logSerial.setTxTimeoutMs(1);  // This is a load-bearing 1. Do not modify.
#endif
#endif

#if FREEINK_DEVICE_X4PRO
  ProBoot::begin();
#endif
  HalSystem::begin();
  // checkPanic() clears the watchdog capture marker after a successful SD
  // dump, so retain the boot classification for the later activity route.
  const bool rebootedFromPanic = HalSystem::isRebootFromPanic();

  // Read-and-clear so a panic later in setup() doesn't loop into silent reboot.
  // Bound the target range too — RTC_NOINIT memory is uninitialized on cold boot.
#if FREEINK_DEVICE_X4PRO
  const bool isSilentReboot = !ProBoot::checking() && !ProBoot::safeMode() && silentRebootMagic == SILENT_REBOOT_MAGIC;
#else
  const bool isSilentReboot = (silentRebootMagic == SILENT_REBOOT_MAGIC);
#endif
  const uint32_t snapshotTarget =
      (isSilentReboot && silentRebootTarget <= SILENT_REBOOT_TARGET_MAX) ? silentRebootTarget : 0;
  const bool silentRebootLightOn = isSilentReboot && (silentRebootPayload & SILENT_REBOOT_LIGHT_ON) != 0;
  KOReaderRecoveryRequest koReaderRecoveryRequest{};
  const bool hasKOReaderRecoveryRequest = KOReaderRecovery::consume(
      koReaderRebootRecord, isSilentReboot && snapshotTarget == SILENT_REBOOT_TARGET_KOREADER, koReaderRecoveryRequest);
  silentRebootMagic = 0;
  silentRebootTarget = 0;
  silentRebootPayload = 0;

  gpio.begin();
  powerManager.begin();

#if !FREEINK_DEVICE_X4PRO
  esp_ota_mark_app_valid_cancel_rollback();
#endif

  const auto wakeupReason = gpio.getWakeupReason();
  // Sample the wake hold now — a click wake is released within milliseconds of
  // boot — but defer the sleep-or-boot decision until SETTINGS is loaded below:
  // click-to-wake is a setting, and an X4 battery power-off cuts all power, so
  // only SD state survives to the next boot.
  const bool wakeHoldVerified = wakeupReason != HalGPIO::WakeupReason::PowerButton ||
#if FREEINK_DEVICE_X4PRO
                                ProBoot::checking() || ProBoot::safeMode() ||
#endif
                                gpio.verifyPowerButtonWakeup();

  // X4 Pro and X4 Classic both map BTN_UP to GPIO0 — an ESP32-S3 boot strap — so
  // gate recovery on the non-strap Down key (GPIO7) to avoid a stuck-in-recovery loop.
  const auto recoveryButton = (BoardConfig::isX4Pro() || BoardConfig::isX4Classic()) ? MappedInputManager::Button::Down
                                                                                     : MappedInputManager::Button::Up;
  const bool recoveryFirmwareMode = wakeupReason == HalGPIO::WakeupReason::PowerButton && !BoardConfig::isPaperMono() &&
                                    mappedInputManager.isPressed(recoveryButton);

#if FREEINK_DEVICE_X4PRO
  // Keep the recovery path independent of profiles, plugins, cached books
  // and the heavy normal startup. Never write a second image during a trial.
  bool mounted = ProBoot::mountedEarly() || Storage.begin();
#ifdef SIMULATOR
  if (ProBoot::fault("sd")) mounted = false;
#endif
  if (!mounted || !Storage.ready()) {
    ProBoot::fail("SD mount");
    setupDisplayAndFonts(false, false);
    activityManager.goToFullScreenMessage(tr(STR_FEED_SD_ERROR), EpdFontFamily::BOLD);
    proRecoveryLoop = true;
    return;
  }
  bool touchReady = gpio.hasTouch();
#ifdef SIMULATOR
  if (ProBoot::fault("touch")) touchReady = false;
#endif
  if (ProBoot::checking() && (recoveryFirmwareMode || !touchReady)) ProBoot::fail("touch or recovery");
  if (recoveryFirmwareMode) ProBoot::enterRecovery();
  if (ProBoot::checking() && !ProBoot::safeMode()) {
    // A mounted flag alone does not demonstrate that the SD root can be read.
    auto root = Storage.open("/");
    bool readable = root && root.isDirectory();
    if (root) root.close();
#ifdef SIMULATOR
    if (ProBoot::fault("root")) readable = false;
#endif
    if (!readable) ProBoot::fail("SD root");
  }
  if (ProBoot::safeMode()) {
    LOG_INF("PRO", "Safe mode, skipping normal boot");
    UITheme::getInstance().reload();
    ButtonNavigator::setMappedInputManager(mappedInputManager);
    setupDisplayAndFonts(false, false);
    if (ProBoot::updatesLocked()) {
      activityManager.goToFullScreenMessage(tr(STR_UPDATE_FAILED), EpdFontFamily::BOLD);
    } else {
      activityManager.replaceActivity(std::make_unique<SdFirmwareUpdateActivity>(renderer, mappedInputManager, true));
    }
    proRecoveryLoop = true;
    return;
  }

  // Probe built-in resources before opening private app data. Keep the
  // actual Home render as a separate mandatory check before confirmation.
  if (ProBoot::checking()) {
    setupDisplayAndFonts(false, false);
    bool ready = proFontsReady && renderer.hasFrameBuffer() && renderer.getScreenWidth() == 480 &&
                 renderer.getScreenHeight() == 800;
#ifdef SIMULATOR
    ready = ready && !ProBoot::fault("framebuffer");
#endif
    if (ready) {
      renderer.clearScreen();
      renderer.drawCenteredText(UI_10_FONT_ID, 380, tr(STR_VALIDATING_FIRMWARE));
      renderer.displayBuffer(HalDisplay::HALF_REFRESH);
#ifdef SIMULATOR
      ready = !ProBoot::fault("busy");
#else
      const auto controller = display.getController();
      const bool supported = controller == HalDisplay::Controller::SSD1677 ||
                             controller == HalDisplay::Controller::UC8179 ||
                             controller == HalDisplay::Controller::UC8279;
      ready = supported && digitalRead(BoardConfig::ACTIVE.display.busy) ==
                               (controller == HalDisplay::Controller::SSD1677 ? LOW : HIGH);
#endif
    }
    if (!ready) {
      ProBoot::fail("diagnostic display");
      proRecoveryLoop = true;
      return;
    }
    LOG_INF("PRO", "Built-in display and SD diagnostic passed");
  }
#endif

  halTiltSensor.begin();
  halClock.begin();

  // Disable Arduino core's NVS auto-persist of Wi-Fi credentials. WifiSelectionActivity
  // always scans first and uses WifiCredentialStore (SD card JSON) as the source of
  // truth; the SDK's hidden nvs.net80211 copy must not auto-reconnect behind the user.
  WiFi.persistent(false);
  WiFi.mode(WIFI_OFF);

#if FREEINK_DEVICE_X4 || FREEINK_DEVICE_X3
  LOG_INF("MAIN", "Hardware detect: %s", gpio.deviceIsX3() ? "X3" : "X4");
#else
  LOG_INF("MAIN", "Device: %s", BoardConfig::ACTIVE.name);
#endif

  // SD Card Initialization
  // We need 6 open files concurrently when parsing a new chapter
#if !FREEINK_DEVICE_X4PRO
  if (!Storage.begin()) {
    LOG_ERR("MAIN", "SD card initialization failed");
    setupDisplayAndFonts(isSilentReboot);
    activityManager.goToFullScreenMessage("SD card error", EpdFontFamily::BOLD);
    return;
  }
#endif
  // Stamp all SdFat creates/syncs with RTC time when available, else last Sync Day.
  TimeUtils::registerSdFatDateTimeCallback();

  HalSystem::checkPanic();
  BootRecovery::initialize();

  const auto logSkip = [](const char* message) { CPR_VCODEX_LOG_EVENT("BOOT", message); };

  // Touch boards default the reader menu to the toolbar overlay instead of the
  // full-screen list. Seeded before the load: the loader falls back to the
  // in-memory value only when the file carries no readerMenuStyle key, so a
  // user's saved choice (either style) still wins.
  if (gpio.hasTouch()) {
    SETTINGS.readerMenuStyle = CrossPointSettings::READER_MENU_TOOLBAR;
  }

  bool canPersistLanguageMigration = false;
  if (BootRecovery::shouldSkipSettings()) {
    logSkip("Skipping settings load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::Settings);
    const bool settingsLoaded = SETTINGS.loadFromFile();
    // A failed read of an existing store must not be replaced with defaults
    // merely because the language migration needs to save its ISO code.
    canPersistLanguageMigration = settingsLoaded || (!Storage.exists("/.crosspoint/settings.json") &&
                                                     !Storage.exists("/.crosspoint/settings.json.tmp") &&
                                                     !Storage.exists("/.crosspoint/settings.bin"));
  }

  if (BootRecovery::shouldSkipLanguage()) {
    logSkip("Skipping language load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::Language);
    if (SETTINGS.language < getLanguageCount()) {
      I18N.setLanguage(static_cast<Language>(SETTINGS.language));
    } else {
      I18N.loadSettings();
      SETTINGS.language = static_cast<uint8_t>(I18N.getLanguage());
      // Keep the legacy file intact. JSON's atomic save is the single source
      // of truth from now on, including an explicitly selected English.
      if (canPersistLanguageMigration && !SETTINGS.saveToFile()) {
        LOG_ERR("I18N", "Failed to persist language migration");
      }
    }
  }

  bool koReaderCredentialsLoaded = false;
  if (BootRecovery::shouldSkipKOReader()) {
    logSkip("Skipping KOReader credential load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::KOReader);
    koReaderCredentialsLoaded = KOREADER_STORE.loadFromFile();
  }

  if (BootRecovery::shouldSkipOPDS()) {
    logSkip("Skipping OPDS store load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::OPDS);
    OPDS_STORE.loadFromFile();
  }

  BootRecovery::enterStage(BootRecovery::BootStage::UiTheme);
  UITheme::getInstance().reload();
  ButtonNavigator::setMappedInputManager(mappedInputManager);
  pluginevents::refreshSubscriptions();
  // Restore the monotonic clock floor before anything reads time() (event
  // timestamps, loan-expiry checks).
  trustedtime::init();

  // Brightness and warmth are always restored. A normal wake starts with the
  // light off unless Restore Light on Wake is enabled; silent maintenance
  // reboots replay the live state captured at restart, so they neither go dark
  // nor light up against the user's wake preference.
  const bool restoreLightOn =
      isSilentReboot ? silentRebootLightOn : (SETTINGS.frontlightOn != 0 && SETTINGS.frontlightRestoreOnWake != 0);
  Frontlight.begin(SETTINGS.frontlightBrightness, SETTINGS.frontlightWarmth, restoreLightOn);

  switch (wakeupReason) {
    case HalGPIO::WakeupReason::PowerButton:
      // With Short Power Button Press = Sleep, a single click wakes on any
      // device; otherwise the button must still be held (ghost-wake debounce).
      if (!wakeHoldVerified && SETTINGS.shortPwrBtn != CrossPointSettings::SHORT_PWRBTN::SLEEP) {
        LOG_DBG("MAIN", "Power-button wake not held through verification, sleeping");
        Storage.prepareForDeepSleep();
        powerManager.startDeepSleep(gpio);
      }
      wakePowerReleasePending = true;
      break;
    case HalGPIO::WakeupReason::AfterUSBPower:
      // Most devices return to sleep after a USB-powered cold boot.
      LOG_DBG("MAIN", "Wakeup reason: After USB Power");
#if FREEINK_DEVICE_X4PRO || FREEINK_DEVICE_X4CLASSIC || FREEINK_DEVICE_PAPERMONO || FREEINK_DEVICE_EEGO_A4 || \
    FREEINK_DEVICE_METALIO_EINK4
      // X4 Pro must stay awake so USB Serial/JTAG remains available after leaving
      // USB Drive and reconnecting the cable. Paper Mono has no armable GPIO wake
      // (its button is behind the PMIC). Metalio also needs native USB available
      // after a USB-powered boot. EEGO A4's post-flash reset reads as
      // POWERON (native-USB), so a flash would otherwise be misclassified as a
      // USB-power cold boot and sleep. Sleeping any of these here would strand
      // the device in a USB-replug boot loop (or sleep right after a flash).
      break;
#else
      Storage.prepareForDeepSleep();
      powerManager.startDeepSleep(gpio);
      break;
#endif
    case HalGPIO::WakeupReason::AfterFlash:
      // After flashing, just proceed to boot
    case HalGPIO::WakeupReason::Other:
    default:
      break;
  }

  if (recoveryFirmwareMode) {
    LOG_INF("MAIN", "Recovery firmware mode (%s + POWER held at boot)",
            (BoardConfig::isX4Pro() || BoardConfig::isX4Classic()) ? "DOWN" : "UP");
  }

  LOG_DBG("MAIN", "Starting CrossPoint version %s", CROSSPOINT_VERSION);

  gpio.update();
  const bool manualSafeBoot = gpio.isPressed(HalGPIO::BTN_BACK);
  if (manualSafeBoot) {
    CPR_VCODEX_LOG_EVENT("BOOT", "Manual safe boot requested by holding Back during boot");
  }

  const bool skipStateLoad = manualSafeBoot || BootRecovery::shouldSkipState();
  const bool skipReadingStatsLoad = manualSafeBoot || BootRecovery::shouldSkipReadingStats();
  const bool skipRecentBooksLoad = manualSafeBoot || BootRecovery::shouldSkipRecentBooks();
  const bool skipFavoritesLoad = manualSafeBoot || BootRecovery::shouldSkipFavorites();
  const bool skipFlashcardsLoad = manualSafeBoot || BootRecovery::shouldSkipFlashcards();
  const bool skipAchievementsLoad = manualSafeBoot || BootRecovery::shouldSkipAchievements();
  const bool forceHomeBoot = manualSafeBoot || BootRecovery::shouldForceHome();
  const bool otaBoot = isSilentReboot && snapshotTarget == SILENT_REBOOT_TARGET_OTA && !forceHomeBoot &&
                       !recoveryFirmwareMode && !rebootedFromPanic;

  // App state is needed before the boot-presentation decision (showBootScreen).
  bool appStateLoaded = false;
  if (skipStateLoad) {
    logSkip("Skipping app state load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::State);
    appStateLoaded = APP_STATE.loadFromFile();
  }
  const bool validManualSyncRecovery = appStateLoaded && KOReaderSyncRecovery::canResume(APP_STATE.koReaderSyncSession);
  const KOReaderProfile* koReaderRecoveryProfile = hasKOReaderRecoveryRequest && koReaderCredentialsLoaded
                                                       ? validatedKOReaderRecoveryProfile(koReaderRecoveryRequest)
                                                       : nullptr;
  const bool koReaderRecoveryBoot =
      koReaderRecoveryProfile && supportsKOReaderRecovery() && !forceHomeBoot && !recoveryFirmwareMode &&
      !rebootedFromPanic &&
      (koReaderRecoveryRequest.operation != KOReaderRecoveryOperation::ManualSync || validManualSyncRecovery);
  const bool isSleepWake = wakeupReason == HalGPIO::WakeupReason::PowerButton;
  const bool isPersistedSleepWake = isSleepWake && !skipStateLoad && !APP_STATE.showBootScreen;
  // Consume before opening the deck: a failed restore or a later reboot must
  // not keep re-entering flashcards. Recovery, Back and crash routing still win.
  std::string flashcardResumePath;
  if (isPersistedSleepWake && !skipFlashcardsLoad) flashcardResumePath = APP_STATE.flashcardResumePath;
  if (!APP_STATE.flashcardResumePath.empty()
#if FREEINK_DEVICE_X4PRO
      && !ProBoot::checking()
#endif
  ) {
    APP_STATE.flashcardResumePath.clear();
    APP_STATE.saveToFile();
  }

  // Resolve the single boot-presentation decision. Skipping the splash also
  // skips the panel-clearing pass and the X3 initial-full-sync arming (see
  // HalDisplay::begin), so the first paint is FAST_REFRESH (~500ms) over the
  // retained frame and input dispatches against a visible UI.
  // Only a verified deep-sleep wake may use the one-shot persisted flag.
  // Otherwise a stale flag could suppress the splash on a cold boot.
  const BootResume resume = isSilentReboot         ? BootResume::Silent
                            : isPersistedSleepWake ? BootResume::SplashlessWake
                                                   : BootResume::Splash;
  bool allowFastInitialReaderRefresh = false;
  bool needsWakeRefresh = false;

  BootRecovery::enterStage(BootRecovery::BootStage::DisplayAndFonts);
  // Fresh network boots need UI fonts but no SD reader fonts. Normal exits
  // restore reader resources or restart Home.
#if FREEINK_DEVICE_X4PRO
  if (ProBoot::checking()) {
    renderer.setDarkMode(SETTINGS.darkMode);
    refreshUiFontsForCurrentLanguage();
  } else
#endif
  {
    setupDisplayAndFonts(resume != BootResume::Splash, !otaBoot && !koReaderRecoveryBoot);
  }

  // Firmware-side equivalent of FreeInk SDK 6644bf2: a sunlight-fading
  // refresh powers the X4 panel down afterwards, but its first paint after a
  // splashless wake still needs a non-differential waveform to replace the
  // retained sleep image. The next displayBuffer consumes this one-shot; if a
  // loading icon is drawn below, that HALF refresh consumes it harmlessly.
  if (resume == BootResume::SplashlessWake && gpio.deviceIsX4()) {
    renderer.requestNextRefresh(HalDisplay::HALF_REFRESH);
  }

  switch (resume) {
    case BootResume::Silent:
      // Splash skipped: the routing block below picks the target activity; the
      // panel keeps showing the pre-reboot popup until that first paint lands.
      break;
    case BootResume::SplashlessWake:
      // One-shot flag: re-arm the splash for the next ordinary boot. Save
      // before any painting so a hang in the blocking paint path can't strand
      // us in a splashless-with-no-frame loop on the next boot.
      APP_STATE.showBootScreen = true;
      APP_STATE.saveToFile();
      if (Storage.exists(SLEEP_FRAME_FILE) && loadSleepFrameBuffer()) {
        if (gpio.deviceIsX3()) {
          // begin() clears the X3 controller RAM, so restore the saved frame as
          // the baseline for the first reader paint without refreshing the panel.
          renderer.cleanupGrayscaleWithFrameBuffer();
          allowFastInitialReaderRefresh = true;
        }
      } else {
        // Clean the retained sleep image as part of the first Home paint.
        needsWakeRefresh = true;
      }
      break;
    case BootResume::Splash:
      activityManager.goToBoot();
      break;
  }

  if (skipReadingStatsLoad) {
    logSkip("Skipping reading stats load due to recovery mode");
    READING_STATS.markLoadSkippedForRecovery();
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::ReadingStats);
    if (READING_STATS.loadFromFile()) {
      READING_STATS.createDueAutoBackup();
    }
  }

  if (skipRecentBooksLoad) {
    logSkip("Skipping recent books load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::RecentBooks);
    RECENT_BOOKS.loadFromFile();
  }

  if (skipFavoritesLoad) {
    logSkip("Skipping favorites load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::Favorites);
    FAVORITES.loadFromFile();
  }

  if (skipFlashcardsLoad) {
    logSkip("Skipping flashcards load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::Flashcards);
    FLASHCARDS.loadFromFile();
  }

  if (skipAchievementsLoad) {
    logSkip("Skipping achievements load due to recovery mode");
  } else {
    BootRecovery::enterStage(BootRecovery::BootStage::Achievements);
    ACHIEVEMENTS.loadFromFile();
  }

  if (halClock.isAvailable() && SETTINGS.clockHasBeenSynced) {
    TimeUtils::applySystemClockFromRtc(true);
  }

  const bool countUsefulStart = !isSilentReboot && !forceHomeBoot &&
                                wakeupReason != HalGPIO::WakeupReason::AfterUSBPower &&
                                wakeupReason != HalGPIO::WakeupReason::AfterFlash;
  const uint8_t syncDayReminderThreshold = SETTINGS.getEffectiveSyncDayReminderStartThreshold();
  BootRecovery::enterStage(BootRecovery::BootStage::RouteDecision);

  // Output polarity is resolved per render by ActivityManager (night mode
  // inverts only the reading surfaces), so nothing to restore here.

#if FREEINK_DEVICE_X4PRO
  if (ProBoot::checking()) {
    activityManager.goHome();
  } else
#endif
      if (recoveryFirmwareMode) {
    // Skip normal home/reader routing and keep recovery self-contained: Back
    // cannot escape the firmware picker while recoveryMode is true.
    activityManager.replaceActivity(
        std::make_unique<SdFirmwareUpdateActivity>(renderer, mappedInputManager, /*recoveryMode=*/true));
  } else if (rebootedFromPanic && !forceHomeBoot) {
    // If we rebooted from a panic, go to crash report screen to show the panic info
    activityManager.goToCrashReport();
  } else if (otaBoot) {
    activityManager.replaceActivity(std::make_unique<OtaUpdateActivity>(renderer, mappedInputManager));
  } else if (koReaderRecoveryBoot) {
    if (koReaderRecoveryRequest.operation == KOReaderRecoveryOperation::ManualSync) {
      auto activity = KOReaderSyncActivity::resumeAfterMemoryRecovery(renderer, mappedInputManager);
      if (activity)
        activityManager.replaceActivity(std::move(activity));
      else
        activityManager.goHome();
    } else {
      const auto mode = koReaderRecoveryRequest.operation == KOReaderRecoveryOperation::Register
                            ? KOReaderAuthActivity::Mode::SIGN_UP
                            : KOReaderAuthActivity::Mode::AUTHENTICATE;
      auto activity = makeUniqueNoThrow<KOReaderAuthActivity>(
          renderer, mappedInputManager, mode, *koReaderRecoveryProfile, koReaderRecoveryRequest.profileIndex, true);
      if (activity)
        activityManager.replaceActivity(std::move(activity));
      else
        activityManager.goHome();
    }
  } else if (resume == BootResume::Silent && snapshotTarget == SILENT_REBOOT_TARGET_READER &&
             !APP_STATE.openEpubPath.empty()) {
    activityManager.goToReader(APP_STATE.openEpubPath);
  } else if (resume == BootResume::Silent && snapshotTarget == SILENT_REBOOT_TARGET_JOIN_NETWORK) {
    // Rebooted on the way *into* File Transfer > Join Network for a fresh heap;
    // resume that flow directly instead of landing on home.
    activityManager.goToJoinNetwork();
  } else if (resume == BootResume::Silent && snapshotTarget == SILENT_REBOOT_TARGET_SETTINGS) {
    // Back out of the WiFi rows and the user is where they left off, not on Home.
    activityManager.goToSettings();
  } else if (resume == BootResume::Silent) {
    // target == home (or reader with no open book): land on home — don't fall
    // through to the sleep-wake "resume reader" logic, which fires on stale
    // openEpubPath + lastSleepFromReader from a prior session.
    activityManager.goHome();
  } else if (!forceHomeBoot && !flashcardResumePath.empty() &&
             !mappedInputManager.isPressed(MappedInputManager::Button::Back)) {
    if (countUsefulStart) {
      APP_STATE.recordUsefulStart(syncDayReminderThreshold);
      APP_STATE.saveToFile();
    }
    auto flashcards =
        makeUniqueNoThrow<FlashcardsAppActivity>(renderer, mappedInputManager, std::move(flashcardResumePath));
    if (flashcards) {
      activityManager.replaceActivity(std::move(flashcards));
    } else {
      LOG_ERR("MAIN", "OOM: flashcard wake activity");
      activityManager.goHome(HomeMenuItem::NONE, needsWakeRefresh);
    }
  } else {
    // Boot to home screen if no book is open, last sleep was not from reader, back button is held, or reader activity
    // crashed (indicated by readerActivityLoadCount > 0)
    const bool bootToHome = forceHomeBoot || APP_STATE.openEpubPath.empty() || !APP_STATE.lastSleepFromReader ||
                            mappedInputManager.isPressed(MappedInputManager::Button::Back) ||
                            APP_STATE.readerActivityLoadCount > 0;

    if (bootToHome) {
      if (countUsefulStart) {
        APP_STATE.recordUsefulStart(syncDayReminderThreshold);
        APP_STATE.saveToFile();
      }
      activityManager.goHome(HomeMenuItem::NONE, needsWakeRefresh);
    } else {
      // Clear app state to avoid getting into a boot loop if the epub doesn't load
      const auto path = APP_STATE.openEpubPath;
      APP_STATE.openEpubPath = "";
      APP_STATE.readerActivityLoadCount++;
      if (countUsefulStart) {
        APP_STATE.recordUsefulStart(syncDayReminderThreshold);
      }
      APP_STATE.saveToFile();
      activityManager.goToReader(path, allowFastInitialReaderRefresh);
    }
  }

#if FREEINK_DEVICE_X4PRO
  if (ProBoot::checking()) {
    // Drain the pending splash -> Home transition, then wait for the real
    // render task. A splash alone must never pass the first-boot check.
    activityManager.loop();
    activityManager.requestUpdateAndWait();
    bool ready = gpio.hasTouch();
    {
      // Home can immediately queue another cover render. Sample BUSY only
      // between renders, after the panel driver has returned.
      RenderLock lock;
      ready = ready && renderer.hasFrameBuffer();
#ifdef SIMULATOR
      ready = ready && !ProBoot::fault("display") && !ProBoot::fault("rollback") && !ProBoot::fault("no-backup");
#else
      const auto controller = display.getController();
      const int idleLevel = controller == HalDisplay::Controller::SSD1677 ? LOW : HIGH;
      ready = ready && digitalRead(BoardConfig::ACTIVE.display.busy) == idleLevel;
#endif
    }
    ProBoot::finish(ready);
    if (ProBoot::safeMode()) {
      activityManager.goToFullScreenMessage(tr(STR_UPDATE_FAILED), EpdFontFamily::BOLD);
      proRecoveryLoop = true;
      return;
    }
    {
      RenderLock lock;
      sdFontSystem.begin(renderer, true);
    }
  }
#endif
  BootRecovery::markBootCompleted();

  if (resume == BootResume::Silent) {
    // Block until the first paint physically completes. refreshDisplay()
    // waits on the panel BUSY pin so when this returns the user can see the
    // new activity. Without the wait, an edge captured by gpio.update()
    // during boot dispatches against an invisible Home and the default
    // selectorIndex=0 opens the most-recent book.
    activityManager.requestUpdateAndWait();
    // Absorb any button held at this point into currentState as a non-edge:
    // two gpio.update() calls separated by > InputManager's 5ms debounce
    // transition the held bit through lastDebounceTime into currentState
    // without setting pressedEvents, so the first loop()'s own gpio.update()
    // sees state == currentState and emits nothing.
    gpio.update();
    delay(10);
    gpio.update();
  }

  allowSleepAt = millis() + 2000;
}

void loop() {
  static unsigned long maxLoopDuration = 0;
  const unsigned long loopStartTime = millis();
#ifdef ENABLE_SERIAL_LOG
  static unsigned long lastMemPrint = 0;
#endif

  gpio.setSharedConfirmPowerShortPressEmitsPower(SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::SLEEP);
  mappedInputManager.update();

#if FREEINK_DEVICE_X4PRO
  if (proRecoveryLoop) {
    activityManager.loop();
    delay(10);
    return;
  }
#endif
  if (activityManager.requiresExclusiveStorageLoop()) {
    // USB Drive handed the raw SD card to the host. Do not run screenshots,
    // sleep, shortcuts, or normal navigation while its filesystem is detached.
    activityManager.loop();
    if (activityManager.preventAutoSleep()) {
      powerManager.setPowerSaving(false);
      delay(10);
    } else {
      // No host is active, so a slower loop is safe. The activity itself times
      // out the raw-storage handoff rather than entering deep sleep detached.
      powerManager.setPowerSaving(true);
      delay(50);
    }
    return;
  }

  halTiltSensor.update(SETTINGS.tiltPageTurn, SETTINGS.orientation, activityManager.isReaderActivity());

  // Check a live RTC/NTP clock only. The saved Sync Day date is not a clock.
  static ReaderSchedule schedule;
  static unsigned long checkedAt = 0;
  if (!checkedAt || millis() - checkedAt >= 1000) {
    checkedAt = millis();
    const time_t now = SETTINGS.nightSchedule ? TimeUtils::getCurrentValidTimestamp() : 0;
    struct tm local{};
    const int hour = now && localtime_r(&now, &local) ? local.tm_hour : -1;
    bool changed = false;
    {
      RenderLock lock(RenderLock::Mode::Try);
      if (lock.ownsLock() &&
          schedule.update(SETTINGS.nightSchedule, SETTINGS.nightStart, SETTINGS.nightEnd, hour, SETTINGS.darkMode)) {
        renderer.setDarkMode(SETTINGS.darkMode);
        renderer.requestNextFullRefresh();
        changed = true;
      }
    }
    if (changed) activityManager.requestUpdate();
  }

  // Under the render lock, so a step never overlaps the themes' gauge reads.
  static bool gaugeCapacityPending = true;
  if (gaugeCapacityPending) {
    RenderLock lock(RenderLock::Mode::Try);
    if (lock.ownsLock()) gaugeCapacityPending = BatteryMonitor::loadDesignCapacity();
  }

  renderer.setFadingFix(SETTINGS.fadingFix);
  renderer.setDarkMode(SETTINGS.darkMode);
  renderer.setTextDarkness(SETTINGS.textDarkness);

#ifdef ENABLE_SERIAL_LOG
  if (Serial && millis() - lastMemPrint >= 10000) {
#if defined(BOARD_HAS_PSRAM)
    LOG_INF("MEM", "Free: %d bytes, Total: %d bytes, Min Free: %d bytes, MaxAlloc: %d bytes, PSRAM free: %u bytes",
            ESP.getFreeHeap(), ESP.getHeapSize(), ESP.getMinFreeHeap(), ESP.getMaxAllocHeap(),
            static_cast<unsigned>(ESP.getFreePsram()));
#else
    LOG_INF("MEM", "Free: %d bytes, Total: %d bytes, Min Free: %d bytes, MaxAlloc: %d bytes", ESP.getFreeHeap(),
            ESP.getHeapSize(), ESP.getMinFreeHeap(), ESP.getMaxAllocHeap());
#endif
    lastMemPrint = millis();
  }

  // Handle incoming serial commands,
  // nb: we use logSerial from logging to avoid deprecation warnings
  if (logSerial.available() > 0) {
    String line = logSerial.readStringUntil('\n');
    if (line.startsWith("CMD:")) {
      String cmd = line.substring(4);
      cmd.trim();
      if (cmd == "SCREENSHOT") {
        const uint32_t bufferSize = display.getBufferSize();
        logSerial.printf("SCREENSHOT_START:%d\n", bufferSize);
        uint8_t* buf = display.getFrameBuffer();
        logSerial.write(buf, bufferSize);
        logSerial.printf("SCREENSHOT_END\n");
      }
    }
  }
#endif

  // Check for any user activity (button press or release) or active background work
  static unsigned long lastActivityTime = millis();
  if (gpio.wasAnyPressed() || gpio.wasAnyReleased() || gpio.wasTouchActivity() || halTiltSensor.hadActivity() ||
      activityManager.preventAutoSleep()) {
    lastActivityTime = millis();         // Reset inactivity timer
    powerManager.setPowerSaving(false);  // Restore normal CPU frequency on user activity
  }

  // Let wake continue as soon as its hold has been verified. The release can
  // arrive after setup, so consume that one input frame rather than making it
  // a page turn, refresh, or other short power-button action.
  if (wakePowerReleasePending && !gpio.isPressed(HalGPIO::BTN_POWER)) {
    wakePowerReleasePending = false;
    return;
  }

  // A shortcut fires once per physical hold. Consume its release globally,
  // before double-click tracking or any configured short-power action.
  static bool powerShortcutHeld = false;
  if (powerShortcutHeld) {
    if (!gpio.isPressed(HalGPIO::BTN_POWER)) powerShortcutHeld = false;
    return;
  }

  static bool screenshotButtonsReleased = true;
  static bool screenshotComboActive = false;
  if (gpio.isPressed(HalGPIO::BTN_POWER) && gpio.isPressed(HalGPIO::BTN_DOWN)) {
    screenshotComboActive = true;
    if (screenshotButtonsReleased) {
      screenshotButtonsReleased = false;
      {
        RenderLock lock;
        ScreenshotUtil::takeScreenshot(renderer);
      }
    }
    return;
  }
  if (screenshotComboActive) {
    if (gpio.isPressed(HalGPIO::BTN_POWER)) return;
    if (gpio.wasReleased(HalGPIO::BTN_POWER)) {
      screenshotButtonsReleased = true;
      screenshotComboActive = false;
      return;
    }
    screenshotButtonsReleased = true;
    screenshotComboActive = false;
  }

  const bool x4ProDoubleClickPwrLight = BoardConfig::isX4Pro() && SETTINGS.doubleClickPwrLight;
  const bool powerStatsShortcut = SETTINGS.longPwrBtn == CrossPointSettings::LONG_PWR_READING_STATS;
#if FREEINK_CAP_TOUCH
  // Resolve both clicks before dispatching any short action. In particular,
  // the first release must not turn a page or refresh underneath the light.
  mappedInputManager.setPowerClickFrame(false);
  if (x4ProDoubleClickPwrLight) {
    if (handleX4ProFrontlightDoubleClick()) return;
    const bool held = gpio.isPressed(HalGPIO::BTN_POWER);
    const auto duration = gpio.getPowerButtonHeldTime();
    if (held && duration > X4PRO_POWER_CLICK_MAX_HOLD_MS) lastX4ProPowerClickAt = 0;
    const bool single =
        !held && lastX4ProPowerClickAt != 0 && millis() - lastX4ProPowerClickAt > X4PRO_POWER_DOUBLE_CLICK_MS;
    if (single) {
      lastX4ProPowerClickAt = 0;
      if (SETTINGS.shortPwrBtn == CrossPointSettings::SLEEP) {
        enterDeepSleep();
        return;
      }
    }
    // A longer release can be a short action but never a double click.
    const bool direct = gpio.wasReleased(HalGPIO::BTN_POWER) && duration > X4PRO_POWER_CLICK_MAX_HOLD_MS &&
                        duration <= SETTINGS.getPowerButtonDuration();
    mappedInputManager.setPowerClickFrame(single || direct);
  } else {
    lastX4ProPowerClickAt = 0;
  }
#endif

  const unsigned long sleepTimeoutMs = SETTINGS.getSleepTimeoutMs();
  if (sleepTimeoutMs > 0 && millis() - lastActivityTime >= sleepTimeoutMs) {
    LOG_DBG("SLP", "Auto-sleep triggered after %lu ms of inactivity", sleepTimeoutMs);
    enterDeepSleep(true);
    // This should never be hit as `enterDeepSleep` calls esp_deep_sleep_start
    return;
  }

  // A hold that woke the device must be released before it can count as a new
  // in-app long press. Otherwise a user who keeps holding after wake would put
  // the device straight back to sleep once allowSleepAt expires.
  static bool powerReleasedSinceWake = false;
  if (!gpio.isPressed(HalGPIO::BTN_POWER)) powerReleasedSinceWake = true;

  // On X4 Pro with SLEEP, a press still within the click window is a
  // double-click candidate — let it be released and evaluated above instead
  // of sleeping on button-down.
  const bool x4ProAwaitingClickWindow = x4ProDoubleClickPwrLight &&
                                        SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::SLEEP &&
                                        gpio.getPowerButtonHeldTime() <= X4PRO_POWER_CLICK_MAX_HOLD_MS;

  if (!x4ProAwaitingClickWindow && powerReleasedSinceWake && millis() >= allowSleepAt &&
      (gpio.isPressed(HalGPIO::BTN_POWER) || (powerStatsShortcut && gpio.wasReleased(HalGPIO::BTN_POWER))) &&
      gpio.getPowerButtonHeldTime() > SETTINGS.getPowerButtonDuration()) {
    // If the screenshot combination is potentially being pressed, don't sleep
    if (gpio.isPressed(HalGPIO::BTN_DOWN)) {
      return;
    }
    if (powerStatsShortcut) {
      powerShortcutHeld = gpio.isPressed(HalGPIO::BTN_POWER);
      lastX4ProPowerClickAt = 0;
      LOG_DBG("MAIN", "Power hold: reading statistics");
      activityManager.openReadingStatsShortcut();
      activityManager.loop();
      return;
    }
    LOG_DBG("MAIN", "Power button held %lums, sleeping", gpio.getPowerButtonHeldTime());
    enterDeepSleep();
    // This should never be hit as `enterDeepSleep` calls esp_deep_sleep_start
    return;
  }

  // With a custom hold action, short-click Sleep waits for release so the hold
  // can reach its threshold. X4 Pro clicks still use the double-click window.
  if (powerStatsShortcut && SETTINGS.shortPwrBtn == CrossPointSettings::SLEEP && powerReleasedSinceWake &&
      millis() >= allowSleepAt && gpio.wasReleased(HalGPIO::BTN_POWER) &&
      (!x4ProDoubleClickPwrLight || gpio.getPowerButtonHeldTime() > X4PRO_POWER_CLICK_MAX_HOLD_MS)) {
    enterDeepSleep();
    return;
  }

  // Refresh screen when power button is short-pressed with FORCE_REFRESH setting.
  if (mappedInputManager.homeButtonAction() == HomeButtonAction::ToggleFrontlight) {
    toggleFrontlight();
  }
  if (mappedInputManager.homeButtonAction() == HomeButtonAction::Refresh ||
      (SETTINGS.shortPwrBtn == CrossPointSettings::SHORT_PWRBTN::FORCE_REFRESH &&
       mappedInputManager.wasReleased(MappedInputManager::Button::Power))) {
    LOG_DBG("MAIN", "Manual screen refresh triggered");
    if (!activityManager.handleForcedRefresh()) {
      RenderLock lock;
      renderer.displayBuffer(HalDisplay::HALF_REFRESH);
    }
  }

  // Refresh the battery icon when USB is plugged or unplugged.
  // Placed after sleep guards so we never queue a render that won't be processed.
  // Not while reading: there a repaint is a full page re-render (visible
  // flash, the AA pass re-running, and a frontlight dip under the refresh
  // load); the reader's status bar picks the charging state up on the next
  // page turn instead.
  if (gpio.wasUsbStateChanged() && !activityManager.isReaderActivity()) {
    activityManager.requestUpdate();
  }

  const unsigned long activityStartTime = millis();
  activityManager.loop();
#if FREEINK_DEVICE_X4PRO
  static bool bootCompleted = false;
  if (!bootCompleted && millis() > 5000) {
    ProBoot::finish(true);
    bootCompleted = true;
  }
#endif
  TimeUtils::tickSystemClockFromRtc();
  const unsigned long activityDuration = millis() - activityStartTime;
  // Long foreground operations should not count as idle time.
  lastActivityTime += activityDuration;

  const unsigned long loopDuration = millis() - loopStartTime;
  if (loopDuration > maxLoopDuration) {
    maxLoopDuration = loopDuration;
    if (maxLoopDuration > 50) {
      LOG_DBG("LOOP", "New max loop duration: %lu ms (activity: %lu ms)", maxLoopDuration, activityDuration);
    }
  }

  bool skipLoopDelay = false;
  {
    RenderLock lock(RenderLock::Mode::Try);
    if (!lock.ownsLock()) {
      // Let rendering advance without treating lock contention as idle.
      delay(10);
      return;
    }
    skipLoopDelay = activityManager.skipLoopDelay();
#ifndef SIMULATOR
    // UC8253 decides when a completed refresh can safely park the HV rails.
    if (gpio.deviceIsX3() && !skipLoopDelay) display.serviceIdlePanel();
#endif
  }

  // Add delay at the end of the loop to prevent tight spinning
  // When an activity requests skip loop delay (e.g., webserver running), use yield() for faster response
  // Otherwise, use longer delay to save power
  if (skipLoopDelay) {
    powerManager.setPowerSaving(false);  // Make sure we're at full performance when skipLoopDelay is requested
    yield();                             // Give FreeRTOS a chance to run tasks, but return immediately
  } else {
    if (millis() - lastActivityTime >= HalPowerManager::IDLE_POWER_SAVING_MS) {
      // If we've been inactive for a while, increase the delay to save power
      powerManager.setPowerSaving(true);  // Lower CPU frequency after extended inactivity
      // Keep the same 50 ms power-saving budget, but sample raw contacts every
      // 10 ms. InputManager needs two agreeing polls for a debounced press; one
      // monolithic sleep could reduce a short click to a single sample.
      const unsigned long idleStart = millis();
      while (millis() - idleStart < 50) {
        delay(10);
        if (gpio.rawInputActive()) break;
      }
    } else {
      // Short delay to prevent tight loop while still being responsive
      delay(10);
    }
  }
}
