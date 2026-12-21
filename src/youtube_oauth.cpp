#include "youtube_oauth.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <shellapi.h>
#include <cstring>
#include <sstream>

#pragma comment(lib, "ws2_32.lib")

std::string YouTubeOAuth::CLIENT_ID = "";
std::string YouTubeOAuth::CLIENT_SECRET = "";

using json = nlohmann::json;

static size_t write_callback(void* contents, size_t size, size_t nmemb, std::string* userp) {
    size_t total_size = size * nmemb;
    userp->append((char*)contents, total_size);
    return total_size;
}

void YouTubeOAuth::set_credentials(const std::string& client_id,
                                   const std::string& client_secret) {
    CLIENT_ID = client_id;
    CLIENT_SECRET = client_secret;
}

static std::string url_encode(const std::string& s) {
    CURL* curl = curl_easy_init();
    if (!curl) return s;
    char* enc = curl_easy_escape(curl, s.c_str(), (int)s.size());
    std::string result = enc ? enc : s;
    if (enc) curl_free(enc);
    curl_easy_cleanup(curl);
    return result;
}

std::string YouTubeOAuth::wait_for_callback(int port, int timeout_sec) {
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) return "";

    SOCKET server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server == INVALID_SOCKET) { WSACleanup(); return ""; }

    int opt = 1;
    setsockopt(server, SOL_SOCKET, SO_REUSEADDR, (const char*)&opt, sizeof(opt));

    sockaddr_in addr = {};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");
    addr.sin_port = htons(port);

    if (bind(server, (sockaddr*)&addr, sizeof(addr)) == SOCKET_ERROR) {
        closesocket(server); WSACleanup(); return "";
    }
    if (listen(server, 1) == SOCKET_ERROR) {
        closesocket(server); WSACleanup(); return "";
    }

    DWORD timeout_ms = timeout_sec * 1000;
    setsockopt(server, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout_ms, sizeof(timeout_ms));

    SOCKET client = accept(server, nullptr, nullptr);
    closesocket(server);
    if (client == INVALID_SOCKET) { WSACleanup(); return ""; }

    std::string request;
    char buffer[4096];
    while (request.find("\r\n\r\n") == std::string::npos) {
        int n = recv(client, buffer, sizeof(buffer) - 1, 0);
        if (n <= 0) break;
        buffer[n] = 0;
        request.append(buffer, n);
        if (request.size() > 65536) break;
    }

    std::string code;
    std::string error;
    size_t first_line_end = request.find("\r\n");
    std::string first_line = request.substr(0, first_line_end);
    size_t qpos = first_line.find('?');
    if (qpos != std::string::npos) {
        std::string query = first_line.substr(qpos + 1);
        size_t sp = query.find(' ');
        if (sp != std::string::npos) query = query.substr(0, sp);

        std::istringstream iss(query);
        std::string pair;
        while (std::getline(iss, pair, '&')) {
            size_t eq = pair.find('=');
            if (eq == std::string::npos) continue;
            std::string k = pair.substr(0, eq);
            std::string v = pair.substr(eq + 1);
            if (k == "code") code = v;
            else if (k == "error") error = v;
        }
    }

    std::string body;
    if (!error.empty()) {
        body = "<html><body><h2>Authorization error</h2><p>" + error + "</p></body></html>";
    } else if (!code.empty()) {
        body = "<html><body><h2>Authorization successful!</h2><p>You can close this window.</p></body></html>";
    } else {
        body = "<html><body><h2>No authorization code</h2></body></html>";
    }

    std::string response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\n"
        "Content-Length: " + std::to_string(body.size()) + "\r\n"
        "Connection: close\r\n\r\n" + body;
    send(client, response.c_str(), (int)response.size(), 0);
    closesocket(client);
    WSACleanup();

    if (!error.empty()) return "";
    return code;
}

std::string YouTubeOAuth::authorize() {
    if (CLIENT_ID.empty() || CLIENT_SECRET.empty()) {
        MessageBoxA(nullptr,
            "YouTube Client ID / Client Secret are empty.\n"
            "Fill them in the YouTube Live Setup panel before login.",
            "YouTube OAuth", MB_OK | MB_ICONERROR);
        return "";
    }

    std::string redirect_uri = "http://localhost:" + std::to_string(CALLBACK_PORT) + "/callback";
    std::string auth_url =
        "https://accounts.google.com/o/oauth2/v2/auth?"
        "client_id=" + url_encode(CLIENT_ID) +
        "&redirect_uri=" + url_encode(redirect_uri) +
        "&response_type=code"
        "&scope=" + url_encode("https://www.googleapis.com/auth/youtube.force-ssl") +
        "&access_type=offline"
        "&prompt=consent";

    ShellExecuteA(nullptr, "open", auth_url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    std::string code = wait_for_callback(CALLBACK_PORT, 120);
    if (code.empty()) return "";

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string post_data =
        "client_id=" + url_encode(CLIENT_ID) +
        "&client_secret=" + url_encode(CLIENT_SECRET) +
        "&code=" + url_encode(code) +
        "&grant_type=authorization_code"
        "&redirect_uri=" + url_encode(redirect_uri);

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, "https://oauth2.googleapis.com/token");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_data.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK) return "";

    try {
        json j = json::parse(response);
        if (j.contains("refresh_token")) return j["refresh_token"].get<std::string>();
    } catch (...) {}
    return "";
}

std::string YouTubeOAuth::get_access_token(const std::string& refresh_token) {
    if (refresh_token.empty() || CLIENT_ID.empty() || CLIENT_SECRET.empty()) return "";
    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string post_data =
        "client_id=" + url_encode(CLIENT_ID) +
        "&client_secret=" + url_encode(CLIENT_SECRET) +
        "&refresh_token=" + url_encode(refresh_token) +
        "&grant_type=refresh_token";

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, "https://oauth2.googleapis.com/token");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_data.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);
    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK) return "";

    try {
        json j = json::parse(response);
        if (j.contains("access_token")) return j["access_token"].get<std::string>();
    } catch (...) {}
    return "";
}