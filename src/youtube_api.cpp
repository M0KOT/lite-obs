#include "youtube_api.h"
#include <curl/curl.h>
#include <nlohmann/json.hpp>
#include <chrono>
#include <cstring>
#include <fstream>
#include <cctype>

using json = nlohmann::json;

static size_t write_callback(void* contents, size_t size, size_t nmemb, std::string* userp) {
    size_t total_size = size * nmemb;
    userp->append((char*)contents, total_size);
    return total_size;
}

YouTubeAPI::YouTubeAPI() {
    curl_global_init(CURL_GLOBAL_DEFAULT);
}

YouTubeAPI::~YouTubeAPI() {
    curl_global_cleanup();
}

void YouTubeAPI::set_credentials(const std::string& cid,
                                 const std::string& csecret,
                                 const std::string& rtoken) {
    client_id = cid;
    client_secret = csecret;
    refresh_token = rtoken;
    access_token.clear();
    token_expires_at = 0;
}

bool YouTubeAPI::refresh_access_token() {
    if (client_id.empty() || client_secret.empty() || refresh_token.empty()) {
        return false;
    }

    auto now = std::chrono::system_clock::now();
    long long now_sec = std::chrono::duration_cast<std::chrono::seconds>(
        now.time_since_epoch()).count();
    if (!access_token.empty() && now_sec < token_expires_at - 60) {
        return true;
    }

    std::string url = "https://oauth2.googleapis.com/token";
    std::string post_data =
        "client_id=" + client_id +
        "&client_secret=" + client_secret +
        "&refresh_token=" + refresh_token +
        "&grant_type=refresh_token";

    CURL* curl = curl_easy_init();
    if (!curl) return false;

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, post_data.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_SSL_VERIFYPEER, 1L);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 10L);

    CURLcode res = curl_easy_perform(curl);
    curl_easy_cleanup(curl);

    if (res != CURLE_OK) return false;

    try {
        json j = json::parse(response);
        if (j.contains("access_token")) {
            access_token = j["access_token"].get<std::string>();
            long expires_in = j.value("expires_in", 3600);
            token_expires_at = now_sec + expires_in;
            return true;
        }
    } catch (...) {}

    return false;
}

std::string YouTubeAPI::http_get(const std::string& url) {
    if (!refresh_access_token()) return "";

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, ("Authorization: Bearer " + access_token).c_str());

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    return response;
}

std::string YouTubeAPI::http_post(const std::string& url, const std::string& json_body,
                                  const std::string& content_type) {
    if (!refresh_access_token()) return "";

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, ("Authorization: Bearer " + access_token).c_str());
    headers = curl_slist_append(headers, ("Content-Type: " + content_type).c_str());

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_body.c_str());
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 15L);

    curl_easy_perform(curl);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    return response;
}

std::string YouTubeAPI::http_upload(const std::string& url,
                                    const std::string& file_path,
                                    const std::string& mime_type) {
    if (!refresh_access_token()) return "";

    CURL* curl = curl_easy_init();
    if (!curl) return "";

    struct curl_slist* headers = nullptr;
    headers = curl_slist_append(headers, ("Authorization: Bearer " + access_token).c_str());

    std::string response;
    curl_easy_setopt(curl, CURLOPT_URL, url.c_str());
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_POST, 1L);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, write_callback);
    curl_easy_setopt(curl, CURLOPT_WRITEDATA, &response);
    curl_easy_setopt(curl, CURLOPT_TIMEOUT, 30L);

    curl_mime* mime = curl_mime_init(curl);
    curl_mimepart* part = curl_mime_addpart(mime);
    curl_mime_name(part, "image");
    curl_mime_filedata(part, file_path.c_str());
    curl_mime_type(part, mime_type.c_str());
    curl_easy_setopt(curl, CURLOPT_MIMEPOST, mime);

    curl_easy_perform(curl);

    curl_mime_free(mime);
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);

    return response;
}

bool YouTubeAPI::upload_thumbnail(const std::string& video_id,
                                  const std::string& image_path,
                                  std::string& error_out) {
    if (video_id.empty() || image_path.empty()) {
        error_out = "Empty video_id or image_path";
        return false;
    }

    std::ifstream f(image_path, std::ios::binary | std::ios::ate);
    if (!f) {
        error_out = "Cannot open thumbnail file";
        return false;
    }
    auto sz = f.tellg();
    f.close();
    if (sz > 2 * 1024 * 1024) {
        error_out = "Thumbnail exceeds 2 MB limit";
        return false;
    }

    std::string mime = "image/jpeg";
    if (image_path.size() > 4) {
        std::string ext = image_path.substr(image_path.size() - 4);
        for (auto& c : ext) c = (char)tolower((unsigned char)c);
        if (ext == ".png") mime = "image/png";
    }

    std::string url = "https://www.googleapis.com/upload/youtube/v3/thumbnails/set"
                      "?videoId=" + video_id + "&uploadType=multipart";

    std::string response = http_upload(url, image_path, mime);

    try {
        json j = json::parse(response);
        if (j.contains("error")) {
            error_out = j["error"]["message"].get<std::string>();
            return false;
        }
        return true;
    } catch (...) {
        error_out = "Failed to parse thumbnail response";
        return false;
    }
}

bool YouTubeAPI::transition_broadcast(const std::string& broadcast_id,
                                      const std::string& status,
                                      std::string& error_out) {
    if (broadcast_id.empty() || status.empty()) {
        error_out = "Empty broadcast_id or status";
        return false;
    }

    std::string url = "https://www.googleapis.com/youtube/v3/liveBroadcasts/transition"
                      "?broadcastStatus=" + status +
                      "&id=" + broadcast_id +
                      "&part=status";

    std::string response = http_post(url, "{}");

    try {
        json j = json::parse(response);
        if (j.contains("error")) {
            error_out = j["error"]["message"].get<std::string>();
            return false;
        }
        return true;
    } catch (...) {
        error_out = "Failed to parse transition response";
        return false;
    }
}

std::string YouTubeAPI::get_broadcast_status(const std::string& broadcast_id) {
    if (broadcast_id.empty()) return "";

    std::string url = "https://www.googleapis.com/youtube/v3/liveBroadcasts"
                      "?part=status&id=" + broadcast_id;
    std::string response = http_get(url);

    try {
        json j = json::parse(response);
        if (j.contains("items") && !j["items"].empty()) {
            auto& item = j["items"][0];
            if (item.contains("status") && item["status"].contains("lifeCycleStatus")) {
                return item["status"]["lifeCycleStatus"].get<std::string>();
            }
        }
    } catch (...) {}
    return "";
}

YouTubeAPI::BroadcastInfo YouTubeAPI::create_broadcast(
    const std::string& title,
    const std::string& description,
    bool auto_start,
    bool auto_stop,
    const std::string& thumbnail_path) {

    BroadcastInfo info;
    info.success = false;
    info.rtmp_url = "rtmp://a.rtmp.youtube.com/live2";

    if (!refresh_access_token()) {
        info.error_message = "Failed to authenticate. Check credentials.";
        return info;
    }

    // 1. liveStream
    {
        json stream_json;
        stream_json["snippet"]["title"] = title + " - Stream";
        stream_json["cdn"]["frame_rate"] = "60fps";
        stream_json["cdn"]["ingestion_type"] = "rtmp";
        stream_json["cdn"]["resolution"] = "1080p";

        std::string response = http_post(
            "https://www.googleapis.com/youtube/v3/liveStreams?part=snippet,cdn",
            stream_json.dump());

        try {
            json j = json::parse(response);
            if (j.contains("id")) {
                info.stream_id = j["id"].get<std::string>();
                if (j.contains("cdn") && j["cdn"].contains("ingestionInfo")) {
                    info.stream_key = j["cdn"]["ingestionInfo"]["streamName"].get<std::string>();
                }
            } else if (j.contains("error")) {
                info.error_message = j["error"]["message"].get<std::string>();
                return info;
            }
        } catch (...) {
            info.error_message = "Failed to parse stream creation response";
            return info;
        }
    }
    if (info.stream_id.empty()) {
        info.error_message = "Failed to create live stream";
        return info;
    }

    // 2. liveBroadcast
    {
        json broadcast_json;
        broadcast_json["snippet"]["title"] = title;
        broadcast_json["snippet"]["description"] = description;

        auto start_tp = std::chrono::system_clock::now() + std::chrono::seconds(60);
        auto time_t_now = std::chrono::system_clock::to_time_t(start_tp);
        char time_buf[64];
        std::strftime(time_buf, sizeof(time_buf), "%Y-%m-%dT%H:%M:%SZ", std::gmtime(&time_t_now));
        broadcast_json["snippet"]["scheduledStartTime"] = std::string(time_buf);

        broadcast_json["status"]["privacyStatus"] = "public";
        broadcast_json["contentDetails"]["enableAutoStart"] = auto_start;
        broadcast_json["contentDetails"]["enableAutoStop"] = auto_stop;
        broadcast_json["contentDetails"]["recordFromStart"] = true;

        std::string response = http_post(
            "https://www.googleapis.com/youtube/v3/liveBroadcasts?part=snippet,contentDetails,status",
            broadcast_json.dump());

        try {
            json j = json::parse(response);
            if (j.contains("id")) {
                info.broadcast_id = j["id"].get<std::string>();
                info.title = title;
            } else if (j.contains("error")) {
                info.error_message = j["error"]["message"].get<std::string>();
                return info;
            }
        } catch (...) {
            info.error_message = "Failed to parse broadcast creation response";
            return info;
        }
    }
    if (info.broadcast_id.empty()) {
        info.error_message = "Failed to create broadcast";
        return info;
    }

    // 3. bind
    {
        std::string bind_url =
            "https://www.googleapis.com/youtube/v3/liveBroadcasts/bind"
            "?part=id&id=" + info.broadcast_id +
            "&streamId=" + info.stream_id;

        std::string response = http_post(bind_url, "{}");
        try {
            json j = json::parse(response);
            if (j.contains("id") && j["id"].get<std::string>() == info.broadcast_id) {
                info.success = true;
            } else if (j.contains("error")) {
                info.error_message = j["error"]["message"].get<std::string>();
            }
        } catch (...) {
            info.error_message = "Failed to bind broadcast and stream";
        }
    }

    if (!info.success) return info;

    // 4. thumbnail
    if (!thumbnail_path.empty()) {
        std::string thumb_err;
        if (!upload_thumbnail(info.broadcast_id, thumbnail_path, thumb_err)) {
            info.error_message = "Broadcast created, but thumbnail upload failed: " + thumb_err;
        }
    }

    // 5. watch URL
    info.watch_url = "https://www.youtube.com/watch?v=" + info.broadcast_id;

    return info;
}

std::vector<YouTubeAPI::ActiveBroadcast> YouTubeAPI::list_broadcasts() {
    std::vector<ActiveBroadcast> result;

    std::string response = http_get(
        "https://www.googleapis.com/youtube/v3/liveBroadcasts?part=snippet,status&mine=true&maxResults=10");

    try {
        json j = json::parse(response);
        if (j.contains("items")) {
            for (const auto& item : j["items"]) {
                ActiveBroadcast b;
                if (item.contains("id")) b.id = item["id"].get<std::string>();
                if (item.contains("snippet") && item["snippet"].contains("title")) {
                    b.title = item["snippet"]["title"].get<std::string>();
                }
                if (item.contains("status") && item["status"].contains("lifeCycleStatus")) {
                    b.status = item["status"]["lifeCycleStatus"].get<std::string>();
                }
                result.push_back(b);
            }
        }
    } catch (...) {}

    return result;
}