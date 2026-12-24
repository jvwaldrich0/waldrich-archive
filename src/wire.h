// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include <QByteArray>
#include <QHash>
#include <QList>
#include <QSet>
#include <cstdint>

// What the window and its helper process (engine.h) say to each other. The window is trusted and asks once, with a
// Request. The helper reads archives from anywhere, so nothing that it answers is: every length and number is checked.
namespace Wire
{
constexpr int Talk = 3, Archive = 4, Out = 5, Folder = 6; // the open files of the helper

enum Op : int { List, Extract, Test, Create, Edit };
enum Format : int { None, Zip, SevenZip, Tar, TarGz, TarBz2, TarXz, TarZst, TarLz4 }; // those that can be written

enum Error : int {
    Fine,
    NotArchive, // or of a kind that can't be read
    Damaged,
    NeedsPassword,
    WrongPassword,
    Locked, // encrypted in a way that can't be opened here
    Method, // compressed in a way that can't be read here
    NoSpace,
    TooMuch, // more than was allowed
    TooMany, // entries
    Memory,
    Unread, // a file to be added can't be read
    Shrunk, // or it changed at the same time
    Name, // can't be written in this format
    Write,
    // said by the window
    Missing,
    Denied,
    Changed,
    Stopped, // the helper ended by itself
    Cancelled,
    Full, // the check of the new archive failed
};

struct Source {
    QByteArray path; // on the disk, absolute
    QByteArray name; // in the archive
};
struct Request {
    Op op = List;
    QByteArray password;
    bool all = true;
    QSet<int> wanted; // entries, when not all
    qint64 most = -1; // bytes that may be written
    Format format = None;
    QList<Source> sources;
    bool skip = false; // what can't be read
    QSet<int> drop; // Edit: without these
    bool apart = false; // Edit: some names have letters and accents apart
    QHash<int, QByteArray> names; // Edit: these get another path
};

enum Frame : quint32 { Begin = 1, Entry, Whole, Total, Progress, Left, End };
struct Header {
    quint32 kind, length;
};
constexpr quint32 MostLength = 1 << 20;
constexpr int MostEntries = 2'000'000;

enum Type : quint8 { File, Dir, Link, Special }; // a hard link is a File with "link"
enum Flag : quint8 { Encrypted = 1, Sparse = 2, SizeUnknown = 4 };
struct EntryHead { // then its name, then where the link goes
    qint64 size, time;
    quint32 nano, mode;
    qint32 link; // an entry before it that has the data
    quint8 type, flags;
    quint16 zero;
    quint32 name, target;
};
struct BeginBody {
    qint32 format, filter, filters; // of libarchive
};
struct ProgressBody {
    qint64 read, written;
};
struct EndBody { // then the name of a file, where there is one
    qint32 error;
    qint32 entries;
    qint64 bytes;
    qint32 left; // sources that couldn't be read
};
}
