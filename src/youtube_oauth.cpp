#include "youtube_oauth.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <winsock2.h>
#include <ws2tcpip.h>
#include <shellapi.h>
#include <cstring>

#pragma comment(lib, "ws2_32.lib")

// ЗАМЕНИТЕ на ваши credentials из Google Cloud Console
const char* YouTubeOAuth::CLIENT_ID = "YOUR_CLIENT_ID.apps.googleusercontent.com";
const char* YouTubeOAuth::CLIENT_SECRET = "YOUR_CLIENT_SECRET";

using json = nlohmann::json;

static size_t write_callback(void* contents, size_t size, size_t nmemb, std::string* userp) {
    size_t total_size = size * nmemb;
    userp->append((char*)contents, total_size);
    return total_size;
}

std::string YouTubeOAuth::wait_for_callback(int port, int timeout_sec) {
    WSADATA wsaData;
    if (WSAStartup(MAKEWORD(2, 2), &wsaData) != 0) return "";

    SOCKET server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server == INVALID_SOCKET) { WSACleanup(); return ""; }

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

    char buffer[4096] = {0};
    recv(client, buffer, sizeof(buffer) - 1, 0);

    std::string request(buffer);
    std::string code;
    size_t code_pos = request.find("code=");
    if (code_pos != std::string::npos) {
        size_t start = code_pos + 5;
        size_t end = request.find('&', start);
        if (end == std::string::npos) end = request.find(' ', start);
        if (end != std::string::npos) code = request.substr(start, end - start);
    }

    const char* response =
        "HTTP/1.1 200 OK\r\nContent-Type: text/html; charset=utf-8\r\nConnection: close\r\n\r\n"
        "<html><body><h2>Авторизация успешна!</h2><p>Можете закрыть это окно.</p></body></html>";
    send(client, response, strlen(response), 0);
    closesocket(client);
    WSACleanup();
    return code;
}

std::string YouTubeOAuth::authorize() {
    std::string auth_url =
        "https://accounts.google.com/o/oauth2/v2/auth?"
        "client_id=" + std::string(CLIENT_ID) +
        "&redirect_uri=http://localhost:" + std::to_string(CALLBACK_PORT) + "/callback"
        "&response_type=code"
        "&scope=https://www.googleapis.com/auth/youtube.force-ssl"
        "&access_type=offline"
        "&prompt=consent";

    ShellExecuteA(nullptr, "open", auth_url.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    std::string code = wait_for_callback(CALLBACK_PORT, 120);
    if (code.empty()) return "";

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string post_data =
        "client_id=" + std::string(CLIENT_ID) +
        "&client_secret=" + std::string(CLIENT_SECRET) +
        "&code=" + code +
        "&grant_type=authorization_code"
        "&redirect_uri=http://localhost:" + std::to_string(CALLBACK_PORT) + "/callback";

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, "https://oauth2.googleapis.com/token");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_data.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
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
    if (refresh_token.empty()) return "";
    CURL* curl = curl_easy_init();
    if (!curl) return "";

    std::string post_data =
        "client_id=" + std::string(CLIENT_ID) +
        "&client_secret=" + std::string(CLIENT_SECRET) +
        "&refresh_token=" + refresh_token +
        "&grant_type=refresh_token";

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, "https://oauth2.googleapis.com/token");
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_data.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);
    if (res != CURLE_OK) return "";

    try {
        json j = json::parse(response);
        if (j.contains("access_token")) return j["access_token"].get<std::string>();
    } catch (...) {}
    return "";
}