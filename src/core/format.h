// Sizes, dates, modes and owners as text.
#pragma once
#include <QString>
#include <cstdint>

enum class Units : int { Binary = 0, Decimal = 1, Bytes = 2 };

namespace format {
extern Units units;       // set from the settings
extern bool showSeconds;

QString size(int64_t bytes);
QString bytes(int64_t bytes); // "1,234,567 bytes"
QString count(uint64_t n);
QString date(int64_t t);
QString percent(double share); // 0..1
QString mode(uint32_t mode);   // "drwxr-xr-x"
QString octal(uint32_t mode);
QString user(uint32_t uid);    // name, or the number if the system knows no such user
QString group(uint32_t gid);
bool knownUser(uint32_t uid);
bool knownGroup(uint32_t gid);
QString duration(int64_t ms);
int64_t parseSize(const QString &text, bool *ok = nullptr); // "1.5 GB", "300M", "42"
QString error(int e);
} // namespace format
