// Darwin Internet sockets and Network.framework's network path queries.
#include <arpa/inet.h>
#include <fcntl.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <netinet/tcp.h>
#include <sys/eventfd.h>
#include <sys/random.h>
#include <sys/socket.h>
#include <sys/uio.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

#include "darwin.h"
#include "gen/trap_names.inc"
#include "kevent.h"
#include "log.h"
#include "memobj.h"
#include "path.h"
#include "trap.h"
#include "vm.h"

namespace idroid { extern char g_exe_path[1024]; }

namespace idroid::trap {
namespace {
using namespace idroid::gen;
namespace d = idroid::darwin;

template <typename T>
T* gp(uint64_t addr) { return reinterpret_cast<T*>(addr); }
Sys host(long r) { return r < 0 ? Sys::fail(d::err(errno)) : Sys::ok(static_cast<uint64_t>(r)); }

constexpr uint32_t kInterfaceIndex = 4;
constexpr int kIpOutIf = 0x25e0;

// Tracks inert PF_SYSTEM control socketpairs so blocking sends cannot hang if their
// unread peer buffer fills.
constexpr int kInertBits = 1024;
std::atomic<uint64_t> g_inert_ctl[kInertBits / 64];

void set_inert_ctl(int fd, bool v) {
  if (fd < 0 || fd >= kInertBits) return;
  uint64_t bit = 1ull << (fd & 63);
  if (v) g_inert_ctl[fd >> 6].fetch_or(bit, std::memory_order_relaxed);
  else g_inert_ctl[fd >> 6].fetch_and(~bit, std::memory_order_relaxed);
}

bool is_inert_ctl(int fd) {
  return fd >= 0 && fd < kInertBits &&
         (g_inert_ctl[fd >> 6].load(std::memory_order_relaxed) & (1ull << (fd & 63))) != 0;
}

bool fill_random(uint8_t* dst, size_t n) {
  uint8_t tmp[16];
  if (n > sizeof tmp) return false;
  size_t got = 0;
  while (got < n) {
    ssize_t r = getrandom(tmp + got, n - got, 0);
    if (r < 0) {
      if (errno == EINTR) continue;
      return false;
    }
    got += static_cast<size_t>(r);
  }
  memcpy(dst, tmp, n);
  return true;
}

// IPv4 and IPv6 have the same layout after Darwin's length and family bytes.
struct Address {
  sockaddr_storage storage{};
  socklen_t len = sizeof storage;

  sockaddr* ptr() { return reinterpret_cast<sockaddr*>(&storage); }

  int read(uint64_t addr, uint32_t size) {
    if (size < 2) return d::EINVAL_;
    if (!vm::range_in_guest(addr, size)) return d::EFAULT_;
    auto* src = gp<uint8_t>(addr);
    int family = src[1] == 2 ? AF_INET : src[1] == 30 ? AF_INET6 : AF_UNSPEC;
    if (!family) return d::EAFNOSUPPORT_;
    len = family == AF_INET ? sizeof(sockaddr_in) : sizeof(sockaddr_in6);
    if (size < len) return d::EINVAL_;
    memcpy(&storage, src, len);
    storage.ss_family = family;
    return 0;
  }

  void write(void* dst, uint32_t* size) {
    if (storage.ss_family != AF_INET && storage.ss_family != AF_INET6) {
      *size = 0;
      return;
    }
    uint8_t family = storage.ss_family == AF_INET ? 2 : 30;
    auto* bytes = reinterpret_cast<uint8_t*>(&storage);
    bytes[0] = len;
    bytes[1] = family;
    memcpy(dst, bytes, std::min(*size, len));
    *size = len;
  }
};

int message_flags(uint32_t flags) {
  return ((flags & 2) ? MSG_PEEK : 0) | ((flags & 0x40) ? MSG_WAITALL : 0) |
         ((flags & 0x80) ? MSG_DONTWAIT : 0);
}

// Darwin's msghdr has 32-bit vector and control lengths. The iovec array
// itself has the native arm64 layout. No Darwin control messages pass to Linux.
Sys socket_message(int fd, uint64_t addr, int flags, bool receive) {
  struct Header {
    uint64_t name;
    uint32_t name_len;
    iovec* iov;
    int32_t count;
    uint64_t control;
    uint32_t control_len, flags;
  };
  if (!vm::range_in_guest(addr, sizeof(Header))) return Sys::fail(d::EFAULT_);
  auto& h = *gp<Header>(addr);
  if (h.count < 0 || h.count > 1024) return Sys::fail(d::EINVAL_);
  if (h.count > 0) {
    uint64_t iov_addr = reinterpret_cast<uint64_t>(h.iov);
    if (!vm::range_in_guest(iov_addr, static_cast<uint64_t>(h.count) * sizeof(iovec)))
      return Sys::fail(d::EFAULT_);
    for (int32_t i = 0; i < h.count; ++i) {
      uint64_t base = reinterpret_cast<uint64_t>(h.iov[i].iov_base);
      if (h.iov[i].iov_len && !vm::range_in_guest(base, h.iov[i].iov_len))
        return Sys::fail(d::EFAULT_);
    }
  }
  msghdr msg{};
  msg.msg_iov = h.iov;
  msg.msg_iovlen = h.count;
  Address peer;
  if (h.name) {
    if (receive) {
      if (!vm::range_in_guest(h.name, std::min(h.name_len, 28u))) return Sys::fail(d::EFAULT_);
    } else if (int e = peer.read(h.name, h.name_len)) {
      return Sys::fail(e);
    }
    msg.msg_name = peer.ptr();
    msg.msg_namelen = peer.len;
  }
  if (!receive) {
    if (h.control_len) return Sys::fail(d::ENOTSUP_);
    int sflags = flags | MSG_NOSIGNAL | (is_inert_ctl(fd) ? MSG_DONTWAIT : 0);
    return host(sendmsg(fd, &msg, sflags));
  }
  ssize_t r = recvmsg(fd, &msg, flags);
  if (r < 0 && errno == EFAULT) {
    bool prepared = false;
    for (int32_t i = 0; i < h.count; ++i) {
      if (h.iov[i].iov_len &&
          memobj::prepare_write(reinterpret_cast<uint64_t>(h.iov[i].iov_base), h.iov[i].iov_len))
        prepared = true;
    }
    if (prepared) r = recvmsg(fd, &msg, flags);
  }
  if (r < 0) return Sys::fail(d::err(errno));
  if (h.name) {
    peer.len = msg.msg_namelen;
    peer.write(gp<void>(h.name), &h.name_len);
  }
  h.control_len = 0;
  h.flags = ((msg.msg_flags & MSG_OOB) ? 0x1u : 0u) |
            ((msg.msg_flags & MSG_EOR) ? 0x8u : 0u) |
            ((msg.msg_flags & MSG_TRUNC) ? 0x10u : 0u);
  return Sys::ok(r);
}

Sys open_socket(int domain, int type, int protocol) {
  if (domain == 2 || domain == 30) {
    if ((type != SOCK_STREAM && type != SOCK_DGRAM) ||
        (protocol && protocol != IPPROTO_TCP && protocol != IPPROTO_UDP))
      return Sys::fail(d::EPROTONOSUPPORT_);
    int fd = socket(domain == 2 ? AF_INET : AF_INET6, type, protocol);
    if (fd >= 0) set_inert_ctl(fd, false);
    return host(fd);
  }
  // PF_SYSTEM: configd needs an event socket even when no events arrive.
  if (domain == 32 && protocol == 1) {
    int fd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
    if (fd >= 0) set_inert_ctl(fd, false);
    return host(fd);
  }
  if (domain == 32 && protocol == 2) {
    // Keep the other end of the inert kernel control socket outside the guest's fd range.
    int pair[2];
    if (socketpair(AF_UNIX, SOCK_DGRAM | SOCK_CLOEXEC, 0, pair)) return Sys::fail(d::err(errno));
    int keep = fcntl(pair[1], F_DUPFD_CLOEXEC, 900);
    close(pair[1]);
    if (keep < 0) { close(pair[0]); return Sys::fail(d::EMFILE_); }
    set_inert_ctl(pair[0], true);
    return Sys::ok(pair[0]);
  }
  ILOG(kMissing, "socket domain %d type %d protocol %d", domain, type, protocol);
  return Sys::fail(d::EAFNOSUPPORT_);
}

// Whether a connection's peer is this device itself: 127.0.0.0/8, ::1, or the former mapped
// into IPv6.
bool loopback(const sockaddr_storage& ss) {
  if (ss.ss_family == AF_INET)
    return (ntohl(reinterpret_cast<const sockaddr_in&>(ss).sin_addr.s_addr) >> 24) == 127;
  if (ss.ss_family == AF_INET6) {
    const in6_addr& a6 = reinterpret_cast<const sockaddr_in6&>(ss).sin6_addr;
    return IN6_IS_ADDR_LOOPBACK(&a6) || (IN6_IS_ADDR_V4MAPPED(&a6) && a6.s6_addr[12] == 127);
  }
  return true;  // not an Internet socket: nothing arrives from outside
}

// Listening sockets take connections from inside the device only. The firmware's launchd
// listens for lockdownd (62078) and remote pairing on every interface; on the Android device
// that would put them on its Wi-Fi. Bound to the loopback interface where the host allows it
// (unprivileged since Linux 5.7), so that nothing from outside is even queued; accept_socket
// turns away what arrives where it does not.
Sys listen_socket(int fd, int backlog) {
  int domain = 0;
  socklen_t len = sizeof domain;
  if (!getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &len) && (domain == AF_INET || domain == AF_INET6) &&
      setsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, "lo", 3) != 0)
    ILOG(kMissing, "listen fd %d: not bound to the loopback interface (%s)", fd, strerror(errno));
  return host(listen(fd, backlog));
}

// (fd, sockaddr* peer, socklen_t* len)
Sys accept_socket(int fd, uint64_t dst, uint64_t len) {
  if (dst && (!vm::range_in_guest(len, 4) || !vm::range_in_guest(dst, std::min(*gp<uint32_t>(len), 28u))))
    return Sys::fail(d::EFAULT_);
  Address peer;
  int conn = accept(fd, peer.ptr(), &peer.len);
  if (conn < 0) return Sys::fail(d::err(errno));
  // Through the loopback interface everything is the device's own, whatever address it used.
  char dev[16] = {};
  socklen_t dev_len = sizeof dev;
  bool local = !getsockopt(fd, SOL_SOCKET, SO_BINDTODEVICE, dev, &dev_len) && !strcmp(dev, "lo");
  if (!local && !loopback(peer.storage)) {
    close(conn);
    return Sys::fail(d::err(ECONNABORTED));
  }
  set_inert_ctl(conn, false);
  kevent::socket_connecting(conn);
  // Darwin's new socket has the listener's O_NONBLOCK; Linux's starts without.
  int flags = fcntl(fd, F_GETFL);
  if (flags >= 0 && (flags & O_NONBLOCK)) fcntl(conn, F_SETFL, fcntl(conn, F_GETFL) | O_NONBLOCK);
  if (dst) peer.write(gp<void>(dst), gp<uint32_t>(len));
  return Sys::ok(static_cast<uint64_t>(conn));
}

Sys connect_socket(int fd, Address& dst) {
  Sys result = host(connect(fd, dst.ptr(), dst.len));
  if (!result.err || result.err == d::EINPROGRESS_) kevent::socket_connecting(fd);
  return result;
}

Sys socket_option(int fd, const uint64_t* a, bool get) {
  int level = a[1], opt = a[2];
  int domain;
  socklen_t domain_len = sizeof domain;
  if (getsockopt(fd, SOL_SOCKET, SO_DOMAIN, &domain, &domain_len) < 0) {
    if (errno == EBADF) return Sys::fail(d::EBADF_);
    // Non-socket descriptors (e.g. eventfd for PF_SYSTEM): advisory options.
    if (get && a[3] && a[4]) {
      if (!vm::range_in_guest(a[4], sizeof(uint32_t))) return Sys::fail(d::EFAULT_);
      uint32_t n = std::min(*gp<uint32_t>(a[4]), 4096u);
      if (n && !vm::range_in_guest(a[3], n)) return Sys::fail(d::EFAULT_);
      if (n) memset(gp<void>(a[3]), 0, n);
    }
    return Sys::ok();
  }
  if (domain != AF_INET && domain != AF_INET6) {
    // Local socket pairs and inert control sockets have advisory options.
    if (get && a[3] && a[4]) {
      if (!vm::range_in_guest(a[4], sizeof(uint32_t))) return Sys::fail(d::EFAULT_);
      uint32_t n = std::min(*gp<uint32_t>(a[4]), 4096u);
      if (n && !vm::range_in_guest(a[3], n)) return Sys::fail(d::EFAULT_);
      if (n) memset(gp<void>(a[3]), 0, n);
    }
    return Sys::ok();
  }
  const bool out_if = get && level == IPPROTO_IP && opt == kIpOutIf;
  bool nosigpipe = false;
  bool is_timeval = false;
  if (level == 0xffff) {
    level = SOL_SOCKET;
    switch (opt) {
      case 4: opt = SO_REUSEADDR; break;
      case 8: opt = SO_KEEPALIVE; break;
      case 0x20: opt = SO_BROADCAST; break;
      case 0x200: opt = SO_REUSEPORT; break;
      case 0x1001: opt = SO_SNDBUF; break;
      case 0x1002: opt = SO_RCVBUF; break;
      case 0x1005: opt = SO_SNDTIMEO; is_timeval = true; break;
      case 0x1006: opt = SO_RCVTIMEO; is_timeval = true; break;
      case 0x1007: opt = SO_ERROR; break;
      case 0x1008: opt = SO_TYPE; break;
      case 0x1022:
        if (!get) return Sys::ok();  // send uses MSG_NOSIGNAL
        nosigpipe = true;
        break;
      default: return Sys::fail(d::ENOPROTOOPT_);
    }
  } else if (level == IPPROTO_IP && opt == 3) {
    opt = IP_TOS;
  } else if (level == IPPROTO_TCP && opt == 1) {
    opt = TCP_NODELAY;
  } else if (level == IPPROTO_IPV6 && opt == 27) {
    opt = IPV6_V6ONLY;
  } else if (!out_if) {
    return Sys::fail(d::ENOPROTOOPT_);
  }
  // Darwin arm64 struct timeval has 32-bit tv_usec + 4-byte padding; Linux uses 64-bit tv_usec.
  struct DarwinTimeval { int64_t sec; int32_t usec; int32_t pad; };
  static_assert(sizeof(DarwinTimeval) == 16);
  if (is_timeval) {
    if (!get) {
      if (a[4] != sizeof(DarwinTimeval)) return Sys::fail(d::EINVAL_);
      if (!vm::range_in_guest(a[3], sizeof(DarwinTimeval))) return Sys::fail(d::EFAULT_);
      DarwinTimeval dtv;
      memcpy(&dtv, gp<void>(a[3]), sizeof dtv);
      timeval ltv{dtv.sec, dtv.usec};
      return host(setsockopt(fd, level, opt, &ltv, sizeof ltv));
    }
    if (!vm::range_in_guest(a[4], sizeof(socklen_t))) return Sys::fail(d::EFAULT_);
    auto* len = gp<socklen_t>(a[4]);
    if (*len < sizeof(DarwinTimeval)) return Sys::fail(d::EINVAL_);
    if (!vm::range_in_guest(a[3], sizeof(DarwinTimeval))) return Sys::fail(d::EFAULT_);
    timeval ltv{};
    socklen_t llen = sizeof ltv;
    if (getsockopt(fd, level, opt, &ltv, &llen) < 0) return Sys::fail(d::err(errno));
    DarwinTimeval dtv{ltv.tv_sec, static_cast<int32_t>(ltv.tv_usec), 0};
    memcpy(gp<void>(a[3]), &dtv, sizeof dtv);
    *len = sizeof dtv;
    return Sys::ok();
  }
  if (!get) {
    if (a[4] && !vm::range_in_guest(a[3], a[4])) return Sys::fail(d::EFAULT_);
    return host(setsockopt(fd, level, opt, gp<void>(a[3]), a[4]));
  }
  if (!vm::range_in_guest(a[4], sizeof(socklen_t))) return Sys::fail(d::EFAULT_);
  auto* len = gp<socklen_t>(a[4]);
  if (out_if || nosigpipe || (level == SOL_SOCKET && opt == SO_ERROR)) {
    if (!vm::range_in_guest(a[3], sizeof(int))) return Sys::fail(d::EFAULT_);
    if (*len < sizeof(int)) return Sys::fail(d::EINVAL_);
    int value = 0;
    *len = sizeof value;
    if (nosigpipe) {
      value = 1;
    } else if (out_if) {
      // Network.framework associates a connected socket with its NECP path.
      sockaddr_storage peer{};
      socklen_t size = sizeof peer;
      if (!getpeername(fd, reinterpret_cast<sockaddr*>(&peer), &size)) value = kInterfaceIndex;
      else if (errno != ENOTCONN) return Sys::fail(d::err(errno));
    } else {
      if (getsockopt(fd, level, opt, &value, len) < 0) return Sys::fail(d::err(errno));
      if (value) value = d::err(value);
    }
    *gp<int>(a[3]) = value;
    return Sys::ok();
  }
  if (*len && !vm::range_in_guest(a[3], *len)) return Sys::fail(d::EFAULT_);
  return host(getsockopt(fd, level, opt, gp<void>(a[3]), len));
}

// A UDP connect selects a route without sending any packets.
bool ipv4_route(sockaddr_in* local = nullptr) {
  int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return false;
  sockaddr_in dst{};
  dst.sin_family = AF_INET;
  dst.sin_port = htons(80);
  dst.sin_addr.s_addr = htonl(0xc0000201);
  bool ok = connect(fd, reinterpret_cast<sockaddr*>(&dst), sizeof dst) == 0;
  if (ok && local) {
    socklen_t len = sizeof *local;
    ok = getsockname(fd, reinterpret_cast<sockaddr*>(local), &len) == 0 && len == sizeof *local;
  }
  close(fd);
  return ok;
}

// Darwin routing message v5 / NET_RT_IFLIST. Report the same virtual links as NECP;
// take address values from the host rather than publishing Linux link names or MACs.
struct IfList {
  struct Header {
    uint16_t len;
    uint8_t version, type;
    uint32_t addrs, flags;
    uint16_t index, pad;
  };
  struct Info {
    Header header;
    uint8_t type, prefix[7];
    uint32_t mtu, unused[21];
  };
  struct Addr {
    Header header;
    uint32_t metric;
  };
  struct LinkAddr {
    uint8_t len, family;
    uint16_t index;
    uint8_t type, nlen, alen, slen;
    char name[12];
  };
  static_assert(sizeof(Info) == 112 && sizeof(Addr) == 20 && sizeof(LinkAddr) == 20);

  uint8_t bytes[2048]{};
  size_t size = 0;
  template <class T> void append(const T& v) {
    memcpy(bytes + size, &v, sizeof v);
    size += sizeof v;
  }

  void link(uint16_t index, uint32_t flags, uint8_t type, uint32_t mtu, const char (&name)[4]) {
    Info info{};
    info.header = {sizeof(Info) + sizeof(LinkAddr), 5, 0x0e, 0x10, flags, index, 0};
    info.type = type;
    info.mtu = mtu;
    LinkAddr link{sizeof(LinkAddr), 18, index, type, 3, 0, 0, {}};
    memcpy(link.name, name, 3);
    append(info);
    append(link);
  }

  void address(uint16_t index, uint32_t flags, const sockaddr* addr, const sockaddr* mask,
               const sockaddr_in* peer = nullptr) {
    constexpr int kInet6 = 30;
    uint8_t raw[28]{}, raw_mask[28]{}, raw_peer[16]{};
    const auto family = addr->sa_family;
    const size_t len = family == AF_INET ? 16 : 28;
    const bool have_mask = mask && mask->sa_family == family;
    const bool have_peer = family == AF_INET && peer;
    const uint16_t msg_len = sizeof(Addr) + len * (1 + have_mask + have_peer);
    if (msg_len > sizeof bytes - size) return;
    raw[0] = raw_mask[0] = len;
    raw[1] = raw_mask[1] = family == AF_INET ? 2 : kInet6;
    if (family == AF_INET) {
      memcpy(raw + 4, &reinterpret_cast<const sockaddr_in*>(addr)->sin_addr, 4);
      if (have_mask) memcpy(raw_mask + 4, &reinterpret_cast<const sockaddr_in*>(mask)->sin_addr, 4);
      if (have_peer) {
        raw_peer[0] = sizeof raw_peer;
        raw_peer[1] = 2;
        memcpy(raw_peer + 4, &peer->sin_addr, 4);
      }
    } else {
      auto* sin6 = reinterpret_cast<const sockaddr_in6*>(addr);
      memcpy(raw + 8, &sin6->sin6_addr, 16);
      if (sin6->sin6_scope_id) { uint32_t scope = index; memcpy(raw + 24, &scope, 4); }
      if (have_mask) memcpy(raw_mask + 8, &reinterpret_cast<const sockaddr_in6*>(mask)->sin6_addr, 16);
    }
    const uint32_t addrs = 0x20 | (have_mask ? 0x04 : 0) | (have_peer ? 0x80 : 0);
    Addr hdr{{msg_len, 5, 0x0c, addrs, flags, index, 0}, 0};
    append(hdr);
    if (have_mask) { memcpy(bytes + size, raw_mask, len); size += len; }
    memcpy(bytes + size, raw, len);
    size += len;
    if (have_peer) { memcpy(bytes + size, raw_peer, sizeof raw_peer); size += sizeof raw_peer; }
  }
};

Sys necp_action(const uint64_t* a) {
  if (fcntl(static_cast<int>(a[0]), F_GETFD) < 0) return Sys::fail(d::EBADF_);
  auto* id = gp<uint8_t>(a[2]);
  auto* buf = gp<uint8_t>(a[4]);
  size_t size = a[5];
  if (a[3] && !vm::range_in_guest(a[2], a[3])) return Sys::fail(d::EFAULT_);
  if (size && !vm::range_in_guest(a[4], size)) return Sys::fail(d::EFAULT_);
  if (a[1] == 9) {  // COPY_INTERFACE
    struct Interface {
      char name[16];
      uint32_t index, generation, type, delegate, flags, mtu;
    };
    if (a[3] != 4 || size < sizeof(Interface)) return Sys::fail(d::EINVAL_);
    uint32_t req_index = 0;
    memcpy(&req_index, id, sizeof req_index);
    Interface iface{};
    if (req_index == kInterfaceIndex) iface = {"en0", kInterfaceIndex, 1, 3, 0, 0x1400, 1500};
    else if (req_index == 1) iface = {"lo0", 1, 1, 1, 0, 0, 16384};
    else return Sys::fail(d::ENOENT_);
    memset(buf, 0, size);
    memcpy(buf, &iface, sizeof iface);
    return Sys::ok();
  }
  if (a[3] != 16) return Sys::fail(d::EINVAL_);
  switch (a[1]) {
    case 1:  // ADD
      if (!fill_random(id, 16)) return Sys::fail(d::EIO_);
      id[9] &= ~1;
      return Sys::ok();
    case 2: case 18: return Sys::ok();
    case 4: case 16: case 26: {
      static constexpr uint8_t empty[16]{};
      if (!memcmp(id, empty, 16)) return Sys::fail(d::ENOENT_);
      // NECP results use packed TLVs with a one-byte type and a native 32-bit length.
      struct __attribute__((packed)) Field { uint8_t type; uint32_t length, value; };
      bool up = ipv4_route();
      Field result[] = {{7, 4, up ? 0x24u : 0u}, {2, 4, 1}, {5, 4, kInterfaceIndex}, {10, 4, 1500}};
      if (size < sizeof result) return Sys::fail(d::ERANGE_);
      memcpy(buf, result, sizeof result);
      return Sys::ok(sizeof result);
    }
    case 17:  // ADD_FLOW
      if (size < 36) return Sys::fail(d::EINVAL_);
      if (!fill_random(buf + 16, 16)) return Sys::fail(d::EIO_);
      buf[25] |= 1;
      return Sys::ok();
    default: return Sys::fail(d::ENOTSUP_);
  }
}
}  // namespace

Sys route_iflist(const uint64_t* a, int family, int index) {
  if (a[4]) return Sys::fail(d::EPERM_);
  if (family != 0 && family != 2 && family != 30 && family != 18)
    return Sys::fail(d::EAFNOSUPPORT_);
  if (!vm::range_in_guest(a[3], sizeof(uint64_t))) return Sys::fail(d::EFAULT_);

  constexpr uint32_t kUpRunning = 0x41, kLoopback = 0x8;
  const auto accepts = [&](int af) { return !family || family == af; };
  IfList list;
  if (!index || index == 1) {
    constexpr uint32_t flags = kUpRunning | kLoopback;
    list.link(1, flags, 24, 16384, "lo0");
    if (accepts(2)) {
      sockaddr_in loop{}, mask{};
      loop.sin_family = mask.sin_family = AF_INET;
      loop.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
      mask.sin_addr.s_addr = htonl(0xff000000);
      list.address(1, flags, reinterpret_cast<sockaddr*>(&loop), reinterpret_cast<sockaddr*>(&mask), &loop);
    }
    if (accepts(30)) {
      sockaddr_in6 loop{}, mask{};
      loop.sin6_family = mask.sin6_family = AF_INET6;
      loop.sin6_addr = in6addr_loopback;
      memset(&mask.sin6_addr, 0xff, sizeof mask.sin6_addr);
      list.address(1, flags, reinterpret_cast<sockaddr*>(&loop), reinterpret_cast<sockaddr*>(&mask));
    }
  }
  if (!index || index == static_cast<int>(kInterfaceIndex)) {
    sockaddr_in source{};
    const bool routed = ipv4_route(&source);
    uint32_t flags = routed ? kUpRunning : 0;
    ifaddrs* all = nullptr;
    const ifaddrs* source_if = nullptr;
    if (routed) {
      if (getifaddrs(&all) == 0) {
        for (auto* it = all; it; it = it->ifa_next) {
          if (!it->ifa_addr || it->ifa_addr->sa_family != AF_INET ||
              !it->ifa_netmask || it->ifa_netmask->sa_family != AF_INET) continue;
          if (reinterpret_cast<sockaddr_in*>(it->ifa_addr)->sin_addr.s_addr == source.sin_addr.s_addr) {
            source_if = it;
            break;
          }
        }
      }
    }
    sockaddr_in peer{};
    if (source_if) {
      if (source_if->ifa_flags & IFF_POINTOPOINT) {
        if (source_if->ifa_dstaddr && source_if->ifa_dstaddr->sa_family == AF_INET) {
          peer = *reinterpret_cast<const sockaddr_in*>(source_if->ifa_dstaddr);
          flags |= 0x10;
        }
      } else {
        peer.sin_family = AF_INET;
        peer.sin_addr.s_addr = source.sin_addr.s_addr |
            ~reinterpret_cast<const sockaddr_in*>(source_if->ifa_netmask)->sin_addr.s_addr;
        flags |= 0x02;
      }
    }
    list.link(kInterfaceIndex, flags, 6, 1500, "en0");
    // XNU IPv4 rows carry a mask and a broadcast/peer. Some consumers read both
    // unconditionally. Omit the address if the host does not expose a complete row.
    if (source_if && accepts(2) && peer.sin_family == AF_INET)
      list.address(kInterfaceIndex, flags, source_if->ifa_addr, source_if->ifa_netmask, &peer);
    if (source_if && accepts(30)) {
      for (auto* it = all; it; it = it->ifa_next)
        if (it->ifa_addr && it->ifa_addr->sa_family == AF_INET6 &&
            it->ifa_netmask && it->ifa_netmask->sa_family == AF_INET6 &&
            !strcmp(source_if->ifa_name, it->ifa_name))
          list.address(kInterfaceIndex, flags, it->ifa_addr, it->ifa_netmask);
    }
    if (all) freeifaddrs(all);
  }

  // Check actual page access through the host, not just that the addresses are
  // numerically in the guest region. Never copy more than the serialized result.
  iovec remote{gp<void>(a[3]), sizeof(uint64_t)};
  uint64_t cap = 0, need = list.size;
  iovec local{&cap, sizeof cap};
  if (a[2] && process_vm_readv(getpid(), &local, 1, &remote, 1, 0) != sizeof cap)
    return Sys::fail(d::EFAULT_);
  if (a[2] && cap >= need && need) {
    if (!vm::range_in_guest(a[2], need)) return Sys::fail(d::EFAULT_);
    iovec dest{gp<void>(a[2]), list.size}, result{list.bytes, list.size};
    if (process_vm_writev(getpid(), &result, 1, &dest, 1, 0) != static_cast<ssize_t>(need))
      return Sys::fail(d::EFAULT_);
  }
  local.iov_base = &need;
  if (process_vm_writev(getpid(), &local, 1, &remote, 1, 0) != sizeof need)
    return Sys::fail(d::EFAULT_);
  return a[2] && cap < need ? Sys::fail(d::ENOMEM_) : Sys::ok();
}

void net_fd_closed(int fd) { set_inert_ctl(fd, false); }
void net_fd_dup(int from, int to) { set_inert_ctl(to, is_inert_ctl(from)); }

namespace {
std::atomic<uint16_t> g_dns_id{0};

bool dns_skip_name(const uint8_t* buf, size_t len, size_t& off) {
  while (off < len) {
    uint8_t n = buf[off++];
    if (!n) return true;
    if ((n & 0xc0) == 0xc0) return off < len && ++off <= len;
    if (n > 63 || off + n > len) return false;
    off += n;
  }
  return false;
}

bool dns_nameserver(char* out, size_t cap) {
  char file[512];
  snprintf(file, sizeof file, "%s/private/etc/resolv.conf", path::root());
  FILE* f = fopen(file, "r");
  if (!f) return false;
  bool found = false;
  char line[256];
  while (fgets(line, sizeof line, f)) {
    char* p = line;
    while (*p == ' ' || *p == '\t') ++p;
    if (strncmp(p, "nameserver", 10) != 0) continue;
    p += 10;
    if (*p != ' ' && *p != '\t') continue;
    while (*p == ' ' || *p == '\t') ++p;
    char* end = p;
    while (*end && *end != '\n' && *end != '\r' && *end != ' ' && *end != '\t') ++end;
    size_t n = static_cast<size_t>(end - p);
    if (n && n < cap) {
      memcpy(out, p, n);
      out[n] = 0;
      found = true;
      break;
    }
  }
  fclose(f);
  return found;
}

uint16_t dns_be16(const uint8_t* p) {
  return static_cast<uint16_t>((p[0] << 8) | p[1]);
}
}  // namespace

// Query the nameserver in the guest root's resolv.conf directly. This stays on the
// syscall thread's small host path and needs no supplementary groups or libc resolver state.
Sys resolve4(const uint64_t* a) {
  if (!a[5] || a[5] > 254) return Sys::fail(d::EINVAL_);
  if (!vm::range_in_guest(a[4], a[5]) || !vm::range_in_guest(a[3], sizeof(size_t)))
    return Sys::fail(d::EFAULT_);
  const char* name = gp<char>(a[4]);
  for (size_t i = 0; i < a[5]; ++i)
    if (static_cast<unsigned char>(name[i]) <= ' ') return Sys::fail(d::EINVAL_);
  auto* len = gp<size_t>(a[3]);
  size_t cap = *len;
  *len = 0;
  if (!cap) return Sys::ok();
  if (!vm::range_in_guest(a[2], cap)) return Sys::fail(d::EFAULT_);

  char nameserver[64];
  if (!dns_nameserver(nameserver, sizeof nameserver)) {
    logf("resolve4: %.*s has no nameserver in resolv.conf", int(a[5]), name);
    return Sys::ok();
  }
  sockaddr_in server{};
  server.sin_family = AF_INET;
  server.sin_port = htons(53);
  if (inet_pton(AF_INET, nameserver, &server.sin_addr) != 1) {
    logf("resolve4: bad nameserver %s", nameserver);
    return Sys::ok();
  }
  int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0);
  if (fd < 0) return Sys::fail(d::err(errno));
  timeval tv{3, 0};
  setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);

  uint8_t query[512];
  uint16_t id = g_dns_id.fetch_add(1, std::memory_order_relaxed);
  query[0] = static_cast<uint8_t>(id >> 8);
  query[1] = static_cast<uint8_t>(id);
  query[2] = 0x01;
  query[3] = 0x00;
  query[4] = 0;
  query[5] = 1;  // QDCOUNT: one question.
  query[6] = query[7] = 0;  // ANCOUNT and NSCOUNT.
  memset(query + 8, 0, 4);  // ARCOUNT.
  size_t qlen = 12, label = 0;
  for (size_t i = 0; i < a[5]; ++i) {
    if (name[i] != '.') {
      ++label;
      continue;
    }
    if (label) {
      query[qlen++] = static_cast<uint8_t>(label);
      memcpy(query + qlen, name + i - label, label);
      qlen += label;
      label = 0;
    }
  }
  if (label) {
    query[qlen++] = static_cast<uint8_t>(label);
    memcpy(query + qlen, name + a[5] - label, label);
    qlen += label;
  }
  query[qlen++] = 0;
  query[qlen++] = 0;
  query[qlen++] = 1;
  query[qlen++] = 0;
  query[qlen++] = 1;

  ssize_t sent = sendto(fd, query, qlen, 0, reinterpret_cast<sockaddr*>(&server), sizeof server);
  uint8_t response[4096];
  ssize_t got = sent == static_cast<ssize_t>(qlen)
                    ? recvfrom(fd, response, sizeof response, 0, nullptr, nullptr)
                    : -1;
  int query_errno = errno;
  close(fd);
  if (got < 12) {
    logf("resolve4: %.*s DNS query failed (%s)", int(a[5]), name, strerror(query_errno));
    return Sys::ok();
  }
  if (dns_be16(response) != id || dns_be16(response + 2) & 0x000f) {
    logf("resolve4: %.*s DNS response rejected", int(a[5]), name);
    return Sys::ok();
  }
  uint16_t questions = dns_be16(response + 4);
  uint16_t answers = dns_be16(response + 6);
  size_t off = 12;
  for (uint16_t i = 0; i < questions; ++i) {
    if (!dns_skip_name(response, got, off) || off + 4 > static_cast<size_t>(got)) return Sys::ok();
    off += 4;
  }
  for (uint16_t i = 0; i < answers && off + 12 <= static_cast<size_t>(got); ++i) {
    if (!dns_skip_name(response, got, off)) break;
    if (off + 10 > static_cast<size_t>(got)) break;
    uint16_t type = dns_be16(response + off);
    uint16_t cls = dns_be16(response + off + 2);
    uint16_t rdlen = dns_be16(response + off + 8);
    off += 10;
    if (off + rdlen > static_cast<size_t>(got)) break;
    if (type == 1 && cls == 1 && rdlen == 4 && *len + 4 <= cap) {
      memcpy(gp<uint8_t>(a[2]) + *len, response + off, 4);
      *len += 4;
    }
    off += rdlen;
  }
  logf("resolve4: %.*s via %s -> %zu bytes", int(a[5]), name, nameserver, *len);
  return Sys::ok();
}

bool net_call(int n, const uint64_t* a, Sys* out) {
  int fd = a[0];
  switch (n) {
    case B_socket: *out = open_socket(a[0], a[1], a[2]); return true;
    case B_socketpair: {
      if (!vm::range_in_guest(a[3], sizeof(int[2]))) { *out = Sys::fail(d::EFAULT_); return true; }
      int pair[2];
      int domain = a[0] == 1 ? AF_UNIX : int(a[0]);
      *out = host(socketpair(domain, a[1], a[2], pair));
      if (!out->err) {
        set_inert_ctl(pair[0], false);
        set_inert_ctl(pair[1], false);
        memcpy(gp<void>(a[3]), pair, sizeof pair);
      }
      return true;
    }
    case B_connectx: {
      struct Endpoints {
        uint32_t srcif;
        uint64_t src;
        uint32_t src_len;
        uint64_t dst;
        uint32_t dst_len;
      };
      if (!vm::range_in_guest(a[1], sizeof(Endpoints))) { *out = Sys::fail(d::EFAULT_); return true; }
      if (a[6] && !vm::range_in_guest(a[6], sizeof(size_t))) { *out = Sys::fail(d::EFAULT_); return true; }
      if (a[7] && !vm::range_in_guest(a[7], sizeof(uint32_t))) { *out = Sys::fail(d::EFAULT_); return true; }
      Endpoints ep;
      memcpy(&ep, gp<void>(a[1]), sizeof ep);
      if ((ep.srcif && ep.srcif != kInterfaceIndex) || a[5]) { *out = Sys::fail(d::ENOTSUP_); return true; }
      Address dst, src;
      int e = dst.read(ep.dst, ep.dst_len);
      // WebKit retries QUIC path migration indefinitely without NECP flow
      // registrations. Let its TCP candidate win before it starts migrating.
      if (!e && dst.storage.ss_family == AF_INET &&
          reinterpret_cast<sockaddr_in*>(dst.ptr())->sin_port == htons(443) &&
          std::string_view(g_exe_path).ends_with("/com.apple.WebKit.Networking")) {
        int type;
        socklen_t length = sizeof type;
        if (!getsockopt(fd, SOL_SOCKET, SO_TYPE, &type, &length) && type == SOCK_DGRAM)
          e = d::err(ENETUNREACH);
      }
      if (!e && ep.src) {
        e = src.read(ep.src, ep.src_len);
        if (!e && bind(fd, src.ptr(), src.len) < 0) e = d::err(errno);
      }
      *out = e ? Sys::fail(e) : connect_socket(fd, dst);
      if (!out->err || out->err == d::EINPROGRESS_) {
        if (a[6]) *gp<size_t>(a[6]) = 0;
        if (a[7]) *gp<uint32_t>(a[7]) = 1;
      }
      return true;
    }
    case B_bind: case B_connect: case B_connect_nocancel: {
      Address addr;
      int e = addr.read(a[1], a[2]);
      if (e == d::EAFNOSUPPORT_ && n != B_bind && gp<uint8_t>(a[1])[1] == 32)
        *out = Sys::ok();  // PF_SYSTEM control socket
      else if (e) *out = Sys::fail(e);
      else *out = n == B_bind ? host(bind(fd, addr.ptr(), addr.len)) : connect_socket(fd, addr);
      return true;
    }
    case B_getsockname: case B_getpeername: case B_recvfrom: case B_recvfrom_nocancel: {
      bool recv = n == B_recvfrom || n == B_recvfrom_nocancel;
      uint64_t dst = a[recv ? 4 : 1], len = a[recv ? 5 : 2];
      if ((!recv || dst) && (!vm::range_in_guest(len, 4) ||
          !vm::range_in_guest(dst, std::min(*gp<uint32_t>(len), 28u)))) {
        *out = Sys::fail(d::EFAULT_);
        return true;
      }
      Address addr;
      ssize_t r;
      if (recv) {
        auto receive = [&] {
          return recvfrom(fd, gp<void>(a[1]), a[2], message_flags(a[3]),
                          dst ? addr.ptr() : nullptr, dst ? &addr.len : nullptr);
        };
        r = receive();
        if (r < 0 && errno == EFAULT && memobj::prepare_write(a[1], a[2])) r = receive();
      } else {
        r = n == B_getpeername ? getpeername(fd, addr.ptr(), &addr.len)
                              : getsockname(fd, addr.ptr(), &addr.len);
      }
      if (r >= 0 && dst) addr.write(gp<void>(dst), gp<uint32_t>(len));
      *out = host(r);
      return true;
    }
    case B_sendto: case B_sendto_nocancel: {
      Address addr;
      int e = a[4] ? addr.read(a[4], a[5]) : 0;
      int sflags = MSG_NOSIGNAL | message_flags(a[3]) | (is_inert_ctl(fd) ? MSG_DONTWAIT : 0);
      *out = e ? Sys::fail(e) : host(sendto(fd, gp<void>(a[1]), a[2], sflags,
                                            a[4] ? addr.ptr() : nullptr, a[4] ? addr.len : 0));
      return true;
    }
    case B_sendmsg: case B_sendmsg_nocancel: case B_recvmsg: case B_recvmsg_nocancel:
      *out = socket_message(fd, a[1], message_flags(a[2]), n == B_recvmsg || n == B_recvmsg_nocancel);
      return true;
    case B_listen: *out = listen_socket(fd, static_cast<int>(a[1])); return true;
    case B_accept: case B_accept_nocancel: *out = accept_socket(fd, a[1], a[2]); return true;
    case B_shutdown: *out = host(shutdown(fd, a[1])); return true;
    case B_getsockopt: case B_setsockopt:
      *out = socket_option(fd, a, n == B_getsockopt);
      return true;
    case B_necp_open: *out = host(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK)); return true;
    case B_necp_client_action: *out = necp_action(a); return true;
    default: return false;
  }
}
}  // namespace idroid::trap
