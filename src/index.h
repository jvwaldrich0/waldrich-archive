// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "wire.h"

#include <QString>
#include <string>
#include <string_view>
#include <vector>

// What an archive says that it holds. Its paths are made safe here, once: a node has a plain name, without "/", and a
// path that would lead out of the archive has no node.
class Index
{
public:
    struct Entry {
        qint64 size, time;
        quint32 nano, mode;
        qint32 link; // an entry before it, that has its data
        qint32 node = -1;
        quint64 at; // of its path, and after it of its target
        quint32 name, target;
        quint8 type, flags;
        bool whole = false; // its data was read to the end
    };
    struct Node {
        qint32 entry = -1; // -1 for a folder that is only in the paths of others
        qint32 parent = -1;
        quint64 at = 0; // of its name
        quint16 length = 0;
        bool folder = false;
        qint32 first = 0, count = 0; // in "order"
        qint64 size = 0; // of all that is in it
        qint32 files = 0;
    };
    struct Refused {
        qint32 entry;
        enum Why { Outside, Long, Special } why;
    };

    bool add(const Wire::EntryHead &head, const char *bytes); // false when it can't be true
    void build(const QByteArray &encoding = {}); // empty is a guess

    std::string_view name(int node) const { return std::string_view(m_names).substr(nodes[node].at, nodes[node].length); }
    QByteArray bytes(int node) const { const auto n = name(node); return QByteArray(n.data(), qsizetype(n.size())); }
    QString shown(int node) const; // its name
    QString path(int node) const;
    QByteArray raw(int entry) const { return QByteArray(m_raw.data() + entries[entry].at, entries[entry].name); }
    QByteArray target(int entry) const { return QByteArray(m_raw.data() + entries[entry].at + entries[entry].name, entries[entry].target); }
    int source(int entry) const { return entries[entry].link >= 0 ? entries[entry].link : entry; } // of its data
    int child(int parent, std::string_view name, bool folder) const; // slow
    int find(const QByteArray &path, bool folder) const; // "a/b", as it is on the disk
    QSet<int> needed(const QList<int> &nodes) const; // the entries that have to be read for these, with what is in them
    qint64 weight(const QSet<int> &entries) const; // on the disk, as far as it is known
    QSet<int> below(const QList<int> &nodes) const; // these and what is in them

    std::vector<Entry> entries;
    std::vector<Node> nodes; // 0 is the archive itself
    std::vector<qint32> order; // the children of each, by name
    std::vector<Refused> refused;
    int format = 0, filter = 0, filters = 0; // of libarchive
    QByteArray encoding; // of the names that aren't UTF-8, empty when there are none
    bool dos() const;
    bool encrypted = false;
    QByteArray lone; // the name of the only file, where the archive has none

private:
    std::string m_raw, m_names;
};
