/* socket_local_client_connect() as in KitKat libcutils (socket_local_client.c +
 * socket_local.h), so the binaries do not need the phone's private libcutils. */
#include <errno.h>
#include <stddef.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <cutils/sockets.h>

#define ANDROID_RESERVED_SOCKET_PREFIX "/dev/socket/"

__attribute__((visibility("hidden")))
int socket_local_client_connect(int fd, const char *name, int namespaceId, int type)
{
	struct sockaddr_un addr;
	socklen_t alen;
	size_t namelen;

	(void) type;
	memset(&addr, 0, sizeof(addr));
	addr.sun_family = AF_LOCAL;
	switch (namespaceId) {
	case ANDROID_SOCKET_NAMESPACE_ABSTRACT:
		namelen = strlen(name);
		if (namelen + 1 > sizeof(addr.sun_path))
			goto err;
		addr.sun_path[0] = 0;
		memcpy(addr.sun_path + 1, name, namelen);
		alen = namelen + offsetof(struct sockaddr_un, sun_path) + 1;
		break;
	case ANDROID_SOCKET_NAMESPACE_RESERVED:
		namelen = strlen(name) + strlen(ANDROID_RESERVED_SOCKET_PREFIX);
		if (namelen > sizeof(addr.sun_path) - 1)
			goto err;
		strcpy(addr.sun_path, ANDROID_RESERVED_SOCKET_PREFIX);
		strcat(addr.sun_path, name);
		alen = namelen + offsetof(struct sockaddr_un, sun_path) + 1;
		break;
	case ANDROID_SOCKET_NAMESPACE_FILESYSTEM:
		namelen = strlen(name);
		if (namelen > sizeof(addr.sun_path) - 1)
			goto err;
		strcpy(addr.sun_path, name);
		alen = namelen + offsetof(struct sockaddr_un, sun_path) + 1;
		break;
	default:
		goto err;
	}
	if (connect(fd, (struct sockaddr *) &addr, alen) < 0)
		return -1;
	return fd;
err:
	errno = EINVAL;
	return -1;
}
