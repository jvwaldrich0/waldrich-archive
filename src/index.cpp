// SPDX-License-Identifier: GPL-3.0-or-later
#include "index.h"
#include "names.h"

#include <QCollator>
#include <algorithm>
#include <archive.h>
#include <numeric>
#include <unordered_map>
#include <unordered_set>

using namespace Wire;

bool Index::add(const EntryHead &head, const char *bytes)
{
    if (entries.size() >= size_t(MostEntries) || head.type > Special || head.size < 0 || head.nano >= 1'000'000'000 || head.link < -1 || head.link >= qint32(entries.size()) || (head.link >= 0 && entries[head.link].link >= 0)
        || m_raw.size() > (1ull << 30))
        return false;
    entries.push_back({.size = head.size, .time = head.time, .nano = head.nano, .mode = head.mode & 0777, .link = head.link, .at = m_raw.size(), .name = head.name, .target = head.target, .type = head.type, .flags = head.flags});
    m_raw.append(bytes, size_t(head.name) + head.target);
    encrypted |= bool(head.flags & Encrypted);
    return true;
}

bool Index::dos() const
{
    const int family = format & ARCHIVE_FORMAT_BASE_MASK;
    return family == ARCHIVE_FORMAT_ZIP || family == ARCHIVE_FORMAT_RAR || family == ARCHIVE_FORMAT_RAR_V5 || family == ARCHIVE_FORMAT_CAB || family == ARCHIVE_FORMAT_LHA;
}

void Index::build(const QByteArray &wanted)
{
    nodes.assign(1, Node{.folder = true});
    order.clear();
    refused.clear();
    m_names.clear();
    encoding = wanted;
    const auto isText = [&](const Entry &e) { return QByteArrayView(m_raw.data() + e.at, e.name).isValidUtf8(); };
    QList<QByteArray> samples;
    for (size_t i = 0; i < entries.size() && samples.size() < 400; ++i)
        if (!isText(entries[i]))
            samples.append(raw(int(i)));
    if (samples.isEmpty())
        encoding.clear();
    else if (encoding.isEmpty() && dos())
        encoding = Names::guess(samples, true);
    // Without a choice, the names of tar and the like stay as they are: they were bytes on a disk as this one

    struct Key {
        int parent;
        bool folder;
        std::string_view name;
    };
    struct Hash {
        using is_transparent = void;
        const Index *index;
        size_t operator()(const Key &k) const { return std::hash<std::string_view>()(k.name) * 31 + size_t(k.parent) * 2654435761u + k.folder; }
        size_t operator()(int n) const { return (*this)(Key{index->nodes[n].parent, index->nodes[n].folder, index->name(n)}); }
    };
    struct Same {
        using is_transparent = void;
        const Index *index;
        bool operator()(int a, int b) const { return a == b; }
        bool operator()(const Key &k, int n) const { return k.parent == index->nodes[n].parent && k.folder == index->nodes[n].folder && k.name == index->name(n); }
        bool operator()(int n, const Key &k) const { return (*this)(k, n); }
    };
    std::unordered_set<int, Hash, Same> known(entries.size() * 5 / 4 + 16, Hash{this}, Same{this});
    const auto enter = [&](int parent, bool folder, std::string_view name) {
        if (const auto it = known.find(Key{parent, folder, name}); it != known.end())
            return *it;
        const int node = int(nodes.size());
        nodes.push_back({.parent = parent, .at = m_names.size(), .length = quint16(name.size()), .folder = folder});
        m_names.append(name);
        known.insert(node);
        return node;
    };

    std::vector<std::string_view> parts;
    std::unordered_map<int, int> again;
    for (size_t i = 0; i < entries.size(); ++i) {
        Entry &e = entries[i];
        e.node = -1;
        const auto refuse = [&](Refused::Why why) { refused.push_back({qint32(i), why}); };
        if (e.type == Special) {
            refuse(Refused::Special);
            continue;
        }
        std::string_view path(m_raw.data() + e.at, e.name);
        std::string turned;
        if (!encoding.isEmpty() && !isText(e))
            if (const QByteArray text = Names::toUtf8(raw(int(i)), encoding); !text.isNull()) {
                turned = text.toStdString();
                path = turned;
            }
        if ((format & ARCHIVE_FORMAT_BASE_MASK) == ARCHIVE_FORMAT_RAW && !lone.isEmpty()) {
            turned = lone.toStdString();
            path = turned;
        }
        if (path.empty()) { // it had one that can't be written
            turned = "\xef\xbf\xbd " + std::to_string(i + 1);
            path = turned;
        }
        parts.clear();
        bool outside = false, longer = path.size() > 4000;
        for (size_t at = 0; at <= path.size() && !longer;) {
            const size_t end = std::min(path.find('/', at), path.size());
            const std::string_view part = path.substr(at, end - at);
            at = end + 1;
            if (part.empty() || part == ".")
                continue;
            outside |= part == "..";
            longer |= part.size() > 255 || parts.size() >= 200;
            parts.push_back(part);
        }
        if (outside || longer) {
            refuse(outside ? Refused::Outside : Refused::Long);
            continue;
        }
        if (parts.empty())
            continue; // "./"
        int node = 0;
        for (size_t p = 0; p < parts.size(); ++p)
            node = enter(node, p + 1 < parts.size() || e.type == Dir, parts[p]);
        // libarchive makes "e" and an accent one letter, so two names may have become one: both files stay then
        if (e.type != Dir && nodes[node].entry >= 0 && std::ranges::any_of(name(node), [](char c) { return c < 0; })) {
            const QByteArray first = bytes(node);
            const int parent = nodes[node].parent;
            for (int &number = again[node]; nodes[node].entry >= 0;) {
                const QByteArray other = Names::next(first, ++number + 1);
                node = enter(parent, false, std::string_view(other.constData(), size_t(other.size())));
            }
        }
        nodes[node].entry = int(i); // the last one counts, as when a tar was added to
        e.node = node;
    }

    // the children of each, side by side
    std::vector<qint32> kids(nodes.size());
    for (size_t n = 1; n < nodes.size(); ++n)
        ++nodes[nodes[n].parent].count;
    qint32 at = 0;
    for (Node &node : nodes) {
        node.first = at;
        at += node.count;
    }
    order.resize(nodes.size() - 1);
    for (size_t n = 1; n < nodes.size(); ++n)
        order[nodes[nodes[n].parent].first + kids[nodes[n].parent]++] = qint32(n);
    QCollator collator(QLocale().language() == QLocale::C ? QLocale(QLocale::English) : QLocale());
    collator.setNumericMode(true);
    collator.setCaseSensitivity(Qt::CaseInsensitive);
    for (const Node &node : nodes) {
        const auto begin = order.begin() + node.first, end = begin + node.count;
        if (node.count < 2)
            continue;
        if (node.count <= 20000) {
            std::vector<std::pair<QCollatorSortKey, qint32>> keys;
            keys.reserve(size_t(node.count));
            for (auto it = begin; it != end; ++it)
                keys.emplace_back(collator.sortKey(shown(*it)), *it);
            std::ranges::stable_sort(keys, [&](const auto &a, const auto &b) { return nodes[a.second].folder != nodes[b.second].folder ? nodes[a.second].folder : a.first.compare(b.first) < 0; });
            std::ranges::transform(keys, begin, [](const auto &key) { return key.second; });
        } else { // shortcut: by bytes, as the rules of a language take seconds for a million names
            std::stable_sort(begin, end, [&](int a, int b) { return nodes[a].folder != nodes[b].folder ? nodes[a].folder : name(a) < name(b); });
        }
    }
    // a parent always comes before its children
    for (size_t n = nodes.size() - 1; n > 0; --n) {
        Node &node = nodes[n];
        if (!node.folder) {
            node.files = 1;
            node.size = node.entry >= 0 ? entries[source(node.entry)].size : 0;
        }
        nodes[node.parent].files += node.files;
        nodes[node.parent].size += std::min(node.size, std::numeric_limits<qint64>::max() - nodes[node.parent].size);
    }
}

QString Index::shown(int node) const
{
    return Names::shown(QByteArrayView(name(node)));
}

QString Index::path(int node) const
{
    QString path;
    for (; node > 0; node = nodes[node].parent)
        path = path.isEmpty() ? shown(node) : shown(node) + u'/' + path;
    return path;
}

int Index::child(int parent, std::string_view wanted, bool folder) const
{
    for (int i = 0; i < nodes[parent].count; ++i)
        if (const int node = order[nodes[parent].first + i]; nodes[node].folder == folder && name(node) == wanted)
            return node;
    return -1;
}

int Index::find(const QByteArray &path, bool folder) const
{
    int node = 0;
    const QList<QByteArray> parts = path.split('/');
    for (qsizetype i = 0; i < parts.size() && node >= 0; ++i)
        node = child(node, std::string_view(parts[i].constData(), size_t(parts[i].size())), i + 1 < parts.size() || folder);
    return node;
}

QSet<int> Index::below(const QList<int> &roots) const
{
    QSet<int> all;
    QList<int> todo = roots;
    while (!todo.isEmpty()) {
        const int node = todo.takeLast();
        if (all.contains(node))
            continue;
        all.insert(node);
        for (int i = 0; i < nodes[node].count; ++i)
            todo.append(order[nodes[node].first + i]);
    }
    return all;
}

QSet<int> Index::needed(const QList<int> &roots) const
{
    QSet<int> all;
    bool links = false;
    for (const int node : below(roots))
        if (const int entry = nodes[node].entry; entry >= 0) {
            all.insert(entry);
            if (entries[entry].link >= 0)
                all.insert(entries[entry].link);
        }
    for (const Entry &e : entries)
        links |= e.link >= 0;
    if (links) // one after it may bring the data
        for (size_t i = 0; i < entries.size(); ++i)
            if (entries[i].link >= 0 && entries[i].size > 0 && all.contains(entries[i].link))
                all.insert(int(i));
    return all;
}

qint64 Index::weight(const QSet<int> &wanted) const
{
    qint64 sum = 0;
    for (const int i : wanted)
        if (entries[i].type == File && !(entries[i].flags & Sparse))
            sum += std::min(entries[i].size, std::numeric_limits<qint64>::max() - sum);
    return sum;
}
