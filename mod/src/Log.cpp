#include "Log.h"
#include <cstdio>
#include <fstream>
#include <mutex>

namespace {
    // The log file, open from Init on rather than once per line; each line is flushed at once, so a crash loses none.
    std::ofstream g_file;
    // Several threads write to the log; this lock makes them take turns so lines never mix.
    std::mutex g_lock;
}

void Log::Init(const std::string& path) {
    std::remove(path.c_str());
    g_file.open(path, std::ios::out | std::ios::trunc);
}

void Log::Write(const std::string& text) {
    std::lock_guard<std::mutex> turn(g_lock);
    g_file << text << std::endl;
}
