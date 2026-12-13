#include <arpa/inet.h>
#include <errno.h>
#include <ifaddrs.h>
#include <net/if.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

int main(void) {
  // The iPhoneOS SDK omits net/route.h. Use the public XNU MIB value;
  // Darwin libc's parser below independently checks the serialized ABI.
  const int net_rt_iflist = 3;
  int mib[] = {CTL_NET, PF_ROUTE, 0, 0, net_rt_iflist, 0};
  size_t needed = 0;
  if (sysctl(mib, 6, NULL, &needed, NULL, 0) < 0 || needed <= 1) {
    perror("NET_RT_IFLIST size");
    return 1;
  }
  unsigned char byte = 0x5a;
  size_t len = 1;
  if (sysctl(mib, 6, &byte, &len, NULL, 0) != -1 || errno != ENOMEM || byte != 0x5a) {
    fputs("NET_RT_IFLIST short buffer not rejected cleanly\n", stderr);
    return 2;
  }
  struct ifaddrs* list = NULL;
  if (getifaddrs(&list) < 0) {
    perror("getifaddrs");
    return 3;
  }
  int loop4 = 0, loop6 = 0, uplink = 0, complete_ipv4 = 1;
  unsigned count = 0;
  for (const struct ifaddrs* it = list; it; it = it->ifa_next) {
    ++count;
    if (!it->ifa_addr || !it->ifa_name) continue;
    if (it->ifa_addr->sa_family == AF_INET && (!it->ifa_netmask || !it->ifa_dstaddr ||
        it->ifa_netmask->sa_family != AF_INET || it->ifa_dstaddr->sa_family != AF_INET))
      complete_ipv4 = 0;
    if (!strcmp(it->ifa_name, "en0") && it->ifa_addr->sa_family == AF_LINK) uplink = 1;
    if (strcmp(it->ifa_name, "lo0") || !(it->ifa_flags & IFF_LOOPBACK)) continue;
    if (it->ifa_addr->sa_family == AF_INET)
      loop4 = ((const struct sockaddr_in*)it->ifa_addr)->sin_addr.s_addr == htonl(INADDR_LOOPBACK);
    if (it->ifa_addr->sa_family == AF_INET6)
      loop6 = IN6_IS_ADDR_LOOPBACK(&((const struct sockaddr_in6*)it->ifa_addr)->sin6_addr);
  }
  freeifaddrs(list);
  printf("NET_RT_IFLIST bytes=%zu, getifaddrs rows=%u, lo0 IPv4=%d IPv6=%d, en0=%d, IPv4 fields=%d\n",
         needed, count, loop4, loop6, uplink, complete_ipv4);
  if (!loop4 || !loop6 || !uplink || !complete_ipv4) return 4;
  puts("done");
  return 0;
}
