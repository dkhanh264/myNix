#include "ipc.hpp"

#include <cerrno>
#include <cstring>
#include <iostream>
#include <sys/epoll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace ks {

namespace {

bool ConnectUnixSocket(const std::filesystem::path& socket_path,
                       int& fd_out,
                       std::string* error_out) {
  const std::string path_str = socket_path.string();
  sockaddr_un addr{};
  if (path_str.size() >= sizeof(addr.sun_path)) {
    if (error_out) *error_out = "Socket path too long: " + path_str;
    return false;
  }

  const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
  if (fd < 0) {
    if (error_out) *error_out = std::strerror(errno);
    return false;
  }

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);

  if (::connect(fd, reinterpret_cast<const sockaddr*>(&addr), sizeof(addr)) <
      0) {
    if (error_out) {
      *error_out = "Cannot connect to daemon at " + path_str + ": " +
                   std::strerror(errno);
    }
    ::close(fd);
    return false;
  }

  fd_out = fd;
  return true;
}

}  // namespace

IpcServer::~IpcServer() {
  Shutdown();
}

bool IpcServer::Start(const std::filesystem::path& socket_path,
                      int epoll_fd,
                      CommandHandler handler,
                      std::string* error_out) {
  Shutdown();

  socket_path_ = socket_path;
  epoll_fd_ = epoll_fd;
  handler_ = std::move(handler);

  std::error_code ec;
  if (socket_path_.has_parent_path()) {
    std::filesystem::create_directories(socket_path_.parent_path(), ec);
  }
  std::filesystem::remove(socket_path_, ec);

  const std::string path_str = socket_path_.string();
  sockaddr_un addr{};
  if (path_str.size() >= sizeof(addr.sun_path)) {
    if (error_out) *error_out = "Socket path exceeds sun_path limit";
    return false;
  }

  listen_fd_ =
      ::socket(AF_UNIX, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0);
  if (listen_fd_ < 0) {
    if (error_out) *error_out = std::strerror(errno);
    return false;
  }

  addr.sun_family = AF_UNIX;
  std::memcpy(addr.sun_path, path_str.c_str(), path_str.size() + 1);

  if (::bind(listen_fd_, reinterpret_cast<const sockaddr*>(&addr),
             sizeof(addr)) < 0) {
    if (error_out) *error_out = std::strerror(errno);
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }

  if (::listen(listen_fd_, SOMAXCONN) < 0) {
    if (error_out) *error_out = std::strerror(errno);
    ::close(listen_fd_);
    listen_fd_ = -1;
    return false;
  }

  if (epoll_fd_ >= 0) {
    epoll_event ev{};
    ev.events = EPOLLIN;
    ev.data.fd = listen_fd_;
    if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, listen_fd_, &ev) < 0) {
      if (error_out) *error_out = std::strerror(errno);
      ::close(listen_fd_);
      listen_fd_ = -1;
      return false;
    }
  }

  return true;
}

void IpcServer::Shutdown() {
  std::vector<int> fds;
  fds.reserve(clients_.size());
  for (const auto& [fd, _] : clients_) {
    fds.push_back(fd);
  }
  for (int fd : fds) {
    CloseClient(fd);
  }

  if (listen_fd_ >= 0) {
    if (epoll_fd_ >= 0) {
      ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, listen_fd_, nullptr);
    }
    ::close(listen_fd_);
    listen_fd_ = -1;
  }

  if (!socket_path_.empty()) {
    std::error_code ec;
    std::filesystem::remove(socket_path_, ec);
    socket_path_.clear();
  }
}

bool IpcServer::OwnsFd(int fd) const {
  return (listen_fd_ >= 0 && fd == listen_fd_) || clients_.count(fd) > 0;
}

void IpcServer::HandleEpollEvent(int fd, std::uint32_t events) {
  if (fd == listen_fd_) {
    AcceptPending();
    return;
  }

  auto it = clients_.find(fd);
  if (it == clients_.end()) return;

  if (events & (EPOLLERR | EPOLLHUP)) {
    CloseClient(fd);
    return;
  }

  char buf[1024];
  for (;;) {
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        break;
      }
      CloseClient(fd);
      return;
    }
    if (n == 0) {
      CloseClient(fd);
      return;
    }
    it->second.recv_buf.append(buf, static_cast<std::size_t>(n));
    if (it->second.recv_buf.size() > 8192) {
      CloseClient(fd);
      return;
    }

    const auto nl = it->second.recv_buf.find('\n');
    if (nl != std::string::npos) {
      std::string line = it->second.recv_buf.substr(0, nl);
      if (!line.empty() && line.back() == '\r') {
        line.pop_back();
      }
      it->second.recv_buf.erase(0, nl + 1);

      if (line == "SUBSCRIBE") {
        it->second.subscriber = true;
        if (!SendAll(fd, "OK Subscribed\n")) {
          CloseClient(fd);
        }
        return;
      }

      std::string resp = handler_ ? handler_(line) : "ERR No handler\n";
      if (!resp.empty() && resp.back() != '\n') {
        resp.push_back('\n');
      }
      SendAll(fd, resp);
      CloseClient(fd);
      return;
    }
  }
}

void IpcServer::BroadcastEvent(std::uint64_t total_events,
                               const std::string& text) {
  if (clients_.empty()) return;
  const std::string msg =
      "EVENT " + std::to_string(total_events) + " " + text + "\n";

  std::vector<int> dead;
  for (const auto& [fd, conn] : clients_) {
    if (!conn.subscriber) continue;
    if (!SendAll(fd, msg)) {
      dead.push_back(fd);
    }
  }
  for (int fd : dead) {
    CloseClient(fd);
  }
}

void IpcServer::AcceptPending() {
  for (;;) {
    const int cfd = ::accept4(listen_fd_, nullptr, nullptr,
                              SOCK_NONBLOCK | SOCK_CLOEXEC);
    if (cfd < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) break;
      break;
    }
    if (epoll_fd_ >= 0) {
      epoll_event ev{};
      ev.events = EPOLLIN;
      ev.data.fd = cfd;
      if (::epoll_ctl(epoll_fd_, EPOLL_CTL_ADD, cfd, &ev) < 0) {
        ::close(cfd);
        continue;
      }
    }
    clients_.emplace(cfd, ClientConn{cfd, false, {}});
  }
}

void IpcServer::CloseClient(int fd) {
  if (epoll_fd_ >= 0) {
    ::epoll_ctl(epoll_fd_, EPOLL_CTL_DEL, fd, nullptr);
  }
  ::close(fd);
  clients_.erase(fd);
}

bool IpcServer::SendAll(int fd, const std::string& data) {
  std::size_t sent = 0;
  while (sent < data.size()) {
    const ssize_t n = ::send(fd, data.data() + sent, data.size() - sent,
                             MSG_NOSIGNAL);
    if (n < 0) {
      if (errno == EAGAIN || errno == EWOULDBLOCK) {
        continue;
      }
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }
  return true;
}

bool SendIpcCommand(const std::filesystem::path& socket_path,
                    const std::string& command,
                    std::string& response_out,
                    std::string* error_out) {
  int fd = -1;
  if (!ConnectUnixSocket(socket_path, fd, error_out)) {
    return false;
  }

  std::string wire = command;
  if (wire.empty() || wire.back() != '\n') {
    wire.push_back('\n');
  }

  std::size_t sent = 0;
  while (sent < wire.size()) {
    const ssize_t n =
        ::send(fd, wire.data() + sent, wire.size() - sent, MSG_NOSIGNAL);
    if (n <= 0) {
      if (error_out) *error_out = "Failed writing IPC command";
      ::close(fd);
      return false;
    }
    sent += static_cast<std::size_t>(n);
  }

  response_out.clear();
  char buf[1024];
  for (;;) {
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n < 0) {
      if (errno == EINTR) continue;
      if (error_out) *error_out = std::strerror(errno);
      ::close(fd);
      return false;
    }
    if (n == 0) break;
    response_out.append(buf, static_cast<std::size_t>(n));
  }

  ::close(fd);
  return true;
}

int StreamIpcMonitor(const std::filesystem::path& socket_path) {
  int fd = -1;
  std::string err;
  if (!ConnectUnixSocket(socket_path, fd, &err)) {
    std::cerr << err << "\n";
    return 1;
  }

  const char sub[] = "SUBSCRIBE\n";
  if (::send(fd, sub, sizeof(sub) - 1, MSG_NOSIGNAL) < 0) {
    std::cerr << "Failed subscribing to daemon monitor\n";
    ::close(fd);
    return 1;
  }

  std::string line_buf;
  char buf[1024];
  bool first_ack = true;
  for (;;) {
    const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
    if (n < 0) {
      if (errno == EINTR) break;
      break;
    }
    if (n == 0) break;

    line_buf.append(buf, static_cast<std::size_t>(n));
    for (;;) {
      const auto nl = line_buf.find('\n');
      if (nl == std::string::npos) break;
      std::string line = line_buf.substr(0, nl);
      line_buf.erase(0, nl + 1);
      if (first_ack && line == "OK Subscribed") {
        first_ack = false;
        std::cout << "Live monitor attached (Ctrl+C to exit)...\n"
                  << std::flush;
        continue;
      }
      if (line.rfind("EVENT ", 0) == 0) {
        std::cout << "[" << line.substr(6) << "]\n" << std::flush;
      } else {
        std::cout << line << "\n" << std::flush;
      }
    }
  }

  ::close(fd);
  return 0;
}

}  // namespace ks
