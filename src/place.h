// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once

#include "index.h"

#include <QFile>
#include <functional>
#include <optional>
#include <sys/stat.h>

// Writing to the disk, all of it done by the window's own process and always relative to an open folder, one name at a
// time and never through a link. So another program that changes the folder meanwhile can't lead it somewhere else.

class Fd
{
public:
    explicit Fd(int fd = -1) : m_fd(fd) {}
    Fd(Fd &&other) noexcept : m_fd(std::exchange(other.m_fd, -1)) {}
    Fd &operator=(Fd &&other) noexcept
    {
        std::swap(m_fd, other.m_fd);
        return *this;
    }
    ~Fd();
    operator int() const { return m_fd; }

private:
    int m_fd;
};

// A private folder beside the place where the files go, so that moving them there is one step that is done or not done.
// It has only files, with numbers for names.
class Stage
{
public:
    explicit Stage(int folder, const QByteArray &path); // the open folder, and its path for the list of what was left behind
    ~Stage();
    bool good() const { return m_fd >= 0; }
    int error() const { return m_error; }
    int fd() const { return m_fd; }
    static void sweep(); // removes the ones of programs that were killed

    static inline QString ledger; // where that list is

private:
    static void empty(int folder);
    Fd m_parent, m_fd;
    QByteArray m_name, m_note;
    int m_error = 0;
};

// Moves a file to where nothing is, or to where "over" allows to replace a file. 0 or the error; EEXIST when it is taken.
int moveFile(int from, const char *name, int to, const char *as, bool over);

class Placer
{
public:
    enum Choice { Replace, Skip, Both, Cancel };
    struct Clash {
        QString path;
        qint64 size, time, oldSize, oldTime;
    };
    struct Left {
        QString path;
        enum Why { Outside, Long, Special, LinkOut, Damaged, Failed } why;
    };
    struct Report {
        int files = 0, folders = 0, skipped = 0, renamed = 0, left = 0;
        QList<Left> some; // the first ones of "left"
        QByteArray first; // the first thing that was placed, its name
        int error = 0;
        bool cancelled = false;
    };

    Placer(const Index &index, int folder, int stage)
        : m_index(index)
        , m_folder(folder)
        , m_stage(stage)
    {
    }
    std::function<Choice(const Clash &)> ask;
    std::function<bool()> stopped = [] { return false; };
    bool linksOut = false; // make those that lead out of the folder too
    bool readOnly = false;
    bool needWhole = true;

    bool check(const QList<int> &nodes); // asks about what is there already; false when cancelled
    Report place(const QList<int> &nodes);

    static bool leadsOut(const QByteArray &target, int depth); // from a link that is this deep

private:
    void look(int node, int parent, int depth);
    void put(int node, int parent, int depth);
    void folder(int node, int parent, int depth);
    int settle(int node, int parent, const char *from, bool isLink);
    void leave(int node, Left::Why why);

    const Index &m_index;
    int m_folder;
    const int m_stage;
    QHash<int, Choice> m_choices;
    std::optional<Choice> m_always;
    QHash<int, int> m_uses; // of the data of an entry
    int m_number = 0;
    mode_t m_mask = 0;
    Report m_report;

public:
    void always(Choice choice) { m_always = choice; }
    void take(const Placer &other) { m_choices = other.m_choices; } // the answers
    void into(int folder) { m_folder = folder; }
};
