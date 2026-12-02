#ifndef PLATFORM_NETIO_H
#define PLATFORM_NETIO_H

/* Minimal non-blocking UDP, implemented per backend (host: POSIX sockets; n3ds: libctru SOC).
 * Addresses are IPv4 in host byte order. Used by netpad.c; game code does not call this. */

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

/* Open a UDP socket. port 0 = any free port (client / test); otherwise bind that port on all interfaces.
 * Returns an id >= 0, or -1 on failure (including SOC not available). At most a few sockets are open at once. */
int  plat_netio_open(uint16_t port);
/* Port the socket is bound to (useful after opening port 0); 0 on a bad id. */
uint16_t plat_netio_local_port(int sock);
/* Returns bytes sent, or -1. Never blocks. */
int  plat_netio_send(int sock, uint32_t ip, uint16_t port, const void* data, size_t n);
/* Returns bytes received (> 0), 0 if nothing is waiting, -1 on error. Never blocks. Datagrams longer
 * than cap are truncated (the return value is then cap). */
int  plat_netio_recv(int sock, void* dst, size_t cap, uint32_t* from_ip, uint16_t* from_port);
void plat_netio_close(int sock);
/* Close everything and release the network stack (3DS: socExit). Safe to call when nothing is open. */
void plat_netio_shutdown(void);

#endif
