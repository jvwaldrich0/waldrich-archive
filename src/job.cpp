// SPDX-License-Identifier: GPL-3.0-or-later
#include "job.h"
#include "names.h"
#include "request.h"

#include <QDir>
#include <QFileInfo>
#include <archive.h>
#include <cerrno>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/eventfd.h>
#include <sys/socket.h>
#include <sys/statvfs.h>
#include <sys/wait.h>
#include <unistd.h>

using namespace Qt::StringLiterals;
using namespace Wire;

extern char **environ;

Job::Job(Plan plan, QObject *parent)
    : QThread(parent)
    , plan(std::move(plan))
    , m_wake(eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK))
    , m_password(this->plan.password)
{
    setStackSize(4 << 20);
}

Job::~Job()
{
    cancel();
    wait();
    close(m_wake);
}

void Job::cancel()
{
    m_cancelled = true;
    const quint64 one = 1;
    if (::write(m_wake, &one, sizeof one) < 0)
        qWarning("no way to wake the job");
    if (m_waiting.exchange(false)) {
        m_answer = {};
        m_answered.release();
    }
}

void Job::answer(const Answer &answer)
{
    if (m_waiting.exchange(false)) {
        m_answer = answer;
        m_answered.release();
    }
}

Job::Answer Job::ask(const Question &question)
{
    m_waiting = true;
    if (m_cancelled) {
        m_waiting = false;
        return {};
    }
    Q_EMIT asked(question);
    m_answered.acquire();
    return m_answer;
}

void Job::fail(int number, const QString &name)
{
    result.error = number == ENOSPC || number == EDQUOT ? NoSpace : number == EACCES || number == EPERM || number == EROFS ? Denied : number == ENOENT ? Missing : Error::Write;
    result.name = name;
}

void Job::run()
{
    switch (plan.kind) {
    case List:
        list();
        break;
    case Extract:
        extract();
        break;
    case Test:
        test();
        break;
    default:
        write();
    }
    if (m_cancelled && result.error != Fine)
        result.error = Cancelled;
}

static QByteArray signOf(const struct stat &about)
{
    return QByteArray::number(quint64(about.st_ino)) + ' ' + QByteArray::number(about.st_size) + ' ' + QByteArray::number(about.st_mtim.tv_sec) + '.' + QByteArray::number(about.st_mtim.tv_nsec);
}

QString Job::summary(const QString &path)
{
    struct stat about;
    return stat(QFile::encodeName(path).constData(), &about) ? QString() : QString::fromLatin1(signOf(about));
}

Fd Job::openArchive()
{
    Fd fd(open(QFile::encodeName(plan.archive).constData(), O_RDONLY | O_NONBLOCK | O_NOCTTY | O_CLOEXEC));
    struct stat about;
    if (fd < 0) {
        fail(errno);
        return fd;
    }
    if (fstat(fd, &about) || !S_ISREG(about.st_mode)) {
        result.error = NotArchive;
        return Fd();
    }
    m_size = about.st_size;
    return fd;
}

// Runs the helper once, and takes in what it says. Nothing of it is believed before it was looked at: a hostile
// archive may have taken over the process.
Job::Told Job::talk(const Request &request, int archive, int out, int folder, Index *index, qint64 total)
{
    Told told;
    int ends[2];
    if (socketpair(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0, ends))
        return told;
    const Fd ours(ends[0]);
    pid_t pid = 0;
    {
        // numbers far from those that the helper gets, as giving a file its own number would close it
        const Fd theirs(fcntl(ends[1], F_DUPFD_CLOEXEC, 100)), a(archive < 0 ? -1 : fcntl(archive, F_DUPFD_CLOEXEC, 100)), o(out < 0 ? -1 : fcntl(out, F_DUPFD_CLOEXEC, 100)), f(folder < 0 ? -1 : fcntl(folder, F_DUPFD_CLOEXEC, 100));
        close(ends[1]);
        posix_spawn_file_actions_t actions;
        posix_spawn_file_actions_init(&actions);
        posix_spawn_file_actions_addopen(&actions, STDIN_FILENO, "/dev/null", O_RDONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
        posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0); // what the library says there helps nobody
        for (const auto &[from, to] : {std::pair<int, int>(theirs, Talk), std::pair<int, int>(a, Wire::Archive), std::pair<int, int>(o, Out), std::pair<int, int>(f, Folder)})
            if (from >= 0)
                posix_spawn_file_actions_adddup2(&actions, from, to);
        char name[] = "waldrich-archive", flag[] = "--engine";
        char *arguments[] = {name, flag, nullptr};
        if (posix_spawn(&pid, "/proc/self/exe", &actions, nullptr, arguments, environ))
            pid = 0;
        posix_spawn_file_actions_destroy(&actions);
    }
    if (!pid)
        return told;
    const QByteArray asked = pack(request);
    const quint32 length = quint32(asked.size());
    const QByteArray all = QByteArray(reinterpret_cast<const char *>(&length), sizeof length) + asked;
    bool good = true;
    for (qsizetype at = 0; at < all.size() && good;) {
        const ssize_t sent = send(ours, all.constData() + at, size_t(all.size() - at), MSG_NOSIGNAL);
        good = sent > 0 || errno == EINTR;
        at += qMax<ssize_t>(sent, 0);
    }

    std::string buffer;
    QElapsedTimer clock;
    clock.start();
    bool ended = false;
    std::vector<char> chunk(1 << 18);
    while (good && !ended) {
        pollfd wait[2] = {{ours, POLLIN, 0}, {m_wake, POLLIN, 0}};
        if (poll(wait, 2, -1) < 0 && errno != EINTR)
            break;
        if (m_cancelled)
            break;
        if (!wait[0].revents)
            continue;
        const ssize_t got = recv(ours, chunk.data(), chunk.size(), MSG_DONTWAIT);
        if (got < 0 && (errno == EAGAIN || errno == EINTR))
            continue;
        if (got <= 0)
            break;
        buffer.append(chunk.data(), size_t(got));
        size_t at = 0;
        while (good && !ended && buffer.size() - at >= sizeof(Header)) {
            Header header;
            memcpy(&header, buffer.data() + at, sizeof header);
            if (header.length > MostLength) {
                good = false;
                break;
            }
            if (buffer.size() - at - sizeof header < header.length)
                break;
            const char *body = buffer.data() + at + sizeof header;
            at += sizeof header + header.length;
            switch (header.kind) {
            case Begin: {
                BeginBody begin;
                if ((good = header.length == sizeof begin) && index) {
                    memcpy(&begin, body, sizeof begin);
                    index->format = begin.format;
                    index->filter = begin.filter;
                    index->filters = qBound(0, begin.filters, 100);
                }
                break;
            }
            case Entry: {
                EntryHead head;
                if (!(good = header.length >= sizeof head))
                    break;
                memcpy(&head, body, sizeof head);
                good = header.length - sizeof head == quint64(head.name) + head.target && (!index || index->add(head, body + sizeof head));
                break;
            }
            case Whole: {
                qint32 which = -1;
                if (!(good = header.length == sizeof which))
                    break;
                memcpy(&which, body, sizeof which);
                if (index && (good = which >= 0 && size_t(which) < index->entries.size())) {
                    index->entries[which].whole = true;
                    index->entries[index->source(which)].whole = true;
                }
                break;
            }
            case Total:
                if ((good = header.length == sizeof total))
                    memcpy(&total, body, sizeof total);
                break;
            case Progress: {
                ProgressBody now;
                if (!(good = header.length == sizeof now))
                    break;
                memcpy(&now, body, sizeof now);
                if (total > 0)
                    Q_EMIT progress(qBound<qint64>(0, now.written, total), total);
                else
                    Q_EMIT progress(qBound<qint64>(0, now.read, m_size), m_size);
                break;
            }
            case Left:
                if (told.lost.size() < 200)
                    told.lost.append(Names::shown(QByteArrayView(body, header.length)));
                break;
            case End: {
                EndBody end;
                if (!(good = header.length >= sizeof end))
                    break;
                memcpy(&end, body, sizeof end);
                ended = true;
                told.error = end.error >= Fine && end.error <= Error::Write ? Error(end.error) : Stopped;
                told.name = QByteArray(body + sizeof end, header.length - sizeof end);
                told.entries = qMax(0, end.entries);
                told.left = qMax(0, end.left);
                told.bytes = qMax<qint64>(0, end.bytes);
                break;
            }
            default:
                good = false;
            }
        }
        buffer.erase(0, at);
    }
    kill(pid, SIGKILL); // it has said all, or is not wanted any more
    waitpid(pid, nullptr, 0);
    if (m_cancelled)
        told.error = Cancelled;
    return told;
}

bool Job::askPassword(const Told &told)
{
    if (told.error != NeedsPassword && told.error != WrongPassword)
        return false;
    const Answer given = ask({.kind = Question::Password, .again = told.error == WrongPassword && !m_password.isEmpty(), .name = QFileInfo(plan.archive).fileName()});
    if (!given.yes)
        cancel();
    m_password = given.password;
    return given.yes;
}

static QByteArray loneName(const QString &archive) // of the one file in "notes.txt.gz"
{
    const QByteArray name = QFile::encodeName(QFileInfo(archive).fileName());
    const qsizetype at = name.lastIndexOf('.');
    return at > 0 ? name.first(at) : name + ".out";
}

void Job::list()
{
    const Fd archive = openArchive();
    if (archive < 0)
        return;
    result.index = std::make_shared<Index>();
    result.index->lone = loneName(plan.archive);
    const Told told = talk({.op = Wire::List, .password = m_password}, archive, -1, -1, result.index.get(), 0);
    result.error = told.error;
    result.left = told.left;
    if (told.error != Cancelled)
        result.index->build(plan.encoding);
}

void Job::test()
{
    const Fd archive = openArchive();
    if (archive < 0)
        return;
    Told told;
    do
        told = talk({.op = Wire::Test, .password = m_password}, archive, -1, -1, nullptr, 0);
    while (askPassword(told));
    result.error = told.error;
    result.name = Names::shown(told.name);
    result.entries = told.entries;
    result.left = told.left;
    result.bytes = told.bytes;
    result.password = m_password;
}

static qint64 freeSpace(int folder) // less a part that a full disk needs to stay usable
{
    struct statvfs disk;
    if (fstatvfs(folder, &disk))
        return std::numeric_limits<qint64>::max();
    const qint64 all = qint64(disk.f_blocks) * qint64(disk.f_frsize), free = qint64(disk.f_bavail) * qint64(disk.f_frsize);
    return qMax<qint64>(0, free - qMin<qint64>(all / 50, 1ll << 30));
}

void Job::extract()
{
    const Fd archive = openArchive();
    if (archive < 0)
        return;
    const QByteArray where = QFile::encodeName(QDir(plan.folder).absolutePath());
    Fd folder(open(where.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (folder < 0)
        return fail(errno, plan.folder);

    auto fresh = std::make_shared<Index>();
    const Index *index = plan.index.get();
    QList<int> nodes = plan.nodes;
    bool own = false;
    const auto prepare = [&] { // once it is known what is in it
        if (nodes.isEmpty())
            for (int i = 0; i < index->nodes[0].count; ++i)
                nodes.append(index->order[i]);
        own = plan.own == Plan::Always || (plan.own == Plan::Auto && nodes.size() > 1);
    };
    std::optional<Placer::Choice> always;
    if (plan.always >= 0)
        always = Placer::Choice(plan.always);
    const auto ready = [&](Placer &placer) {
        placer.linksOut = plan.linksOut;
        placer.readOnly = plan.readOnly;
        placer.stopped = [this] { return m_cancelled.load(); };
        if (always)
            placer.always(*always);
        placer.ask = [&](const Placer::Clash &clash) {
            if (always)
                return *always;
            const Answer answer = ask({.kind = Question::Clash, .name = clash.path, .size = clash.size, .time = clash.time, .oldSize = clash.oldSize, .oldTime = clash.oldTime});
            if (answer.all && answer.choice != Placer::Cancel)
                always = Placer::Choice(answer.choice);
            return Placer::Choice(answer.choice);
        };
    };

    // The questions come before the work where that is possible
    std::unique_ptr<Placer> placer;
    std::optional<Stage> stage;
    qint64 total = 0;
    QSet<int> wanted;
    bool allowed = false;
    const auto space = [&](qint64 need) {
        const qint64 have = freeSpace(folder);
        if (need > have) {
            result.error = NoSpace;
            result.need = need;
            result.have = have;
            return false;
        }
        if (need > qMax(huge, m_size * most) && !allowed) {
            allowed = ask({.kind = Question::Huge, .name = QFileInfo(plan.archive).fileName(), .size = need}).yes;
            if (!allowed)
                cancel();
        }
        return !m_cancelled.load();
    };
    stage.emplace(folder, where);
    if (!stage->good())
        return fail(stage->error(), plan.folder);
    if (index) {
        prepare();
        wanted = index->needed(nodes);
        total = index->weight(wanted);
        if (!space(total)) {
            if (m_cancelled)
                result.error = Cancelled;
            return;
        }
        placer = std::make_unique<Placer>(*index, folder, stage->fd());
        ready(*placer);
        if (!own && !placer->check(nodes)) {
            result.error = Cancelled;
            return;
        }
    }

    Told told;
    for (;;) {
        *fresh = Index();
        fresh->lone = loneName(plan.archive);
        const qint64 have = freeSpace(folder), limit = allowed ? have : qMin(have, qMax(huge, m_size * most));
        told = talk({.op = Wire::Extract, .password = m_password, .all = !index, .wanted = wanted, .most = limit}, archive, -1, stage->fd(), fresh.get(), total);
        if (askPassword(told))
            continue;
        if (told.error == TooMuch && limit < have) { // it holds more than it says
            allowed = ask({.kind = Question::Huge, .name = QFileInfo(plan.archive).fileName(), .size = limit}).yes;
            if (allowed)
                continue;
            cancel();
        } else if (told.error == TooMuch) {
            told.error = NoSpace;
            result.have = have;
        }
        break;
    }
    result.error = told.error;
    result.name = Names::shown(told.name);
    result.left = told.left;
    result.password = m_password;
    if (m_cancelled || told.error == NoSpace || told.error == Error::Write || told.error == WrongPassword || told.error == NeedsPassword || told.error == Memory)
        return;
    if (index) { // is it still the same archive?
        for (const int i : std::as_const(wanted))
            if (size_t(i) < fresh->entries.size() ? fresh->raw(i) != index->raw(i) || fresh->entries[i].type != index->entries[i].type || fresh->entries[i].link != index->entries[i].link : told.error == Fine) {
                result.error = Changed;
                return;
            }
        // from here on the index of before is what counts, with what was read now
        auto merged = std::make_shared<Index>(*index);
        for (size_t i = 0; i < qMin(merged->entries.size(), fresh->entries.size()); ++i)
            merged->entries[i].whole = fresh->entries[i].whole;
        const auto choices = std::move(placer);
        placer = std::make_unique<Placer>(*merged, folder, stage->fd());
        ready(*placer);
        placer->take(*choices);
        fresh = merged;
    } else {
        fresh->build(plan.encoding);
        index = fresh.get();
        prepare();
        placer = std::make_unique<Placer>(*fresh, folder, stage->fd());
        ready(*placer);
    }
    index = fresh.get();
    if (told.error != Fine) {
        int whole = 0;
        for (const int node : index->below(nodes))
            whole += !index->nodes[node].folder && index->nodes[node].entry >= 0 && index->entries[index->source(index->nodes[node].entry)].whole;
        if (!whole || !ask({.kind = Question::Keep, .name = result.name, .size = whole}).yes)
            return;
    }
    if (!plan.index && !own && !placer->check(nodes)) {
        result.error = Cancelled;
        return;
    }

    QByteArray base;
    if (own) { // always a new one
        const QByteArray name = Names::stem(QFile::encodeName(QFileInfo(plan.archive).fileName()));
        base = name;
        for (int i = 2; mkdirat(folder, base.constData(), 0777); ++i) {
            if (errno != EEXIST || i > 9999)
                return fail(errno, plan.folder);
            base = Names::next(name, i);
        }
        Fd inside(openat(folder, base.constData(), O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC));
        if (inside < 0)
            return fail(errno, plan.folder);
        placer->into(inside);
        folder = std::move(inside);
    }
    result.report = placer->place(nodes);
    for (const Index::Refused &one : index->refused)
        if (plan.nodes.isEmpty()) {
            ++result.report.left;
            if (result.report.some.size() < 200)
                result.report.some.append({Names::shown(index->raw(one.entry)), one.why == Index::Refused::Outside ? Placer::Left::Outside : one.why == Index::Refused::Long ? Placer::Left::Long : Placer::Left::Special});
        }
    if (result.report.error)
        fail(result.report.error, plan.folder);
    else if (result.report.cancelled)
        result.error = Cancelled;
    const QString top = QDir(plan.folder).absolutePath();
    result.path = own ? top + u'/' + QFile::decodeName(base) : nodes.size() == 1 && !result.report.first.isEmpty() ? top + u'/' + QFile::decodeName(result.report.first) : top;
}

Format Job::writable(const Index &index)
{
    const int family = index.format & ARCHIVE_FORMAT_BASE_MASK;
    if (family == ARCHIVE_FORMAT_ZIP)
        return Zip;
    if (family == ARCHIVE_FORMAT_7ZIP)
        return SevenZip;
    if (family != ARCHIVE_FORMAT_TAR || index.filters > 2)
        return None;
    switch (index.filter) {
    case ARCHIVE_FILTER_NONE:
        return Tar;
    case ARCHIVE_FILTER_GZIP:
        return TarGz;
    case ARCHIVE_FILTER_BZIP2:
        return TarBz2;
    case ARCHIVE_FILTER_XZ:
        return TarXz;
    case ARCHIVE_FILTER_ZSTD:
        return TarZst;
    case ARCHIVE_FILTER_LZ4:
        return TarLz4;
    }
    return None;
}

// A new archive, or a new version of one. It is written in a folder on the side, and only takes the place of the old
// one when it is whole and was read again.
void Job::write()
{
    const bool edit = plan.kind == Edit;
    const QFileInfo asked(plan.archive);
    const QString path = edit ? asked.canonicalFilePath() : asked.absoluteFilePath(); // through a link, to the file
    const QByteArray where = QFile::encodeName(QFileInfo(path).path());
    QByteArray name = QFile::encodeName(QFileInfo(path).fileName());
    const Fd folder(open(where.constData(), O_RDONLY | O_DIRECTORY | O_CLOEXEC));
    if (folder < 0 || name.isEmpty())
        return fail(folder < 0 ? errno : ENOENT, QFileInfo(path).path());
    Fd old;
    struct stat before{};
    if (edit) {
        old = openArchive();
        if (old < 0)
            return;
        if (fstat(old, &before) || faccessat(folder, name.constData(), W_OK, 0))
            return fail(EACCES, path);
    }
    Request request{.op = edit ? Wire::Edit : Wire::Create, .password = m_password, .format = plan.format};
    if (edit && !plan.index)
        return fail(EINVAL);
    if (edit)
        request.format = writable(*plan.index);
    if (request.format == None) {
        result.error = Method;
        return;
    }

    // the names that the new files get in the archive
    QSet<QByteArray> taken;
    QHash<int, QByteArray> &names = request.names;
    const QByteArray prefix = plan.into.isEmpty() ? QByteArray() : QFile::encodeName(plan.into) + '/';
    if (edit) {
        const Index &index = *plan.index;
        QSet<int> gone = index.below(plan.drop);
        int into = plan.into.isEmpty() ? 0 : index.find(QFile::encodeName(plan.into), true);
        // files with a name that is there already: which one stays?
        QStringList files;
        std::optional<Placer::Choice> always;
        if (plan.always >= 0)
            always = Placer::Choice(plan.always);
        for (const QString &file : plan.files) {
            const QFileInfo about(file);
            const QByteArray one = QFile::encodeName(about.fileName());
            const bool folderHere = about.isDir() && !about.isSymLink();
            const int same = into < 0 ? -1 : index.child(into, std::string_view(one.constData(), size_t(one.size())), folderHere);
            if (same < 0) {
                files.append(file);
                continue;
            }
            Placer::Choice choice = always.value_or(Placer::Cancel);
            if (!always) {
                const Index::Node &node = index.nodes[same];
                const Answer answer = ask({.kind = Question::Clash, .name = index.path(same), .size = folderHere ? -1 : about.size(), .time = about.lastModified().toSecsSinceEpoch(), .oldSize = node.size, .oldTime = node.entry >= 0 ? index.entries[node.entry].time : 0, .link = true});
                choice = Placer::Choice(answer.choice);
                if (answer.all && choice != Placer::Cancel)
                    always = choice;
            }
            if (choice == Placer::Cancel) {
                result.error = Cancelled;
                return;
            }
            if (choice == Placer::Skip)
                continue;
            if (choice == Placer::Replace)
                gone.unite(index.below({same}));
            files.append(file);
        }
        if (files.isEmpty() && plan.drop.isEmpty())
            return; // all of them were skipped
        if (into >= 0)
            for (int i = 0; i < index.nodes[into].count; ++i)
                if (const int node = index.order[index.nodes[into].first + i]; !gone.contains(node))
                    taken.insert(index.bytes(node));
        for (const QString &file : std::as_const(files)) {
            const QByteArray one = QFile::encodeName(QFileInfo(file).fileName());
            QByteArray as = one;
            for (int i = 2; taken.contains(as); ++i)
                as = Names::next(one, i);
            taken.insert(as);
            request.sources.append({QFile::encodeName(QFileInfo(file).absoluteFilePath()), prefix + as});
        }
        for (size_t i = 0; i < index.entries.size(); ++i) // earlier versions of a file go with it, or they would come back
            if (index.entries[i].node >= 0 && gone.contains(index.entries[i].node))
                request.drop.insert(int(i));
        // names in old letters become UTF-8, as the new archive has nothing else
        const bool strict = request.format == Zip || request.format == SevenZip;
        const auto pathOf = [&](int node) {
            QByteArray all;
            for (; node > 0; node = index.nodes[node].parent)
                all = all.isEmpty() ? index.bytes(node) : index.bytes(node) + '/' + all;
            return all;
        };
        if (strict || !plan.encoding.isEmpty())
            for (size_t i = 0; i < index.entries.size(); ++i)
                if (index.entries[i].node >= 0 && !request.drop.contains(int(i)) && !index.raw(int(i)).isValidUtf8())
                    names[int(i)] = pathOf(index.entries[i].node);
        for (size_t i = 0; i < index.entries.size() && !request.apart; ++i)
            request.apart = Names::apart(index.raw(int(i)));
        // the data of a file that goes may belong to a hard link that stays: that one becomes the file
        QHash<int, int> heir;
        for (size_t i = 0; i < index.entries.size(); ++i)
            if (const int link = index.entries[i].link; link >= 0 && request.drop.contains(link) && !request.drop.contains(int(i)) && !heir.contains(link))
                heir[link] = int(i);
        for (auto it = heir.cbegin(); it != heir.cend(); ++it) {
            request.drop.remove(it.key());
            request.drop.insert(it.value());
            names[it.key()] = names.value(it.value(), index.raw(it.value()));
        }
    } else {
        for (const QString &file : plan.files) {
            const QByteArray one = QFile::encodeName(QFileInfo(file).fileName());
            QByteArray as = one;
            for (int i = 2; taken.contains(as); ++i)
                as = Names::next(one, i);
            taken.insert(as);
            request.sources.append({QFile::encodeName(QFileInfo(file).absoluteFilePath()), as});
        }
    }

    Stage stage(folder, where);
    if (!stage.good())
        return fail(stage.error(), QFileInfo(path).path());
    Told told;
    Fd out;
    for (;;) {
        out = Fd(openat(stage.fd(), "new", O_RDWR | O_CREAT | O_TRUNC | O_CLOEXEC, 0600));
        if (out < 0)
            return fail(errno, path);
        request.password = m_password;
        told = talk(request, old, out, stage.fd(), nullptr, 0);
        if (told.error == Unread && !request.skip) {
            request.skip = ask({.kind = Question::Unread, .name = Names::shown(told.name)}).yes;
            if (request.skip)
                continue;
            cancel();
            told.error = Cancelled;
        }
        if (!edit || !askPassword(told))
            break;
    }
    result.error = told.error;
    result.name = Names::shown(told.name);
    result.left = told.left;
    result.entries = told.entries;
    result.bytes = told.bytes;
    result.password = m_password;
    for (const QString &one : std::as_const(told.lost))
        result.report.some.append({one, Placer::Left::Failed});
    result.report.left = told.left;
    if (told.error != Fine)
        return;
    struct stat about;
    if (fsync(out) || fstat(out, &about) || !about.st_size)
        return fail(errno, path);

    if (!edit) {
        fchmod(out, 0666 & ~[] {
            QFile status(u"/proc/self/status"_s);
            const QByteArray all = status.open(QFile::ReadOnly) ? status.readAll() : QByteArray();
            const qsizetype at = all.indexOf("Umask:");
            return at < 0 ? 022u : all.mid(at + 6, 8).simplified().split(' ').first().toUInt(nullptr, 8);
        }());
        QByteArray as = name;
        int error = 0;
        for (int i = 2;; ++i) {
            error = m_cancelled ? ECANCELED : moveFile(stage.fd(), "new", folder, as.constData(), plan.replace);
            if (error != EEXIST || i > 9999)
                break;
            as = Names::next(name, i);
        }
        if (error)
            return fail(error, path);
        fsync(folder);
        result.path = QFileInfo(path).path() + u'/' + QFile::decodeName(as);
        return;
    }

    // Is the new one good? It is read as if it came from somewhere else.
    m_size = about.st_size;
    Index again;
    const Told check = talk({.op = Wire::Test, .password = m_password}, out, -1, -1, &again, 0);
    if (m_cancelled || check.error != Fine || check.left || again.entries.size() != size_t(told.entries)) {
        result.error = m_cancelled ? Cancelled : Full;
        return;
    }
    fchmod(out, before.st_mode & 07777);
    // Both change places in one step. If what comes out isn't the file that was read, somebody else saved it meanwhile.
    const auto unchanged = [&](int at, const char *file) {
        struct stat now;
        return !fstatat(at, file, &now, AT_SYMLINK_NOFOLLOW) && signOf(now) == signOf(before);
    };
    if (!unchanged(folder, name.constData())) {
        result.error = Changed;
        return;
    }
    if (!renameat2(stage.fd(), "new", folder, name.constData(), RENAME_EXCHANGE)) {
        if (!unchanged(stage.fd(), "new")) {
            renameat2(stage.fd(), "new", folder, name.constData(), RENAME_EXCHANGE);
            result.error = Changed;
            return;
        }
    } else if (const int error = moveFile(stage.fd(), "new", folder, name.constData(), true)) {
        return fail(error, path);
    }
    fsync(folder);
    result.path = path;
}
