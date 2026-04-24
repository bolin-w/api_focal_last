#ifndef LOG_UTILS_H
#define LOG_UTILS_H

#include <iostream>
#include <sstream>
#include <string>

#if defined(__ANDROID__)
#include <android/log.h>
#endif

inline void log_line(const std::string& message) {
#if defined(__ANDROID__)
    __android_log_print(ANDROID_LOG_INFO, "api_focal", "%s", message.c_str());
#elif defined(API_FOCAL_ENABLE_STDERR_LOGS)
    std::cerr << message << std::endl;
#else
    (void)message;
#endif
}

template <typename... Args>
inline void log_stream(Args&&... args) {
    std::ostringstream oss;
    (oss << ... << std::forward<Args>(args));
    log_line(oss.str());
}

#endif
