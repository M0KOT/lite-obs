#pragma once
#include <string>

class YouTubeOAuth {
public:
    static const char* CLIENT_ID;
    static const char* CLIENT_SECRET;
    static const int CALLBACK_PORT = 8765;

    static std::string authorize();
    static std::string get_access_token(const std::string& refresh_token);

private:
    static std::string wait_for_callback(int port, int timeout_sec);
};