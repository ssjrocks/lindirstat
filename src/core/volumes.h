// Mounted file systems, from /proc/self/mountinfo.
#pragma once
#include <QByteArray>
#include <QString>
#include <cstdint>
#include <vector>

struct Mount {
    QByteArray point;
    QByteArray source;
    QByteArray type;
    QByteArray inner; // the folder of the file system that is mounted here, "/" unless it's a bind mount or subvolume
    uint32_t dev = 0;
};

struct Volume {
    QByteArray mount;
    QString device;
    QString type;
    QString label;
    int64_t total = 0, free = 0;
    bool network = false;
    bool removable = false;
    bool portable = false; // a phone or camera, through the desktop's file service
    bool answered = false; // false until its size could be read; a dead network drive never answers
};

std::vector<Mount> readMounts();
// Kernel interfaces such as /proc and /sys: their "files" take no room on any disk.
bool isVirtualType(const QByteArray &type);
bool isNetworkType(const QByteArray &type);
bool isSpinning(uint32_t dev); // on a hard disk with moving heads
// The disks a person would recognise; sizes are not read yet.
std::vector<Volume> listVolumes();
// Reads the sizes. Can block for a long time on a network drive.
void readSpace(Volume &v);
uint32_t deviceOf(const QByteArray &path);
QByteArray typeOf(const QByteArray &path);
