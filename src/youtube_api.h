#pragma once
#include <string>
#include <vector>

class YouTubeAPI {
public:
    YouTubeAPI();
    ~YouTubeAPI();

    // Настройка OAuth2 (получить на https://console.cloud.google.com)
    void set_credentials(const std::string& client_id, 
                        const std::string& client_secret,
                        const std::string& refresh_token);

    // Обновить access_token (вызывать автоматически при необходимости)
    bool refresh_access_token();

    struct BroadcastInfo {
        std::string broadcast_id;
        std::string stream_id;
        std::string stream_key;
        std::string rtmp_url;
        std::string title;
        bool success = false;
        std::string error_message;
    };

    // Создать новую трансляцию
    BroadcastInfo create_broadcast(const std::string& title,
                                   const std::string& description = "",
                                   bool auto_start = true,
                                   bool auto_stop = true);

    // Получить список активных трансляций
    struct ActiveBroadcast {
        std::string id;
        std::string title;
        std::string status; // "live", "upcoming", "complete"
    };
    std::vector<ActiveBroadcast> list_broadcasts();

    bool is_authenticated() const { return !access_token.empty(); }

private:
    std::string client_id;
    std::string client_secret;
    std::string refresh_token;
    std::string access_token;
    long long token_expires_at = 0;

    std::string http_get(const std::string& url);
    std::string http_post(const std::string& url, const std::string& json_body, 
                          const std::string& content_type = "application/json");
};