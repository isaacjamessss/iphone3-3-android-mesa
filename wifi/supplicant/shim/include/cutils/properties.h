/* Minimal shim of libcutils properties.h on top of bionic __system_property_get. */
#ifndef SHIM_CUTILS_PROPERTIES_H
#define SHIM_CUTILS_PROPERTIES_H
#include <string.h>
#include <sys/system_properties.h>
#define PROPERTY_KEY_MAX   32
#define PROPERTY_VALUE_MAX 92
static inline int property_get(const char *key, char *value, const char *default_value)
{
	int len = __system_property_get(key, value);
	if (len > 0)
		return len;
	if (default_value) {
		len = strlen(default_value);
		memcpy(value, default_value, len + 1);
		return len;
	}
	value[0] = '\0';
	return 0;
}
#endif
