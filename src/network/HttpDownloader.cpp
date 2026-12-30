#include "HttpDownloader.h"

#include <Arduino.h>
// Plugin TLS is available on every board; preserve the verified C3 download path.
#if defined(FREEINK_NET_WOLFSSL) && !defined(FREEINK_DEVICE_X4) && !defined(FREEINK_DEVICE_X3)
#define CPR_DOWNLOADER_WOLFSSL 1
#endif
#if defined(FREEINK_NET_WOLFSSL)
#include <Logging.h>
extern "C" void wolfSSL_Arduino_Serial_Print(const char* const msg) { LOG_DBG("WOLFSSL", "%s", msg); }
#endif
#if !defined(CPR_DOWNLOADER_WOLFSSL)
#include <HTTPClient.h>
#include <NetworkClientSecure.h>
#endif
#include <Logging.h>
#include <Memory.h>
#include <base64.h>
#include <esp_wifi.h>

#include <functional>
#include <string>

#include "util/UrlUtils.h"
#include "version.h"

#if defined(CPR_DOWNLOADER_WOLFSSL)
#include <SecureHttpClient.h>

#else
#include <esp_crt_bundle.h>
#include <esp_http_client.h>
#endif

namespace {
#if !defined(CPR_DOWNLOADER_WOLFSSL)
// RX holds the response headers. Smaller buffers leave enough contiguous heap
// for mbedTLS on redirect-heavy OPDS feeds while still preserving the headers
// we read directly (Location, Content-Length).
constexpr int HTTP_RX_BUF = 2048;
constexpr int HTTP_TX_BUF = 512;
#endif
// Per-socket-op timeout. Some OPDS download endpoints are slow to send headers
// (>15s) and chunked catalogs stall mid-body, so 15s killed them. 60s gives
// slow servers room. esp_http_client's timeout_ms is uint32, so unlike Arduino
// HTTPClient's uint16 setTimeout it doesn't silently truncate.
constexpr int HTTP_TIMEOUT_MS = 60000;
constexpr size_t READ_CHUNK = 1024;
constexpr int MAX_REDIRECTS = 5;

// CROSSPOINT_VERSION is a runtime symbol in this fork (see version.h), so the
// User-Agent cannot be a compile-time string literal.
std::string userAgentString() { return std::string("CrossPoint-ESP32-") + CROSSPOINT_VERSION; }

struct Sink {
  std::function<bool(const uint8_t*, size_t)> write;  // returns false to abort the transfer
  HttpDownloader::ProgressCallback progress;
  const bool* cancelFlag = nullptr;
  const std::vector<HttpDownloader::Header>* headers = nullptr;
  size_t total = 0;
  size_t downloaded = 0;
  HttpDownloader::ResponseInfo* response = nullptr;
};

#if !defined(CPR_DOWNLOADER_WOLFSSL)
class CallbackWriteStream final : public Stream {
 public:
  explicit CallbackWriteStream(Sink& sink) : sink_(sink) {}

  size_t write(uint8_t byte) override { return write(&byte, 1); }
  size_t write(const uint8_t* data, size_t len) override {
    if ((sink_.cancelFlag && *sink_.cancelFlag) || !sink_.write(data, len)) {
      callbackOk_ = false;
      return 0;
    }
    sink_.downloaded += len;
    if (sink_.progress && sink_.total > 0) sink_.progress(sink_.downloaded, sink_.total);
    return len;
  }
  int available() override { return 0; }
  int read() override { return -1; }
  int peek() override { return -1; }
  void flush() override {}

  bool callbackOk() const { return callbackOk_; }

 private:
  Sink& sink_;
  bool callbackOk_ = true;
};

// Compatibility path for the OTA payload only. This is the transport used by
// working releases through 1.5.0.30: it avoids CA-chain allocation during the
// second HTTPS handshake. The manifest still travels through verified
// esp_http_client, and OtaUpdater authenticates every payload byte against the
// manifest SHA-256 before selecting the new boot partition.
HttpDownloader::DownloadError runOtaGetCompat(const std::string& url, Sink& sink) {
  NetworkClientSecure tls;
  tls.setInsecure();
  HTTPClient http;
  if (!http.begin(tls, url.c_str())) {
    LOG_ERR("HTTP", "OTA begin failed: %s", url.c_str());
    return HttpDownloader::HTTP_ERROR;
  }
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);
  http.setTimeout(HTTP_TIMEOUT_MS);
  const std::string userAgent = userAgentString();
  http.addHeader("User-Agent", userAgent.c_str());

  const int status = http.GET();
  if (status != HTTP_CODE_OK) {
    LOG_ERR("HTTP", "OTA GET failed: %d", status);
    http.end();
    return HttpDownloader::HTTP_ERROR;
  }

  const int64_t reportedLength = http.getSize();
  sink.total = reportedLength > 0 ? static_cast<size_t>(reportedLength) : 0;
  CallbackWriteStream output(sink);
  const int written = http.writeToStream(&output);
  http.end();

  if (!output.callbackOk()) return HttpDownloader::FILE_ERROR;
  if (written < 0 || sink.downloaded == 0) {
    LOG_ERR("HTTP", "OTA body failed after %zu bytes: %d", sink.downloaded, written);
    return HttpDownloader::HTTP_ERROR;
  }
  if (sink.total > 0 && sink.downloaded != sink.total) {
    LOG_ERR("HTTP", "OTA body incomplete: %zu of %zu", sink.downloaded, sink.total);
    return HttpDownloader::HTTP_ERROR;
  }
  return HttpDownloader::OK;
}
#endif

bool isRedirect(int status) {
  return status == 301 || status == 302 || status == 303 || status == 307 || status == 308;
}

// OtaUpdater.cpp already disables WiFi power-save for firmware downloads, but
// OPDS feed/book fetches never did despite being able to run just as long for
// a large category. Modem sleep periodically powers the radio down between
// DTIM beacon intervals, which can drop or stall packets mid-transfer -- more
// likely to be hit the longer a transfer takes, so small feeds mostly get
// away with it while a large category consistently doesn't.
struct WifiPowerSaveGuard {
  WifiPowerSaveGuard() {
    esp_err_t err = esp_wifi_set_ps(WIFI_PS_NONE);
    if (err != ESP_OK) LOG_ERR("HTTP", "Failed to disable WiFi power-save: %d", err);
  }
  ~WifiPowerSaveGuard() {
    esp_err_t err = esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
    if (err != ESP_OK) LOG_ERR("HTTP", "Failed to restore WiFi power-save: %d", err);
  }
};

#if defined(CPR_DOWNLOADER_WOLFSSL)
HttpDownloader::DownloadError runGetWolf(const std::string& startUrl, const std::string& username,
                                         const std::string& password, Sink& sink, bool downgradeRedirectsToHttp) {
  WifiPowerSaveGuard psGuard;
  std::string url = startUrl;

  for (int hop = 0; hop <= MAX_REDIRECTS; ++hop) {
    freeink::SecureHttpClient http;
    http.setTimeout(HTTP_TIMEOUT_MS);
    http.setInsecure();
    if (!http.begin(url)) {
      LOG_ERR("HTTP", "wolfSSL bad URL: %s", url.c_str());
      return HttpDownloader::HTTP_ERROR;
    }
    // setUserAgent replaces SecureHttpClient's built-in UA; addHeader would
    // append a second User-Agent header, which strict servers reject (aiohttp
    // answers 400 "Duplicate 'User-Agent' header found").
    http.setUserAgent(userAgentString());
    if (sink.headers) {
      for (const auto& header : *sink.headers) http.addHeader(header.first, header.second);
    }
    const bool redirected = !UrlUtils::sameOrigin(startUrl, url);
    if (!redirected && !username.empty() && !password.empty()) {
      const std::string credentials = username + ":" + password;
      const String encoded = base64::encode(credentials.c_str());
      http.addHeader("Authorization", std::string("Basic ") + encoded.c_str());
    }

    LOG_DBG("HTTP", "wolfSSL GET: %s", url.c_str());
    const int status = http.GET(
        [&http, &sink](const uint8_t* data, size_t len) {
          if (http.getStatus() != 200) return true;
          if (sink.total == 0 && http.hasContentLength()) sink.total = http.getContentLength();
          if (!sink.write(data, len)) return false;
          sink.downloaded += len;
          if (sink.progress && sink.total > 0) sink.progress(sink.downloaded, sink.total);
          return true;
        },
        [&sink]() { return sink.cancelFlag && *sink.cancelFlag; });

    if (sink.response) {
      sink.response->status = status;
      sink.response->redirected = redirected;
    }
    if (http.aborted()) return HttpDownloader::ABORTED;
    if (status < 0) {
      LOG_ERR("HTTP", "wolfSSL request failed: %s", url.c_str());
      return HttpDownloader::HTTP_ERROR;
    }
    if (isRedirect(status)) {
      const std::string location = http.getHeader("location");
      if (location.empty() || !freeink::SecureHttpClient::resolveUrl(url, location, url)) {
        LOG_ERR("HTTP", "wolfSSL bad redirect: %d", status);
        return HttpDownloader::HTTP_ERROR;
      }
      if (downgradeRedirectsToHttp && url.rfind("https://", 0) == 0) {
        // Fetch the redirect target over plain HTTP. GitHub's release-asset
        // CDN serves its signed URLs on both schemes, and skipping the second
        // TLS session removes its ~17KB record buffer — the MEMORY_E /
        // OOM-abort site on C3 heaps that sit near 45KB free.
        url.replace(0, 8, "http://");
      }
      continue;
    }
    if (status != 200) {
      LOG_ERR("HTTP", "wolfSSL unexpected status: %d", status);
      return status == 401 || status == 403 ? HttpDownloader::UNAUTHORIZED : HttpDownloader::HTTP_ERROR;
    }
    if (http.callbackAborted()) return HttpDownloader::FILE_ERROR;
    if (!http.responseComplete()) {
      LOG_ERR("HTTP", "wolfSSL incomplete: got %zu of %zu bytes", sink.downloaded, sink.total);
      return HttpDownloader::HTTP_ERROR;
    }
    return HttpDownloader::OK;
  }
  LOG_ERR("HTTP", "too many redirects");
  return HttpDownloader::HTTP_ERROR;
}
#endif

#if !defined(CPR_DOWNLOADER_WOLFSSL)
// Streams a GET body through sink.write in READ_CHUNK pieces. Uses the manual
// open/fetch_headers/read path rather than esp_http_client_perform(): perform()
// pushes the whole body through an event callback and reports a chunked body
// that ends early as ESP_ERR_HTTP_INCOMPLETE_DATA, whereas the read loop streams
// large/slow files and surfaces a short read directly.
HttpDownloader::DownloadError runGet(const std::string& url, const std::string& username, const std::string& password,
                                     Sink& sink) {
  WifiPowerSaveGuard psGuard;
  esp_http_client_config_t config = {};
  config.url = url.c_str();
  config.buffer_size = HTTP_RX_BUF;
  config.buffer_size_tx = HTTP_TX_BUF;
  config.timeout_ms = HTTP_TIMEOUT_MS;
  // Verify HTTPS against the bundled CA roots. This build has esp-tls
  // CONFIG_ESP_TLS_INSECURE off, so an unverified TLS handshake can't be set
  // up at all; the model is public servers over verified https and local
  // servers over plain http (esp_http_client picks the transport from the URL
  // scheme, so http:// needs no cert config). The prior setInsecure() worked
  // only because Arduino's ssl_client drives mbedtls directly.
  config.crt_bundle_attach = esp_crt_bundle_attach;
  config.keep_alive_enable = true;

  esp_http_client_handle_t client = esp_http_client_init(&config);
  if (!client) {
    if (sink.response) sink.response->outOfMemory = true;
    LOG_ERR("HTTP", "client init failed");
    return HttpDownloader::HTTP_ERROR;
  }

  esp_http_client_set_header(client, "User-Agent", userAgentString().c_str());
  if (sink.headers) {
    for (const auto& header : *sink.headers)
      esp_http_client_set_header(client, header.first.c_str(), header.second.c_str());
  }
  if (!username.empty() && !password.empty()) {
    // Preemptive Basic auth, like the prior addHeader; don't wait for a 401.
    const std::string credentials = username + ":" + password;
    const String header = "Basic " + base64::encode(credentials.c_str());
    esp_http_client_set_header(client, "Authorization", header.c_str());
  }

  // open()/read() does not auto-follow redirects (only perform() does), so step
  // 30x responses manually. OPDS download endpoints and the GitHub release CDN
  // both redirect.
  esp_err_t err = esp_http_client_open(client, 0);
  if (err != ESP_OK) {
    LOG_ERR("HTTP", "open failed: %s", esp_err_to_name(err));
    esp_http_client_cleanup(client);
    return HttpDownloader::HTTP_ERROR;
  }
  bool sentAuth = !username.empty() && !password.empty();
  int64_t contentLength = esp_http_client_fetch_headers(client);
  int status = esp_http_client_get_status_code(client);
  for (int hop = 0; isRedirect(status) && hop < MAX_REDIRECTS; ++hop) {
    if (esp_http_client_set_redirection(client) != ESP_OK) break;
    if (sentAuth) {
      // The C3 manual redirect loop reuses its headers across connections.
      // Compare only a complete authority, never a truncated host prefix.
#ifndef SIMULATOR
      char target[192] = {};
      const bool complete = esp_http_client_get_url(client, target, sizeof(target)) == ESP_OK &&
                            target[sizeof(target) - 1] == 0 && target[sizeof(target) - 2] == 0;
      if (!complete || !UrlUtils::sameOrigin(url, target)) {
        if (esp_http_client_delete_header(client, "Authorization") != ESP_OK) {
          esp_http_client_cleanup(client);
          return HttpDownloader::HTTP_ERROR;
        }
        sentAuth = false;
        if (sink.response) sink.response->redirected = true;
      }
#else
      // The simulator HAL cannot inspect redirects or remove request headers.
      esp_http_client_cleanup(client);
      return HttpDownloader::HTTP_ERROR;
#endif
    }
    esp_http_client_close(client);
    err = esp_http_client_open(client, 0);
    if (err != ESP_OK) {
      LOG_ERR("HTTP", "redirect open failed: %s", esp_err_to_name(err));
      esp_http_client_cleanup(client);
      return HttpDownloader::HTTP_ERROR;
    }
    contentLength = esp_http_client_fetch_headers(client);
    status = esp_http_client_get_status_code(client);
  }

  if (sink.response) sink.response->status = contentLength < 0 ? 0 : status;
  if (contentLength < 0 || status != 200) {
    LOG_ERR("HTTP", "unexpected status: %d", status);
    esp_http_client_cleanup(client);
    return status == 401 || status == 403 ? HttpDownloader::UNAUTHORIZED : HttpDownloader::HTTP_ERROR;
  }

  // fetch_headers returns 0 for a chunked response (no Content-Length); leave
  // total at 0 so progress stays silent and the size check is skipped.
  sink.total = contentLength > 0 ? static_cast<size_t>(contentLength) : 0;

  auto buf = makeUniqueNoThrow<char[]>(READ_CHUNK);
  if (!buf) {
    if (sink.response) sink.response->outOfMemory = true;
    LOG_ERR("HTTP", "OOM: %u byte read buffer", (unsigned)READ_CHUNK);
    esp_http_client_cleanup(client);
    return HttpDownloader::HTTP_ERROR;
  }

  while (true) {
    if (sink.cancelFlag && *sink.cancelFlag) {
      esp_http_client_cleanup(client);
      return HttpDownloader::ABORTED;
    }
    const int read = esp_http_client_read(client, buf.get(), READ_CHUNK);
    if (read < 0) {
      LOG_ERR("HTTP", "read error after %zu bytes", sink.downloaded);
      esp_http_client_cleanup(client);
      return HttpDownloader::HTTP_ERROR;
    }
    if (read == 0) break;  // all data received
    if (!sink.write(reinterpret_cast<const uint8_t*>(buf.get()), read)) {
      esp_http_client_cleanup(client);
      return HttpDownloader::FILE_ERROR;
    }
    sink.downloaded += read;
    if (sink.progress && sink.total > 0) sink.progress(sink.downloaded, sink.total);
  }

  const bool complete = esp_http_client_is_complete_data_received(client);
  esp_http_client_cleanup(client);
  if (!complete) {
    LOG_ERR("HTTP", "incomplete: got %zu of %zu bytes", sink.downloaded, sink.total);
    return HttpDownloader::HTTP_ERROR;
  }
  return HttpDownloader::OK;
}
#endif  // !FREEINK_NET_WOLFSSL

// All HTTP(S) fetches go through wolfSSL when it is the active TLS stack: it
// speaks TLS 1.3 and reads large bodies from servers where the esp_http_client/
// mbedTLS path fails to connect or stalls mid-stream. Plain-http URLs still use a
// WiFiClient inside runGetWolf, so this is safe for non-TLS targets too.
HttpDownloader::DownloadError runGetSecure(const std::string& url, const std::string& username,
                                           const std::string& password, Sink& sink,
                                           bool downgradeRedirectsToHttp = false) {
#if defined(CPR_DOWNLOADER_WOLFSSL)
  return runGetWolf(url, username, password, sink, downgradeRedirectsToHttp);
#else
  // esp_http_client follows redirects internally; the downgrade only exists on
  // the wolfSSL path, where the manual hop loop exposes the Location URL.
  (void)downgradeRedirectsToHttp;
  return runGet(url, username, password, sink);
#endif
}
}  // namespace

bool HttpDownloader::fetchUrl(const std::string& url, Stream& outContent, const std::string& username,
                              const std::string& password) {
  LOG_DBG("HTTP", "Fetching: %s", url.c_str());
  Sink sink;
  sink.write = [&outContent](const uint8_t* data, size_t len) { return outContent.write(data, len) == len; };
  return runGetSecure(url, username, password, sink) == OK;
}

bool HttpDownloader::fetchUrl(const std::string& url, std::string& outContent, const std::string& username,
                              const std::string& password) {
  LOG_DBG("HTTP", "Fetching: %s", url.c_str());
  outContent.clear();  // start clean; the sink appends, so don't carry prior content
  Sink sink;
  sink.write = [&outContent](const uint8_t* data, size_t len) {
    outContent.append(reinterpret_cast<const char*>(data), len);
    return true;
  };
  return runGetSecure(url, username, password, sink) == OK;
}

bool HttpDownloader::fetchUrl(const std::string& url, const DataCallback& onData, const std::string& username,
                              const std::string& password) {
  LOG_DBG("HTTP", "Fetching: %s", url.c_str());
  Sink sink;
  sink.write = onData;
  return runGetSecure(url, username, password, sink) == OK;
}

HttpDownloader::DownloadError HttpDownloader::fetchOtaImage(const std::string& url, const DataCallback& onData,
                                                            ProgressCallback progress) {
  LOG_DBG("HTTP", "OTA compatibility GET: %s", url.c_str());
  Sink sink;
  sink.write = onData;
  sink.progress = std::move(progress);
#if defined(CPR_DOWNLOADER_WOLFSSL)
  return runGetSecure(url, "", "", sink);
#else
  return runOtaGetCompat(url, sink);
#endif
}

HttpDownloader::DownloadError HttpDownloader::downloadToFile(const std::string& url, const std::string& destPath,
                                                             ProgressCallback progress, const bool* cancelFlag,
                                                             const std::string& username, const std::string& password,
                                                             const std::vector<Header>& headers,
                                                             bool downgradeRedirectsToHttp, ResponseInfo* response) {
  if (response) *response = {};
  LOG_DBG("HTTP", "Downloading: %s -> %s", url.c_str(), destPath.c_str());

  if (Storage.exists(destPath.c_str())) {
    Storage.remove(destPath.c_str());
  }
  HalFile file;
  if (!Storage.openFileForWrite("HTTP", destPath.c_str(), file)) {
    LOG_ERR("HTTP", "Failed to open file for writing");
    return FILE_ERROR;
  }

  Sink sink;
  sink.progress = std::move(progress);
  sink.cancelFlag = cancelFlag;
  sink.headers = &headers;
  sink.response = response;
  sink.write = [&file](const uint8_t* data, size_t len) { return file.write(data, len) == len; };

  const DownloadError result = runGetSecure(url, username, password, sink, downgradeRedirectsToHttp);
  // Close before any remove() on the same path; DESTRUCTOR_CLOSES_FILE would
  // otherwise close only after the remove.
  const bool fileClosed = file.close();

  if (result != OK) {
    Storage.remove(destPath.c_str());
    return result;
  }
  if (!fileClosed) {
    LOG_ERR("HTTP", "Failed to flush downloaded file");
    Storage.remove(destPath.c_str());
    return FILE_ERROR;
  }
  if (sink.downloaded == 0) {
    LOG_ERR("HTTP", "no data received");
    Storage.remove(destPath.c_str());
    return HTTP_ERROR;
  }
  LOG_DBG("HTTP", "Downloaded %zu bytes", sink.downloaded);
  return OK;
}
