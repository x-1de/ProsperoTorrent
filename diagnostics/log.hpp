#pragma once
#include <string>
#include <vector>

#include "core/util.hpp"

namespace pt::log {

enum class Level { debug, info, warn, error };

// Rotating file log (3 files, 1 MiB each) plus a ring buffer for the UI.
// Every line passes through redact() before it is stored.
void open(const std::string& dir);
void close();
void write(Level level, const std::string& module, const std::string& text);
inline void debug(const std::string& m, const std::string& t) { write(Level::debug, m, t); }
inline void info(const std::string& m, const std::string& t) { write(Level::info, m, t); }
inline void warn(const std::string& m, const std::string& t) { write(Level::warn, m, t); }
inline void error(const std::string& m, const std::string& t) { write(Level::error, m, t); }

std::vector<json> recent(size_t max);
std::string export_all();  // every stored line, oldest first

// Removes what must not leave the console: magnet links, URL credentials, paths and
// queries (private trackers put passkeys there), long hex strings, public IP addresses.
std::string redact(const std::string& text);

}  // namespace pt::log
