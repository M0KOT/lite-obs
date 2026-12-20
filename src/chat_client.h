#pragma once
#include <string>
#include <vector>
#include <atomic>
#include <windows.h>

struct ChatMessage {
    std::string username;
    std::string message;
    std::string platform;
};

class ChatClient {
public:
    ChatClient();
    ~ChatClient();

    void set_twitch(const std::string& channel);
    bool connect();
    void disconnect();
    std::vector<ChatMessage> poll_messages();

private:
    static DWORD WINAPI worker_thread(LPVOID param);
    void run_loop();
    
    std::string channel;
    std::atomic<bool> running{false};
    HANDLE h_thread = nullptr;
    
    CRITICAL_SECTION msg_cs;
    std::vector<ChatMessage> messages;
};