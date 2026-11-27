// What lib/microReticulum uses from Arduino outside #ifdef ARDUINO: millis(),
// micros() and Serial. Given to every file of the host build (build.sh,
// -include), so the library's sources are compiled unchanged.
#pragma once
#ifdef __cplusplus
#include <cstdarg>
#include <cstdio>
#include <string>

unsigned long millis();
unsigned long micros();

struct HostSerial {
    void printf(const char* format, ...) __attribute__((format(printf, 2, 3))) {
        va_list args;
        va_start(args, format);
        vprintf(format, args);
        va_end(args);
    }
    void print(const char* text) { fputs(text, stdout); }
    void print(const std::string& text) { fputs(text.c_str(), stdout); }
    void println(const char* text) { puts(text); }
    void println(const std::string& text) { puts(text.c_str()); }
    void flush() { fflush(stdout); }
};
extern HostSerial Serial;
#endif
