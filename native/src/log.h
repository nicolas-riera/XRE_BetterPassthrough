#pragma once
#include <android/log.h>
#define BP_LOGI(...) __android_log_print(ANDROID_LOG_INFO, "XREBP", __VA_ARGS__)
#define BP_LOGW(...) __android_log_print(ANDROID_LOG_WARN, "XREBP", __VA_ARGS__)
#define BP_LOGE(...) __android_log_print(ANDROID_LOG_ERROR, "XREBP", __VA_ARGS__)
