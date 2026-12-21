#pragma once
#include <string>
#include <vector>

class YouTubeAPI {
public:
    YouTubeAPI();
    ~YouTubeAPI();

    void set_credentials(const std::string& client_id,
                         const std::string& client_secret,
                         const std::string& refresh_token);

    bool refresh_access_token();

    struct BroadcastInfo {
        std::string broadcast_id;
        std::string stream_id;
        std::string stream_key;
        std::string rtmp_url;
        std::string title;
        std::string watch_url;
        bool success = false;
        std::string error_message;
    };

    BroadcastInfo create_broadcast(const std::string& title,
                                   const std::string& description = "",
                                   bool auto_start = true,
                                   bool auto_stop = true,
                                   const std::string& thumbnail_path = "");

    bool upload_thumbnail(const std::string& video_id,
                          const std::string& image_path,
                          std::string& error_out);

    bool transition_broadcast(const std::string& broadcast_id,
                              const std::string& status,
                              std::string& error_out);

    std::string get_broadcast_status(const std::string& broadcast_id);

    struct ActiveBroadcast {
        std::string id;
        std::string title;
        std::string status;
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
    std::string http_upload(const std::string& url,
                            const std::string& file_path,
                            const std::string& mime_type);
};