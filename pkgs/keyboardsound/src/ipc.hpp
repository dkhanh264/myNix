#pragma once

#include <cstdint>
#include <filesystem>
#include <functional>
#include <string>
#include <unordered_map>

namespace ks {

class IpcServer {
 public:
  using CommandHandler = std::function<std::string(const std::string& line)>;

  IpcServer() = default;
  ~IpcServer();

  IpcServer(const IpcServer&) = delete;
  IpcServer& operator=(const IpcServer&) = delete;

  bool Start(const std::filesystem::path& socket_path,
             int epoll_fd,
             CommandHandler handler,
             std::string* error_out = nullptr);
  void Shutdown();

  bool OwnsFd(int fd) const;
  void HandleEpollEvent(int fd, std::uint32_t events);
  void BroadcastEvent(std::uint64_t total_events, const std::string& text);

 private:
  struct ClientConn {
    int fd = -1;
    bool subscriber = false;
    std::string recv_buf;
  };

  void AcceptPending();
  void CloseClient(int fd);
  static bool SendAll(int fd, const std::string& data);

  std::filesystem::path socket_path_;
  int epoll_fd_ = -1;
  int listen_fd_ = -1;
  CommandHandler handler_;
  std::unordered_map<int, ClientConn> clients_;
};

bool SendIpcCommand(const std::filesystem::path& socket_path,
                    const std::string& command,
                    std::string& response_out,
                    std::string* error_out = nullptr);

int StreamIpcMonitor(const std::filesystem::path& socket_path);

}  // namespace ks
