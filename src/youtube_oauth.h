#pragma once
#include <string>

class YouTubeOAuth {
public:
    static std::string CLIENT_ID;
    static std::string CLIENT_SECRET;
    static const int CALLBACK_PORT = 8765;

    static void set_credentials(const std::string& client_id,
                                const std::string& client_secret);

    static std::string authorize();
    static std::string get_access_token(const std::string& refresh_token);

private:
    static std::string wait_for_callback(int port, int timeout_sec);
};