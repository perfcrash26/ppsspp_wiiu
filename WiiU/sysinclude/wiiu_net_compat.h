#pragma once
// Force-included on the Wii U (see CMakeLists.txt). The Wii U network stack has no IPv6 and a few
// fewer TCP options than the code expects; these stand-ins match what the old Wii U SDK provided.
#include <sys/socket.h>
#include <netinet/in.h>
#include <netinet/tcp.h>

#ifndef AF_INET6
#define AF_INET6 -1
#endif
#ifndef IPPROTO_IPV6
#define IPPROTO_IPV6 0
#endif
#ifndef IPV6_V6ONLY
#define IPV6_V6ONLY 0
#endif
#ifndef INET6_ADDRSTRLEN
#define INET6_ADDRSTRLEN 46
#endif
#ifndef TCP_KEEPALIVE
#define TCP_KEEPALIVE 0
#endif
#ifndef TCP_KEEPINTVL
#define TCP_KEEPINTVL 0
#endif
#ifndef TCP_KEEPCNT
#define TCP_KEEPCNT 0
#endif

#include <stdint.h>
#include <errno.h>
// not in the Cafe socket library: BSD values, so setsockopt/recv report them as unsupported
#ifndef SO_SNDTIMEO
#define SO_SNDTIMEO 0x1005
#endif
#ifndef SO_RCVTIMEO
#define SO_RCVTIMEO 0x1006
#endif
#ifndef MSG_TRUNC
#define MSG_TRUNC 0x0100
#endif
#ifndef MSG_CTRUNC
#define MSG_CTRUNC 0x0200
#endif
#ifndef MSG_WAITALL
#define MSG_WAITALL 0x0400
#endif
#ifndef MSG_NOSIGNAL
#define MSG_NOSIGNAL 0
#endif
// BSD values the PSP's inet library maps; the Cafe socket library does not have them (calls using them fail)
#ifndef AF_UNIX
#define AF_UNIX 1
#endif
#ifndef SOCK_RAW
#define SOCK_RAW 3
#endif
#ifndef SOCK_RDM
#define SOCK_RDM 4
#endif
#ifndef SOCK_SEQPACKET
#define SOCK_SEQPACKET 5
#endif
#ifndef IPPROTO_ICMP
#define IPPROTO_ICMP 1
#endif
#ifndef IPPROTO_IGMP
#define IPPROTO_IGMP 2
#endif
#ifndef IPPROTO_EGP
#define IPPROTO_EGP 8
#endif
#ifndef IPPROTO_PUP
#define IPPROTO_PUP 12
#endif
#ifndef IPPROTO_IDP
#define IPPROTO_IDP 22
#endif
#ifndef IPPROTO_RAW
#define IPPROTO_RAW 255
#endif
#ifndef IP_OPTIONS
#define IP_OPTIONS 1
#endif
#ifndef IP_HDRINCL
#define IP_HDRINCL 2
#endif
#ifndef SO_DEBUG
#define SO_DEBUG 0x0001
#endif
#ifndef SO_ACCEPTCONN
#define SO_ACCEPTCONN 0x0002
#endif
#ifndef SO_NOSIGPIPE
#define SO_NOSIGPIPE 0x0800  // no SIGPIPE on the Wii U anyway; setsockopt reports it unsupported
#endif
#ifndef SOMAXCONN
#define SOMAXCONN 8
#endif
#ifndef ESOCKTNOSUPPORT
#define ESOCKTNOSUPPORT 124
#endif
#include <sys/uio.h>
#ifndef WIIU_HAVE_MSGHDR
#define WIIU_HAVE_MSGHDR
struct msghdr {
	void *msg_name;
	socklen_t msg_namelen;
	struct iovec *msg_iov;
	int msg_iovlen;
	void *msg_control;
	socklen_t msg_controllen;
	int msg_flags;
};
struct cmsghdr {
	socklen_t cmsg_len;
	int cmsg_level;
	int cmsg_type;
};
#define CMSG_ALIGN(n) (((n) + sizeof(long) - 1) & ~(sizeof(long) - 1))
#define CMSG_DATA(c) ((unsigned char *)((struct cmsghdr *)(c) + 1))
#define CMSG_SPACE(n) (CMSG_ALIGN(sizeof(struct cmsghdr)) + CMSG_ALIGN(n))
#define CMSG_LEN(n) (CMSG_ALIGN(sizeof(struct cmsghdr)) + (n))
#define CMSG_FIRSTHDR(m) ((m)->msg_controllen >= sizeof(struct cmsghdr) ? (struct cmsghdr *)(m)->msg_control : (struct cmsghdr *)0)
#define CMSG_NXTHDR(m, c) ((struct cmsghdr *)0)
static inline long sendmsg(int s, const struct msghdr *m, int f) { (void)s; (void)m; (void)f; errno = ENOSYS; return -1; }
static inline long recvmsg(int s, struct msghdr *m, int f) { (void)s; (void)m; (void)f; errno = ENOSYS; return -1; }
#endif
#ifndef WIIU_HAVE_SOCKADDR_IN6
#define WIIU_HAVE_SOCKADDR_IN6
struct in6_addr_wiiu { unsigned char s6_addr[16]; };
struct sockaddr_in6 {
	short sin6_family;
	unsigned short sin6_port;
	uint32_t sin6_flowinfo;
	struct in6_addr_wiiu sin6_addr;
	uint32_t sin6_scope_id;
};
static const struct in6_addr_wiiu in6addr_any = {{0}};
#endif
