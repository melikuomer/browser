// The slice of bionic's sys/system_properties.h that media_android.c uses (#91).
#ifndef FAKE_NDK_SYSTEM_PROPERTIES_H
#define FAKE_NDK_SYSTEM_PROPERTIES_H

#define PROP_VALUE_MAX 92

int __system_property_get(const char *name, char *value);

#endif
