// SPDX-License-Identifier: GPL-3.0-or-later
#include "place.h"
#include "names.h"

#include <QDir>
#include <QLockFile>
#include <QRandomGenerator>
#include <QSaveFile>
#include <cerrno>
#include <cstdio>
#include <dirent.h>
#include <fcntl.h>
#include <sys/file.h>
#include <sys/sendfile.h>
#include <unistd.h>

using namespace Qt::StringLiterals;
using namespace Wire;

Fd::~Fd()
{
    if (m_fd >= 0)
        close(m_fd);
}

// The list has a line for each folder that is in use, written before the folder is made: one that was killed at any
// moment is found. The names are random, so nobody else has made a folder that is in the list. "then" is done while no
// other program can change the list.
static void changeLedger(const std::function<void(QList<QByteArray> &)> &change, const std::function<void()> &then = {})
{
    if (Stage::ledger.isEmpty())
        return then ? then() : void();
    QDir().mkpath(QFileInfo(Stage::ledger).path());
    QLockFile lock(Stage::ledger + u".lock"_s);
    if (lock.tryLock(3000)) {
        QFile file(Stage::ledger);
        QList<QByteArray> lines = file.open(QFile::ReadOnly) ? file.readAll().split('\n') : QList<QByteArray>();
        file.close();
        lines.removeAll(QByteArray());
        const auto before = lines;
        change(lines);
        QSaveFile out(Stage::ledger);
        if (lines != before && out.open(QFile::WriteOnly)) {
            for (const QByteArray &line : std::as_const(lines))
                out.write(line + '\n');
            out.commit();
        }
    }
    if (then)
        then();
}

static const QByteArray mark = ".waldrich-archive-";

Stage::Stage(int folder, const QByteArray &path)
    : m_parent(fcntl(folder, F_DUPFD_CLOEXEC, 10))
    , m_name(mark + QByteArray::number(QRandomGenerator::system()->generate64(), 36))
    , m_note((path + '/' + m_name).toPercentEncoding("/"))
{
    if (faccessat(m_parent, ".", W_OK | X_OK, 0)) {
        m_error = errno;
        return;
    }
    changeLedger([this](auto &lines) { lines.append(m_note); }, [this] {
        if (!mkdirat(m_parent, m_name.constData(), 0700))
            m_fd = Fd(openat(m_parent, m_name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        m_error = errno;
        flock(m_fd, LOCK_EX | LOCK_NB);
    });
}

void Stage::empty(int folder)
{
    const int other = openat(folder, ".", O_RDONLY | O_DIRECTORY | O_CLOEXEC);
    DIR *dir = other < 0 ? nullptr : fdopendir(other);
    if (!dir)
        return;
    while (const dirent *one = readdir(dir))
        if (strcmp(one->d_name, ".") && strcmp(one->d_name, ".."))
            unlinkat(folder, one->d_name, 0);
    closedir(dir);
}

Stage::~Stage()
{
    if (m_fd >= 0) {
        empty(m_fd);
        struct stat ours, there;
        if (!fstat(m_fd, &ours) && !fstatat(m_parent, m_name.constData(), &there, AT_SYMLINK_NOFOLLOW) && ours.st_ino == there.st_ino && ours.st_dev == there.st_dev)
            unlinkat(m_parent, m_name.constData(), AT_REMOVEDIR);
    }
    changeLedger([this](auto &lines) { lines.removeAll(m_note); });
}

void Stage::sweep()
{
    if (!QFileInfo::exists(ledger))
        return;
    changeLedger([](QList<QByteArray> &lines) {
        lines.removeIf([](const QByteArray &line) {
            const QByteArray path = QByteArray::fromPercentEncoding(line);
            if (!path.startsWith('/') || !path.sliced(path.lastIndexOf('/') + 1).startsWith(mark))
                return true;
            const Fd fd(open(path.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
            struct stat about;
            if (fd < 0)
                return errno == ENOENT && QFileInfo::exists(QFileInfo(QFile::decodeName(path)).path()); // its disk may only be away
            if (fstat(fd, &about) || about.st_uid != getuid())
                return true;
            if (flock(fd, LOCK_EX | LOCK_NB))
                return false; // in use
            empty(fd);
            rmdir(path.constData());
            return true;
        });
    });
}

static int copyFile(int from, const char *name, int to, const char *as, bool over)
{
    const Fd in(openat(from, name, O_RDONLY | O_NOFOLLOW | O_CLOEXEC));
    struct stat about;
    if (in < 0 || fstat(in, &about))
        return errno;
    const QByteArray part = mark + QByteArray::number(QRandomGenerator::system()->generate64(), 36);
    const Fd out(openat(to, part.constData(), O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (out < 0)
        return errno;
    int error = 0;
    for (off_t rest = about.st_size; rest > 0 && !error;) {
        const ssize_t done = sendfile(out, in, nullptr, size_t(qMin<off_t>(rest, 1 << 26)));
        if (done <= 0 && errno != EINTR)
            error = done ? errno : EIO;
        else
            rest -= qMax<ssize_t>(done, 0);
    }
    const timespec times[2] = {about.st_atim, about.st_mtim};
    if (!error && (fchmod(out, about.st_mode & 0777) || futimens(out, times)) && errno != EPERM)
        error = errno;
    if (!error)
        error = moveFile(to, part.constData(), to, as, over);
    if (error)
        unlinkat(to, part.constData(), 0);
    return error;
}

int moveFile(int from, const char *name, int to, const char *as, bool over)
{
    if (over) {
        if (!renameat(from, name, to, as))
            return 0;
        return errno == EXDEV ? copyFile(from, name, to, as, true) : errno;
    }
    if (!renameat2(from, name, to, as, RENAME_NOREPLACE))
        return 0;
    if (errno == EXDEV)
        return copyFile(from, name, to, as, false);
    if (errno != EINVAL && errno != ENOSYS)
        return errno;
    // a file system that can't promise that nothing is replaced: a second name does
    if (!linkat(from, name, to, as, 0))
        return unlinkat(from, name, 0) ? errno : 0;
    if (errno != EPERM && errno != EOPNOTSUPP && errno != ENOSYS && errno != EINVAL)
        return errno;
    // nor this one: with an empty file of ours in its place first, that nobody else can have made
    const Fd first(openat(to, as, O_WRONLY | O_CREAT | O_EXCL | O_NOFOLLOW | O_CLOEXEC, 0600));
    if (first < 0)
        return errno;
    if (!renameat(from, name, to, as))
        return 0;
    const int error = errno;
    unlinkat(to, as, 0);
    return error;
}

bool Placer::leadsOut(const QByteArray &target, int depth)
{
    if (target.isEmpty() || target.startsWith('/'))
        return true;
    bool down = false;
    for (const QByteArray &part : target.split('/')) {
        if (part.isEmpty() || part == ".")
            continue;
        if (part != "..")
            down = true;
        else if (down || --depth < 0) // after a name it depends on what that name is
            return true;
    }
    return false;
}

void Placer::leave(int node, Left::Why why)
{
    if (++m_report.left; m_report.some.size() < 200)
        m_report.some.append({m_index.path(node), why});
}

// The questions, before anything is moved
void Placer::look(int node, int parent, int depth)
{
    const Index::Node &n = m_index.nodes[node];
    const QByteArray name = m_index.bytes(node);
    struct stat there;
    if (m_report.cancelled || fstatat(parent, name.constData(), &there, AT_SYMLINK_NOFOLLOW))
        return;
    if (n.folder != S_ISDIR(there.st_mode))
        return; // it gets another name
    if (n.folder) {
        const Fd fd(openat(parent, name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        for (int i = 0; fd >= 0 && i < n.count && !m_report.cancelled; ++i)
            look(m_index.order[n.first + i], fd, depth + 1);
        return;
    }
    const Index::Entry &e = m_index.entries[n.entry];
    if (e.type == Link && !linksOut && leadsOut(m_index.target(n.entry), depth))
        return;
    const Choice choice = m_always ? *m_always : ask ? ask({m_index.path(node), n.size, e.time, there.st_size, there.st_mtim.tv_sec}) : Both;
    m_report.cancelled |= choice == Cancel || stopped();
    m_choices[node] = choice;
}

bool Placer::check(const QList<int> &roots)
{
    for (const int node : roots)
        look(node, m_folder, 0);
    return !m_report.cancelled;
}

// Gives the file in the stage its place, and another name when it is taken
int Placer::settle(int node, int parent, const char *from, bool isLink)
{
    const QByteArray name = m_index.bytes(node);
    const Choice choice = m_choices.value(node, Both);
    if (choice == Replace) {
        struct stat there;
        if (fstatat(parent, name.constData(), &there, AT_SYMLINK_NOFOLLOW) || !S_ISDIR(there.st_mode)) {
            if (!isLink)
                if (const Fd file(openat(m_stage, from, O_RDONLY | O_NOFOLLOW | O_CLOEXEC)); file >= 0)
                    fsync(file); // the old one is gone after this
            const int error = moveFile(m_stage, from, parent, name.constData(), true);
            if (error != EISDIR && error != ENOTEMPTY && error != EEXIST)
                return error;
        }
    }
    QByteArray as = name;
    for (int i = 2;; ++i) {
        const int error = moveFile(m_stage, from, parent, as.constData(), false);
        if (error != EEXIST || i > 9999) {
            m_report.renamed += !error && i > 2;
            if (!error && m_report.first.isEmpty())
                m_report.first = as;
            return error;
        }
        as = Names::next(name, i);
    }
}

void Placer::folder(int node, int parent, int depth)
{
    const Index::Node &n = m_index.nodes[node];
    QByteArray name = m_index.bytes(node);
    Fd fd;
    bool made = false;
    for (int i = 2; fd < 0; ++i) {
        made = !mkdirat(parent, name.constData(), 0700);
        if (!made && errno != EEXIST) {
            m_report.error = errno;
            return;
        }
        fd = Fd(openat(parent, name.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (fd < 0) { // a file or a link: what is in the folder never goes through it
            if ((errno != ENOTDIR && errno != ELOOP) || i > 9999) {
                m_report.error = errno;
                return;
            }
            name = Names::next(m_index.bytes(node), i);
            m_report.renamed += i == 2;
        }
    }
    ++m_report.folders;
    if (m_report.first.isEmpty())
        m_report.first = name;
    for (int i = 0; i < n.count && !m_report.error && !m_report.cancelled; ++i)
        put(m_index.order[n.first + i], fd, depth + 1);
    if (made) {
        const Index::Entry *e = n.entry >= 0 ? &m_index.entries[n.entry] : nullptr;
        fchmod(fd, (e ? e->mode | 0500 : 0777) & ~m_mask); // the owner can always look into it
        if (e && e->time) {
            const timespec times[2] = {{0, UTIME_OMIT}, {e->time, long(e->nano)}};
            futimens(fd, times);
        }
    }
}

void Placer::put(int node, int parent, int depth)
{
    const Index::Node &n = m_index.nodes[node];
    if ((m_report.cancelled = m_report.cancelled || stopped()))
        return;
    if (n.folder)
        return folder(node, parent, depth);
    if (m_choices.value(node, Both) == Skip) {
        ++m_report.skipped;
        return;
    }
    const Index::Entry &e = m_index.entries[n.entry];
    const timespec times[2] = {{0, UTIME_OMIT}, {e.time, e.time ? long(e.nano) : UTIME_OMIT}};
    QByteArray from;
    if (e.type == Link) {
        const QByteArray target = m_index.target(n.entry);
        if (target.isEmpty() || (!linksOut && leadsOut(target, depth)))
            return leave(node, Left::LinkOut);
        from = 'l' + QByteArray::number(++m_number);
        if (symlinkat(target.constData(), m_stage, from.constData())) {
            if (errno == ENOSPC || errno == EDQUOT)
                m_report.error = errno;
            else
                leave(node, Left::Failed); // a file system without links
            return;
        }
        utimensat(m_stage, from.constData(), times, AT_SYMLINK_NOFOLLOW);
    } else {
        const int source = m_index.source(n.entry);
        if (needWhole && !m_index.entries[source].whole)
            return leave(node, Left::Damaged);
        from = QByteArray::number(source);
        // what the helper left there may be anything
        const Fd file(openat(m_stage, from.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC));
        struct stat about;
        if (file < 0 || fstat(file, &about) || !S_ISREG(about.st_mode))
            return leave(node, Left::Damaged);
        fchmod(file, readOnly ? 0400 : e.mode & 0777 & ~m_mask);
        if (e.time)
            futimens(file, times);
        if (--m_uses[source] > 0) { // others need it too
            const QByteArray other = 'h' + QByteArray::number(++m_number);
            int error = linkat(m_stage, from.constData(), m_stage, other.constData(), 0) ? errno : 0;
            if (error == EPERM || error == EMLINK || error == EOPNOTSUPP || error == ENOSYS)
                error = copyFile(m_stage, from.constData(), m_stage, other.constData(), false);
            if (error) {
                m_report.error = error;
                return;
            }
            from = other;
        }
    }
    const int error = settle(node, parent, from.constData(), e.type == Link);
    if (!error)
        ++m_report.files;
    else if (error == ENOSPC || error == EDQUOT || error == EROFS || error == EACCES || error == EIO)
        m_report.error = error;
    else
        leave(node, Left::Failed); // a name that this file system doesn't take
}

Placer::Report Placer::place(const QList<int> &roots)
{
    QFile status(u"/proc/self/status"_s); // umask() would change it for the other threads
    if (status.open(QFile::ReadOnly))
        for (const QByteArray &line : status.readAll().split('\n'))
            if (line.startsWith("Umask:"))
                m_mask = mode_t(line.mid(6).trimmed().toUInt(nullptr, 8));
    for (const int node : m_index.below(roots))
        if (const int entry = m_index.nodes[node].entry; entry >= 0 && !m_index.nodes[node].folder && m_choices.value(node, Both) != Skip)
            ++m_uses[m_index.source(entry)];
    for (const int node : roots)
        if (!m_report.error)
            put(node, m_folder, 0);
    return m_report;
}
