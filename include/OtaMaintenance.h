#pragma once
#include <Arduino.h>
#include <WiFi.h>
#include <esp_http_server.h>
#include <esp_ota_ops.h>
#include <esp_system.h>
#include "OtaEndpoint.h"
#include <atomic>
#include <cstring>

namespace ffheater {
// HTTP server has its own FreeRTOS task. The sensor stays awake only while the maintenance session is active.
class OtaMaintenance {
public:
    static const char* imageMarker() { return "FFH-SENSOR-ESP32-OTA-FW-A7C153E9"; }
    static constexpr uint32_t SESSION_MS = 600000UL;
    static constexpr uint32_t UPLOAD_MS = 120000UL;
    void configure(const String& password) { if (!active_) password_ = password; }
    bool configured() const { return password_.length() == 24; }
    bool supported() const {
        const auto* running = esp_ota_get_running_partition();
        const auto* target = esp_ota_get_next_update_partition(nullptr);
        return running && target && running->address != target->address &&
               target->size >= 0x140000;
    }
    bool active() const { return active_; }
    unsigned state() const {
        if (!supported()) return 5;
        if (!configured()) return 0;
        if (!active_) return 1;
        if (committed_.load() || cancelled_.load()) return 4;
        return busy_.load() ? 3 : 2;
    }
    uint32_t remainingSeconds(uint32_t now) const {
        if (!active_) return 0;
        const uint32_t elapsed = now - startedAt_;
        return elapsed < SESSION_MS ? (SESSION_MS - elapsed + 999UL) / 1000UL : 0;
    }
    bool start(uint32_t now) {
        if (active_ || !configured() || !supported()) return false;
        active_ = true; // latch before changing radio; failure also requires safe restart
        startedAt_ = now;
        cancelled_.store(false); committed_.store(false);
        WiFi.mode(WIFI_AP_STA);
        const IPAddress ip(192,168,4,1), mask(255,255,255,0);
        if (!WiFi.softAPConfig(ip, ip, mask) ||
            !WiFi.softAP("FF-Sensor-OTA", password_.c_str(), 1, false, 1)) {
            cancel(); return false;
        }
        httpd_config_t config = HTTPD_DEFAULT_CONFIG();
        config.server_port = 80;
        config.stack_size = 8192;
        config.recv_wait_timeout = 5;
        config.send_wait_timeout = 5;
        if (httpd_start(&server_, &config) != ESP_OK) { server_ = nullptr; cancel(); return false; }
        httpd_uri_t home{};
        home.uri = "/"; home.method = HTTP_GET; home.handler = &servePage; home.user_ctx = this;
        httpd_uri_t upload{};
        upload.uri = "/update"; upload.method = HTTP_POST; upload.handler = &receiveImage; upload.user_ctx = this;
        if (httpd_register_uri_handler(server_, &home) != ESP_OK ||
            httpd_register_uri_handler(server_, &upload) != ESP_OK) { cancel(); return false; }
        Serial.println("OTA AP ready: FF-Sensor-OTA / http://192.168.4.1");
        return true;
    }
    void cancel() { if (active_) cancelled_.store(true); }
    void service(uint32_t now, bool outputsIdle) {
        if (!active_) return;
        if (now - startedAt_ >= SESSION_MS) cancel();
        if ((!cancelled_.load() && !committed_.load()) || busy_.load() || !outputsIdle) return;
        // No active writes. Restart to restore normal sensing and deep sleep.
        if (server_) { httpd_stop(server_); server_ = nullptr; }
        WiFi.softAPdisconnect(true);
        ESP.restart();
    }
private:
    String password_;
    bool active_ = false; // main loop only
    uint32_t startedAt_ = 0; // set before HTTP task creation
    std::atomic<bool> cancelled_{false}, committed_{false}, busy_{false};
    httpd_handle_t server_ = nullptr;
    struct BusyGuard {
        std::atomic<bool>& flag;
        explicit BusyGuard(std::atomic<bool>& f) : flag(f) {}
        ~BusyGuard() { flag.store(false); }
    };
    bool expired(uint32_t began) const {
        const uint32_t now = millis();
        return cancelled_.load() || now - startedAt_ >= SESSION_MS || now - began >= UPLOAD_MS;
    }
    static esp_err_t response(httpd_req_t* req, const char* status, const char* message) {
        httpd_resp_set_status(req, status);
        httpd_resp_set_type(req, "text/plain; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        return httpd_resp_sendstr(req, message);
    }
    // ESP-IDF may accept IPv4 clients on an IPv6 listener. Use full
    // sockaddr_storage buffers and normalize IPv4-mapped IPv6 addresses.
    static bool maintenanceEndpoint(httpd_req_t* req) {
        const int fd = httpd_req_to_sockfd(req);
        sockaddr_storage local{}, peer{};
        socklen_t localLen = sizeof(local), peerLen = sizeof(peer);
        if (fd < 0 || getsockname(fd, reinterpret_cast<sockaddr*>(&local), &localLen) != 0 ||
            getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &peerLen) != 0) return false;
        return otaEndpointAllowed(local, localLen, peer, peerLen);
    }
    static bool localBrowserRequest(httpd_req_t* req) {
        char host[32]{}, origin[64]{}, intent[16]{};
        if (httpd_req_get_hdr_value_str(req, "Host", host, sizeof(host)) != ESP_OK ||
            (std::strcmp(host, "192.168.4.1") != 0 && std::strcmp(host, "192.168.4.1:80") != 0)) return false;
        // Custom non-secret header forces a CORS preflight from other origins.
        // No CORS permission or OPTIONS handler is provided.
        if (httpd_req_get_hdr_value_str(req, "X-OTA-Request", intent, sizeof(intent)) != ESP_OK ||
            std::strcmp(intent, "sensor") != 0) return false;
        if (httpd_req_get_hdr_value_len(req, "Origin") != 0 &&
            (httpd_req_get_hdr_value_str(req, "Origin", origin, sizeof(origin)) != ESP_OK ||
             std::strcmp(origin, "http://192.168.4.1") != 0)) return false;
        return true;
    }
    static esp_err_t servePage(httpd_req_t* req) {
        auto& self = *static_cast<OtaMaintenance*>(req->user_ctx);
        if (!maintenanceEndpoint(req))
            return response(req, "403 Forbidden", "Connect to FF-Sensor-OTA first");
        if (self.cancelled_.load() || self.committed_.load())
            return response(req, "503 Service Unavailable", "Maintenance ending");
        static const char page[] = R"HTML(<!doctype html><html lang="ja"><head><meta charset="utf-8">
<meta name="viewport" content="width=device-width,initial-scale=1">
<title>FFヒーター子機 OTA</title><style>body{font-family:system-ui,sans-serif;margin:24px;max-width:520px}label{display:block;margin:16px 0}input,button{font:inherit}button{padding:10px 18px}pre{white-space:pre-wrap}</style></head>
<body><h2>FFヒーター子機 OTA</h2><p>ヒーターの燃焼・冷却ファンが完全に停止していることを確認してください。更新中は電源を切らないでください。</p>
<p>専用Wi-Fiで認証済みのため、パスワードの再入力は不要です。</p>
<label>子機の firmware.bin<br><input id="fw" type="file" accept=".bin,application/octet-stream"></label>
<button id="go">書き込み開始</button><pre id="msg" role="status">準備完了</pre>
<script>
const go=document.getElementById('go'),msg=document.getElementById('msg');
go.onclick=async()=>{
const fw=document.getElementById('fw').files[0];
if(!fw){msg.textContent='子機の firmware.bin を選択してください。';return;}
if(!confirm('子機用ファームウェアであり、ヒーターが完全に冷却・停止していることを確認しましたか？'))return;
go.disabled=true;msg.textContent='転送・検証中。電源を切らないでください。';
try{
const r=await fetch('/update',{method:'POST',headers:{'Content-Type':'application/octet-stream','X-OTA-Request':'sensor'},body:fw,cache:'no-store'});
msg.textContent=await r.text();if(!r.ok)go.disabled=false;
}catch(e){msg.textContent='通信が切れました。成功とは限りません。親機への温度データ復帰を確認してください。';go.disabled=false;}
};
</script></body></html>)HTML";
        httpd_resp_set_type(req, "text/html; charset=utf-8");
        httpd_resp_set_hdr(req, "Cache-Control", "no-store");
        httpd_resp_set_hdr(req, "X-Content-Type-Options", "nosniff");
        httpd_resp_set_hdr(req, "Content-Security-Policy", "default-src 'none'; script-src 'unsafe-inline'; style-src 'unsafe-inline'; connect-src 'self'; frame-ancestors 'none'; form-action 'none'");
        return httpd_resp_send(req, page, HTTPD_RESP_USE_STRLEN);
    }
    static esp_err_t receiveImage(httpd_req_t* req) {
        auto& self = *static_cast<OtaMaintenance*>(req->user_ctx);
        if (!maintenanceEndpoint(req) || !localBrowserRequest(req))
            return response(req, "403 Forbidden", "Use the dedicated OTA page on FF-Sensor-OTA");
        char type[64]{};
        if (httpd_req_get_hdr_value_str(req, "Content-Type", type, sizeof(type)) != ESP_OK ||
            std::strcmp(type, "application/octet-stream") != 0) {
            return response(req, "415 Unsupported Media Type", "Select firmware.bin");
        }
        if (self.cancelled_.load() || self.committed_.load() || self.busy_.exchange(true))
            return response(req, "409 Conflict", "OTA unavailable");
        BusyGuard busy(self.busy_);
        const uint32_t began = millis();
        const auto* running = esp_ota_get_running_partition();
        const auto* target = esp_ota_get_next_update_partition(nullptr);
        const size_t length = req->content_len;
        if (!target || !running || target->address == running->address ||
            length < 1024 || length > target->size || self.expired(began))
            return response(req, "400 Bad Request", "Firmware size, target slot or session invalid");
        esp_ota_handle_t handle = 0;
        if (esp_ota_begin(target, length, &handle) != ESP_OK)
            return response(req, "500 Internal Server Error", "Cannot begin OTA; current firmware retained");
        // Target marker protects against accidental uploads of unrelated firmware.
        // It is not a signature; use only trusted locally compiled sensor images.
        const char* marker = imageMarker();
        const size_t markerLen = std::strlen(marker);
        size_t prefix[64]{}, matched = 0;
        for (size_t i=1,k=0; i<markerLen; ++i) {
            while (k && marker[i] != marker[k]) k=prefix[k-1];
            if (marker[i] == marker[k]) ++k;
            prefix[i]=k;
        }
        bool found = false, valid = true;
        size_t received = 0;
        uint8_t buffer[2048];
        while (received < length) {
            if (self.expired(began)) { valid=false; break; }
            const size_t wanted = length-received < sizeof(buffer) ? length-received : sizeof(buffer);
            const int n = httpd_req_recv(req, reinterpret_cast<char*>(buffer), wanted);
            if (n <= 0 || self.expired(began) || (received == 0 && buffer[0] != 0xE9)) { valid=false; break; }
            for (int i=0; i<n && !found; ++i) {
                while (matched && buffer[i] != static_cast<uint8_t>(marker[matched])) matched=prefix[matched-1];
                if (buffer[i] == static_cast<uint8_t>(marker[matched])) ++matched;
                if (matched == markerLen) found=true;
            }
            if (esp_ota_write(handle, buffer, static_cast<size_t>(n)) != ESP_OK) { valid=false; break; }
            received += static_cast<size_t>(n);
        }
        if (!valid || !found || received != length || self.expired(began)) {
            esp_ota_abort(handle);
            return response(req, "400 Bad Request", "Upload aborted, timed out or wrong sensor image; current firmware retained");
        }
        // esp_ota_end verifies the complete image. Only then change boot slot.
        if (esp_ota_end(handle) != ESP_OK || self.expired(began))
            return response(req, "400 Bad Request", "Image verification failed or cancelled; current firmware retained");
        if (esp_ota_set_boot_partition(target) != ESP_OK)
            return response(req, "500 Internal Server Error", "Cannot activate image; current firmware retained");
        self.committed_.store(true);
        return response(req, "200 OK", "Firmware verified and selected. The sensor will restart. Check temperature telemetry on the parent.");
    }
};
} // namespace ffheater
