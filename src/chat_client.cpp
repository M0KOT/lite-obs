#include <winsock2.h>
#include <ws2tcpip.h>
#include "chat_client.h"
#include <cstring>
#include <algorithm>
#pragma comment(lib, "ws2_32.lib")

ChatClient::ChatClient() {
    InitializeCriticalSection(&msg_cs);
    WSADATA wsaData;
    WSAStartup(MAKEWORD(2, 2), &wsaData);
}

ChatClient::~ChatClient() {
    disconnect();
    DeleteCriticalSection(&msg_cs);
    WSACleanup();
}

void ChatClient::set_twitch(const std::string& ch) {
    channel = ch;
    std::transform(channel.begin(), channel.end(), channel.begin(), ::tolower);
}

bool ChatClient::connect() {
    if (running || channel.empty()) return false;
    running = true;
    h_thread = CreateThread(nullptr, 0, worker_thread, this, 0, nullptr);
    return h_thread != nullptr;
}

void ChatClient::disconnect() {
    running = false;
    if (h_thread) {
        WaitForSingleObject(h_thread, 3000);
        CloseHandle(h_thread);
        h_thread = nullptr;
    }
}

std::vector<ChatMessage> ChatClient::poll_messages() {
    EnterCriticalSection(&msg_cs);
    std::vector<ChatMessage> copy = messages;
    messages.clear();
    LeaveCriticalSection(&msg_cs);
    return copy;
}

DWORD WINAPI ChatClient::worker_thread(LPVOID param) {
    ((ChatClient*)param)->run_loop();
    return 0;
}

void ChatClient::run_loop() {
    SOCKET sock = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (sock == INVALID_SOCKET) return;

    struct hostent* host = gethostbyname("irc.chat.twitch.tv");
    if (!host) { closesocket(sock); return; }

    sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(6667);
    memcpy(&addr.sin_addr, host->h_addr_list[0], host->h_length);

    if (::connect(sock, (sockaddr*)&addr, sizeof(addr)) != 0) {
        closesocket(sock);
        return;
    }

    // ТАЙМАУТ НА ЧТЕНИЕ — чтобы disconnect() не вис на recv()
    DWORD timeout = 1000;
    setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*)&timeout, sizeof(timeout));

    std::string pass_cmd = "PASS SCHMOOPIIE\r\n";
    std::string nick_cmd = "NICK justinfan" + std::to_string(rand() % 99999) + "\r\n";
    std::string join_cmd = "JOIN #" + channel + "\r\n";
    send(sock, pass_cmd.c_str(), pass_cmd.size(), 0);
    send(sock, nick_cmd.c_str(), nick_cmd.size(), 0);
    send(sock, join_cmd.c_str(), join_cmd.size(), 0);

    char buffer[4096];
    std::string leftover;

    while (running.load()) {
        int bytes = recv(sock, buffer, sizeof(buffer) - 1, 0);

        if (bytes == SOCKET_ERROR) {
            int err = WSAGetLastError();
            if (err == WSAETIMEDOUT || err == WSAEWOULDBLOCK) continue; // нормальный таймаут
            break; // реальная ошибка
        }
        if (bytes <= 0) break;

        buffer[bytes] = '\0';
        leftover += buffer;

        size_t pos = 0;
        while ((pos = leftover.find('\n')) != std::string::npos) {
            std::string line = leftover.substr(0, pos);
            leftover.erase(0, pos + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();

            if (line.find("PRIVMSG") != std::string::npos) {
                size_t name_start = line.find(':') + 1;
                size_t name_end = line.find('!', name_start);
                if (name_start != std::string::npos && name_end != std::string::npos) {
                    std::string user = line.substr(name_start, name_end - name_start);
                    size_t msg_start = line.find(':', name_end);
                    if (msg_start != std::string::npos) {
                        std::string msg = line.substr(msg_start + 1);
                        ChatMessage cm;
                        cm.username = user;
                        cm.message = msg;
                        cm.platform = "Twitch";
                        EnterCriticalSection(&msg_cs);
                        messages.push_back(cm);
                        LeaveCriticalSection(&msg_cs);
                    }
                }
            }
            if (line.find("PING") == 0) {
                std::string pong = "PONG " + line.substr(5) + "\r\n";
                send(sock, pong.c_str(), pong.size(), 0);
            }
        }
    }

    closesocket(sock);
}