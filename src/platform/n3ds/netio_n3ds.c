/* 3DS UDP backend for platform/netio.h: libctru SOC service + BSD sockets, non-blocking.
 * NOT YET RUN on any system. Unverified: that socInit succeeds in Azahar and on hardware, and the exact
 * errno values for "nothing waiting" (both EAGAIN and EWOULDBLOCK are accepted). */
#include "platform/netio.h"
#include "platform/platform.h"
#include <3ds.h>
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <malloc.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define MAX_SOCKS 4
#define SOC_BUFFER_SIZE 0x20000          /* must be a multiple of 0x1000 and 0x1000-aligned */

static int   g_fd[MAX_SOCKS] = { -1, -1, -1, -1 };
static u32*  g_soc_buf;
static bool  g_soc_up;

static bool soc_up(void)
{
    if (g_soc_up) return true;
    g_soc_buf = (u32*)memalign(0x1000, SOC_BUFFER_SIZE);
    if (!g_soc_buf) return false;
    Result r = socInit(g_soc_buf, SOC_BUFFER_SIZE);
    plat_log("netio: socInit -> %08lX", (unsigned long)r);
    if (R_FAILED(r)) { free(g_soc_buf); g_soc_buf = NULL; return false; }
    g_soc_up = true;
    return true;
}

int plat_netio_open(uint16_t port)
{
    int id = -1;
    for (int i = 0; i < MAX_SOCKS; i++) if (g_fd[i] < 0) { id = i; break; }
    if (id < 0 || !soc_up()) return -1;
    int fd = socket(AF_INET, SOCK_DGRAM, 0);
    if (fd < 0) { plat_log("netio: socket() failed, errno %d", errno); return -1; }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl < 0 || fcntl(fd, F_SETFL, fl | O_NONBLOCK) < 0) {
        plat_log("netio: could not make the socket non-blocking, errno %d", errno);
        close(fd);
        return -1;
    }
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_ANY);
    a.sin_port = htons(port);
    if (bind(fd, (struct sockaddr*)&a, sizeof a) < 0) {
        plat_log("netio: bind(%u) failed, errno %d", (unsigned)port, errno);
        close(fd);
        return -1;
    }
    g_fd[id] = fd;
    return id;
}

static int fd_of(int s) { return (s >= 0 && s < MAX_SOCKS) ? g_fd[s] : -1; }

uint16_t plat_netio_local_port(int sock)
{
    int fd = fd_of(sock);
    if (fd < 0) return 0;
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    if (getsockname(fd, (struct sockaddr*)&a, &l) < 0) return 0;
    return ntohs(a.sin_port);
}

int plat_netio_send(int sock, uint32_t ip, uint16_t port, const void* data, size_t n)
{
    int fd = fd_of(sock);
    if (fd < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(ip);
    a.sin_port = htons(port);
    ssize_t r = sendto(fd, data, n, 0, (struct sockaddr*)&a, sizeof a);
    return r < 0 ? -1 : (int)r;
}

int plat_netio_recv(int sock, void* dst, size_t cap, uint32_t* from_ip, uint16_t* from_port)
{
    int fd = fd_of(sock);
    if (fd < 0) return -1;
    struct sockaddr_in a;
    socklen_t l = sizeof a;
    ssize_t r = recvfrom(fd, dst, cap, 0, (struct sockaddr*)&a, &l);
    if (r < 0) return (errno == EAGAIN || errno == EWOULDBLOCK) ? 0 : -1;
    if (from_ip) *from_ip = ntohl(a.sin_addr.s_addr);
    if (from_port) *from_port = ntohs(a.sin_port);
    return (int)r;
}

void plat_netio_close(int sock)
{
    int fd = fd_of(sock);
    if (fd >= 0) { close(fd); g_fd[sock] = -1; }
}

void plat_netio_shutdown(void)
{
    for (int i = 0; i < MAX_SOCKS; i++) plat_netio_close(i);
    if (g_soc_up) { socExit(); g_soc_up = false; }
    free(g_soc_buf);
    g_soc_buf = NULL;
}
