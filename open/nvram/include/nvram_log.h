/*
 * nvram_log.h - logging for the NVRAM stack.
 *
 * The stock blobs log everything through __android_log_print at DEBUG level
 * with the tag "NVRAM".  Keeping the same tag and level means the log of the
 * replacement can be compared with the log of the blob line for line.
 */
#ifndef NVRAM_LOG_H
#define NVRAM_LOG_H

#include <android/log.h>

#ifndef NVRAM_TAG
#define NVRAM_TAG "NVRAM"
#endif

#define NVRAM_LOGD(...) __android_log_print(ANDROID_LOG_DEBUG, NVRAM_TAG, __VA_ARGS__)

#endif /* NVRAM_LOG_H */
