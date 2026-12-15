/* Minimal shim of KitKat system/core/include/cutils/sockets.h.
 * android_get_control_socket() is the same inline as libcutils (reads ANDROID_SOCKET_<name>
 * which init sets for "socket <name> ..." lines). socket_local_client_connect() is
 * implemented in shim/android_shim.c (same semantics as libcutils socket_local_client.c). */
#ifndef SHIM_CUTILS_SOCKETS_H
#define SHIM_CUTILS_SOCKETS_H
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>

#define ANDROID_SOCKET_ENV_PREFIX	"ANDROID_SOCKET_"
#define ANDROID_SOCKET_DIR		"/dev/socket"

static inline int android_get_control_socket(const char *name)
{
	char key[64];
	const char *val;
	char *end;
	long fd;

	if (strlen(name) + sizeof(ANDROID_SOCKET_ENV_PREFIX) > sizeof(key))
		return -1;
	strcpy(key, ANDROID_SOCKET_ENV_PREFIX);
	strcat(key, name);
	val = getenv(key);
	if (!val)
		return -1;
	errno = 0;
	fd = strtol(val, &end, 10);
	if (errno || *end || fd < 0)
		return -1;
	return (int) fd;
}

#define ANDROID_SOCKET_NAMESPACE_ABSTRACT 0
#define ANDROID_SOCKET_NAMESPACE_RESERVED 1
#define ANDROID_SOCKET_NAMESPACE_FILESYSTEM 2

int socket_local_client_connect(int fd, const char *name, int namespaceId, int type);
#endif
