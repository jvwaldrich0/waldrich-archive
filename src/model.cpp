// SPDX-License-Identifier: GPL-3.0-or-later
#include "model.h"
#include "names.h"
#include "tracker.h"

#include <QDBusConnection>
#include <QDBusMessage>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QDrag>
#include <QFileInfo>
#include <QLocale>
#include <QLockFile>
#include <QMimeData>
#include <QMimeDatabase>
#include <QQuickWindow>
#include <QSettings>
#include <QStandardPaths>
#include <algorithm>
#include <archive.h>
#include <sys/stat.h>
#include <unistd.h>

using namespace Qt::StringLiterals;
using namespace Wire;

static const QString DragPath = u"/DndExtract"_s;

// Dolphin and the desktop ask through this where a drag from an archive ends. It is Ark's way, and KIO knows it.
class DragOut : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.ark.DndExtract")

public:
    explicit DragOut(Model *archive)
        : QObject(archive)
        , m_archive(archive)
    {
    }

public Q_SLOTS:
    Q_SCRIPTABLE void extractSelectedFilesTo(const QString &destination) { m_archive->extractPicked(destination.startsWith("file:"_L1) ? QUrl(destination).toLocalFile() : destination); }

private:
    Model *const m_archive;
};

Model::Model(QObject *parent)
    : QAbstractListModel(parent)
{
    readRecent();
    m_threads.setMaxThreadCount(1);
}

Model::~Model()
{
    if (m_job)
        m_job->cancel();
    m_tracker.reset();
    m_job.reset();
    m_lister.reset();
    m_threads.clear();
    m_threads.waitForDone();
    if (!m_session.isEmpty()) {
        m_sessionLock.reset();
        QDir(m_session).removeRecursively();
    }
}

enum Role { NameRole = Qt::UserRole, FolderRole, SizeRole, DateRole, GlyphRole, PickedRole, PlaceRole, LockedRole, FilesRole, TargetRole };

QHash<int, QByteArray> Model::roleNames() const
{
    return {{NameRole, "name"}, {FolderRole, "folder"}, {SizeRole, "size"}, {DateRole, "date"}, {GlyphRole, "glyph"}, {PickedRole, "chosen"}, {PlaceRole, "place"}, {LockedRole, "locked"}, {FilesRole, "inside"}, {TargetRole, "target"}};
}

static QString glyphOf(const QString &name)
{
    static const QHash<QString, QString> kinds = [] {
        QHash<QString, QString> all;
        const auto put = [&](const QString &glyph, const QString &ends) {
            for (const QString &end : ends.split(u' '))
                all[end] = glyph;
        };
        put(u"image"_s, u"png jpg jpeg webp gif svg bmp tif tiff heic avif jxl ico raw cr2 nef xcf psd"_s);
        put(u"movie"_s, u"mp4 mkv webm mov avi m4v mpg"_s);
        put(u"music-note"_s, u"mp3 flac ogg opus wav m4a aac mid"_s);
        put(u"code"_s, u"c h cpp hpp cc qml js ts jsx tsx py rs go java kt sh html css json xml yml yaml toml php rb lua sql cmake"_s);
        put(u"folder-zip"_s, u"zip 7z rar tar gz xz zst bz2 iso cab jar tgz txz lz4"_s);
        return all;
    }();
    return kinds.value(name.section(u'.', -1).toLower(), u"description"_s);
}

QVariant Model::data(const QModelIndex &at, int role) const
{
    if (!m_index || at.row() < 0 || at.row() >= int(m_rows.size()))
        return {};
    const int node = m_rows[at.row()];
    const Index::Node &n = m_index->nodes[node];
    const Index::Entry *e = n.entry >= 0 ? &m_index->entries[n.entry] : nullptr;
    switch (role) {
    case NameRole:
        return m_index->shown(node);
    case FolderRole:
        return n.folder;
    case SizeRole:
        return e && !n.folder && e->flags & SizeUnknown ? qint64(-1) : n.size;
    case DateRole:
        return e ? e->time : 0;
    case GlyphRole:
        return n.folder ? u"folder"_s : e && e->type == Link ? u"link"_s : glyphOf(m_index->shown(node));
    case PickedRole:
        return m_picked.contains(node);
    case PlaceRole:
        return m_wanted.isEmpty() || n.parent <= 0 ? QString() : m_index->path(n.parent);
    case LockedRole:
        return e && e->flags & Encrypted;
    case FilesRole:
        return n.files;
    case TargetRole:
        return e && e->type == Link ? Names::shown(m_index->target(n.entry)) : QString();
    }
    return {};
}

QString Model::title() const
{
    return m_path.isEmpty() ? QString() : Names::shown(QFile::encodeName(QFileInfo(m_path).fileName()));
}

QString Model::kind() const
{
    if (!m_index)
        return {};
    static const QHash<int, QString> filters{{ARCHIVE_FILTER_GZIP, u"gz"_s}, {ARCHIVE_FILTER_BZIP2, u"bz2"_s}, {ARCHIVE_FILTER_XZ, u"xz"_s}, {ARCHIVE_FILTER_LZMA, u"lzma"_s}, {ARCHIVE_FILTER_LZIP, u"lz"_s}, {ARCHIVE_FILTER_ZSTD, u"zst"_s}, {ARCHIVE_FILTER_LZ4, u"lz4"_s}, {ARCHIVE_FILTER_COMPRESS, u"Z"_s}, {ARCHIVE_FILTER_RPM, u"rpm"_s}, {ARCHIVE_FILTER_UU, u"uu"_s}};
    static const QHash<int, QString> formats{{ARCHIVE_FORMAT_ZIP, u"ZIP"_s}, {ARCHIVE_FORMAT_7ZIP, u"7z"_s}, {ARCHIVE_FORMAT_TAR, u"tar"_s}, {ARCHIVE_FORMAT_RAR, u"RAR"_s}, {ARCHIVE_FORMAT_RAR_V5, u"RAR 5"_s}, {ARCHIVE_FORMAT_ISO9660, u"ISO"_s}, {ARCHIVE_FORMAT_CAB, u"CAB"_s}, {ARCHIVE_FORMAT_CPIO, u"cpio"_s}, {ARCHIVE_FORMAT_LHA, u"LHA"_s}, {ARCHIVE_FORMAT_XAR, u"XAR"_s}, {ARCHIVE_FORMAT_AR, u"ar"_s}, {ARCHIVE_FORMAT_WARC, u"WARC"_s}};
    const QString filter = filters.value(m_index->filter), format = formats.value(m_index->format & ARCHIVE_FORMAT_BASE_MASK);
    return format.isEmpty() ? filter : filter.isEmpty() ? format : format + u'.' + filter;
}

QStringList Model::crumbs() const
{
    QStringList all;
    for (int node = m_node; m_index && node > 0; node = m_index->nodes[node].parent)
        all.prepend(m_index->shown(node));
    return all;
}

QString Model::nameOf(Error error)
{
    static const char *const all[] = {"", "notarchive", "damaged", "password", "password", "locked", "method", "nospace", "toomuch", "toomany", "memory", "unread", "shrunk", "name", "write", "missing", "denied", "changed", "stopped", "cancelled", "check"};
    return QString::fromLatin1(all[error]);
}

// Reading

void Model::openPath(const QString &path)
{
    if (path.isEmpty()) {
        Q_EMIT unopened({}, u"remote"_s);
        return;
    }
    if (busy())
        return;
    m_path = QFileInfo(path).absoluteFilePath();
    m_password.clear();
    m_stay.clear();
    m_oldNames = false;
    beginResetModel();
    m_index.reset();
    m_rows.clear();
    m_node = 0;
    m_wanted.clear();
    endResetModel();
    pickAll(false);
    Q_EMIT opened();
    Q_EMIT moved();
    list({});
}

void Model::reload()
{
    if (busy() || m_path.isEmpty())
        return;
    if (m_index && m_node > 0) {
        QByteArray path;
        for (int node = m_node; node > 0; node = m_index->nodes[node].parent)
            path = path.isEmpty() ? m_index->bytes(node) : m_index->bytes(node) + '/' + path;
        m_stay = QFile::decodeName(path);
    }
    list(m_oldNames && m_index ? m_index->encoding : QByteArray());
}

void Model::setEncoding(const QString &encoding)
{
    if (busy() || m_path.isEmpty())
        return;
    m_stay.clear();
    list(encoding.toLatin1());
}

void Model::list(const QByteArray &encoding)
{
    m_lister.reset(); // ends the one before
    Job::Plan plan;
    plan.archive = m_path;
    plan.encoding = encoding;
    m_lister = std::make_unique<Job>(plan);
    m_loaded = 0;
    connect(m_lister.get(), &Job::progress, this, [this](qint64 done, qint64 total) {
        m_loaded = total > 0 ? qreal(done) / qreal(total) : 0;
        Q_EMIT loadingChanged();
    });
    m_sign = Job::summary(m_path);
    m_onDisk = QFileInfo(m_path).size();
    connect(m_lister.get(), &QThread::finished, this, [this, raw = m_lister.get()] {
        if (raw != m_lister.get())
            return;
        const std::unique_ptr<Job> job = std::move(m_lister);
        const int error = job->result.error; // what could be read of a damaged one is shown; one over the limits isn't damaged
        const bool usable = job->result.index && (error == Fine || (error != TooMany && error != Memory && !job->result.index->entries.empty()));
        const QString name = title();
        m_dragged.clear(); // the numbers of its files are others now
        beginResetModel();
        m_index = usable ? job->result.index : nullptr;
        m_node = 0;
        m_rows.clear();
        if (m_index && !m_stay.isEmpty())
            m_node = qMax(0, m_index->find(QFile::encodeName(m_stay), true));
        m_damaged = usable && job->result.error != Fine;
        m_oldNames = false;
        if (m_index)
            for (size_t i = 0; i < m_index->entries.size() && !m_oldNames; ++i)
                m_oldNames = !m_index->raw(int(i)).isValidUtf8();
        endResetModel();
        pickAll(false);
        if (usable) {
            if (!m_damaged)
                remember(m_path);
            show(m_node);
        } else {
            m_path.clear();
            if (job->result.error == Missing) {
                readRecent();
                if (m_recent.removeAll(job->plan.archive))
                    keepRecent();
            }
        }
        Q_EMIT loadingChanged();
        Q_EMIT opened();
        Q_EMIT moved();
        if (!usable)
            Q_EMIT unopened(name, nameOf(job->result.error));
    });
    m_lister->start();
    Q_EMIT loadingChanged();
}

void Model::closeArchive()
{
    if (busy())
        return;
    m_lister.reset();
    beginResetModel();
    m_index.reset();
    m_rows.clear();
    endResetModel();
    m_path.clear();
    m_password.clear();
    m_node = 0;
    m_wanted.clear();
    pickAll(false);
    Q_EMIT loadingChanged();
    Q_EMIT opened();
    Q_EMIT moved();
}

void Model::check()
{
    if (m_index && !busy() && !m_lister && Job::summary(m_path) != m_sign && QFileInfo::exists(m_path))
        reload();
}

// The list

void Model::show(int node)
{
    m_node = node;
    m_wanted.clear();
    arrange();
}

void Model::enter(int row)
{
    if (row < 0 || row >= int(m_rows.size()) || !m_index->nodes[m_rows[row]].folder)
        return;
    const int node = m_rows[row];
    pickAll(false);
    show(node);
}

void Model::up()
{
    if (!m_index || (m_node == 0 && m_wanted.isEmpty()))
        return;
    const int from = m_node;
    pickAll(false);
    show(m_wanted.isEmpty() ? qMax(0, m_index->nodes[m_node].parent) : m_node);
    if (const auto it = std::ranges::find(m_rows, from); it != m_rows.end())
        pick(int(it - m_rows.begin()), u"only"_s);
}

void Model::goTo(int crumb)
{
    int node = m_node;
    for (int depth = int(crumbs().size()); depth > crumb && node > 0; --depth)
        node = m_index->nodes[node].parent;
    pickAll(false);
    if (m_index)
        show(node);
}

void Model::sortBy(const QString &key)
{
    m_down = key == m_sort && !m_down;
    m_sort = key;
    Q_EMIT sorted();
    arrange();
}

void Model::look(const QString &text)
{
    if (!m_index || text == m_wanted)
        return;
    m_wanted = text;
    pickAll(false);
    arrange();
}

void Model::arrange()
{
    if (!m_index)
        return;
    const int turn = ++m_turn;
    const auto work = [index = m_index, node = m_node, wanted = m_wanted, sort = m_sort, down = m_down] {
        const Index::Node &here = index->nodes[node];
        std::vector<qint32> rows;
        if (wanted.isEmpty()) {
            rows.assign(index->order.begin() + here.first, index->order.begin() + here.first + here.count);
        } else {
            for (const qint32 one : index->order)
                if (index->shown(one).contains(wanted, Qt::CaseInsensitive))
                    rows.push_back(one);
        }
        const auto folder = [&](int n) { return index->nodes[n].folder; };
        const auto time = [&](int n) { return index->nodes[n].entry >= 0 ? index->entries[index->nodes[n].entry].time : 0; };
        if (sort == "size"_L1)
            std::ranges::stable_sort(rows, [&](int a, int b) { return folder(a) != folder(b) ? folder(a) : index->nodes[a].size > index->nodes[b].size; });
        else if (sort == "date"_L1)
            std::ranges::stable_sort(rows, [&](int a, int b) { return folder(a) != folder(b) ? folder(a) : time(a) > time(b); });
        if (down) { // the folders stay first
            const auto files = std::ranges::stable_partition(rows, folder).begin();
            std::reverse(rows.begin(), files);
            std::reverse(files, rows.end());
        }
        return rows;
    };
    const auto take = [this](std::vector<qint32> rows) {
        beginResetModel();
        m_rows = std::move(rows);
        endResetModel();
        Q_EMIT moved();
    };
    if (m_index->nodes.size() < 30000)
        return take(work());
    m_threads.start([this, turn, work, take] {
        auto rows = work();
        QMetaObject::invokeMethod(this, [this, turn, take, rows = std::move(rows)]() mutable {
            if (turn == m_turn)
                take(std::move(rows));
        }, Qt::QueuedConnection);
    });
}

void Model::pick(int row, const QString &how)
{
    if (row < 0 || row >= int(m_rows.size()))
        return;
    if (how == "turn"_L1) {
        if (!m_picked.remove(m_rows[row]))
            m_picked.insert(m_rows[row]);
        m_anchor = row;
    } else {
        m_picked.clear();
        const int from = how == "to"_L1 && m_anchor >= 0 && m_anchor < int(m_rows.size()) ? m_anchor : row;
        for (int i = qMin(from, row); i <= qMax(from, row); ++i)
            m_picked.insert(m_rows[i]);
        m_anchor = from;
    }
    tally();
}

void Model::pickAll(bool on)
{
    m_picked = on ? QSet<int>(m_rows.begin(), m_rows.end()) : QSet<int>();
    m_anchor = -1;
    tally();
}

void Model::tally()
{
    m_pickedWeight = 0;
    for (const int node : std::as_const(m_picked))
        m_pickedWeight += m_index->nodes[node].size;
    if (!m_rows.empty())
        Q_EMIT dataChanged(index(0), index(int(m_rows.size()) - 1), {PickedRole});
    Q_EMIT pickedChanged();
}

int Model::rowOf(const QString &start, int from) const
{
    const int all = int(m_rows.size());
    for (int i = 0; i < qMin(all, 50000); ++i)
        if (const int row = (from + i) % all; m_index->shown(m_rows[row]).startsWith(start, Qt::CaseInsensitive))
            return row;
    return -1;
}

QList<int> Model::pickedNodes() const // without what is in another one that is picked
{
    QList<int> all;
    for (const int node : m_picked) {
        int up = m_index->nodes[node].parent;
        while (up > 0 && !m_picked.contains(up))
            up = m_index->nodes[up].parent;
        if (up <= 0)
            all.append(node);
    }
    std::ranges::sort(all);
    return all;
}

// Tasks

Job::Plan Model::planFor(Job::Kind kind) const
{
    Job::Plan plan;
    plan.kind = kind;
    plan.archive = m_path;
    plan.index = m_index;
    if (encrypted())
        plan.password = m_password;
    if (m_oldNames)
        plan.encoding = m_index->encoding;
    return plan;
}

static QVariantMap describe(const Job::Question &q)
{
    return {{u"again"_s, q.again}, {u"name"_s, q.name}, {u"size"_s, q.size}, {u"time"_s, q.time}, {u"oldSize"_s, q.oldSize}, {u"oldTime"_s, q.oldTime}, {u"inside"_s, q.link}};
}

void Model::start(Job::Plan plan, const QString &task, const QString &about, const QString &title, const QString &to)
{
    if (m_job)
        return;
    m_job = std::make_unique<Job>(std::move(plan));
    m_task = task;
    m_about = about;
    m_done = m_left = -1;
    m_clock.start();
    if (!title.isEmpty()) {
        m_tracker = std::make_unique<Tracker>(task == "extract"_L1 ? u"extract"_s : u"compress"_s, title, task == "create"_L1 ? m_job->plan.files.value(0) : m_job->plan.archive, to, nullptr);
        connect(m_tracker.get(), &Tracker::cancelled, this, &Model::cancel);
    }
    connect(m_job.get(), &Job::progress, this, [this](qint64 done, qint64 total) {
        m_done = total > 0 ? qreal(done) / qreal(total) : -1;
        const qint64 spent = m_clock.elapsed();
        m_left = m_done > 0.02 && spent > 1500 ? qreal(spent) / 1000 * (1 - m_done) / m_done : -1;
        if (m_tracker)
            m_tracker->progress(done, total);
        Q_EMIT progressed();
    });
    connect(m_job.get(), &Job::asked, this, [this](const Job::Question &q) {
        static const char *const all[] = {"password", "clash", "huge", "keep", "unread"};
        Q_EMIT asked(QString::fromLatin1(all[q.kind]), describe(q));
    });
    connect(m_job.get(), &QThread::finished, this, &Model::end);
    m_job->start();
    Q_EMIT busyChanged();
    Q_EMIT progressed();
}

static bool isProgram(const QString &path) // opening it could run something
{
    const QFileInfo file(path);
    if (file.isExecutable())
        return true;
    const QMimeDatabase base;
    for (const auto mode : {QMimeDatabase::MatchExtension, QMimeDatabase::MatchContent}) {
        const QMimeType type = base.mimeTypeForFile(file, mode);
        for (const char *kind : {"application/x-desktop", "application/x-executable", "application/x-sharedlib", "application/x-shellscript", "application/x-ms-dos-executable", "application/x-msdownload", "application/vnd.microsoft.portable-executable", "application/x-msi", "application/x-bat", "application/x-ms-shortcut", "application/x-mswinurl", "application/x-java-archive", "application/java-archive", "application/x-java-jnlp-file", "application/vnd.appimage", "application/x-iso9660-appimage", "application/vnd.flatpak", "application/vnd.flatpak.ref", "application/vnd.flatpak.repo", "application/x-rpm", "application/vnd.debian.binary-package", "application/x-perl", "text/x-python", "application/x-ruby", "application/x-php"})
            if (type.inherits(QLatin1String(kind)))
                return true;
    }
    return false;
}

void Model::end()
{
    if (!m_job || sender() != m_job.get())
        return;
    const std::unique_ptr<Job> job = std::move(m_job);
    const Job::Result &r = job->result;
    const QString task = m_task, why = nameOf(r.error);
    if (r.error == Fine && !r.password.isEmpty() && job->plan.archive == m_path)
        m_password = r.password;
    QStringList some;
    for (const Placer::Left &one : r.report.some)
        some.append(QString::number(one.why) + u':' + one.path);
    const QVariantMap about{{u"path"_s, r.path}, {u"name"_s, r.name}, {u"archive"_s, QFileInfo(job->plan.archive).fileName()}, {u"files"_s, task == "test"_L1 || task == "create"_L1 ? r.entries : r.report.files}, {u"skipped"_s, r.report.skipped}, {u"renamed"_s, r.report.renamed},
        {u"left"_s, r.report.left}, {u"some"_s, some}, {u"bad"_s, r.left}, {u"bytes"_s, r.bytes}, {u"need"_s, r.need}, {u"have"_s, r.have}, {u"damaged"_s, r.error == Damaged || r.error == Method}};
    if (m_tracker) {
        const bool some = r.error != Cancelled && r.error != Fine;
        m_tracker->finish(r.error == Cancelled ? 1 : some ? 100 : 0, some ? tr("It didn't work.") : QString(), r.path.isEmpty() ? QString() : task == "extract"_L1 ? (QFileInfo(r.path).isDir() ? r.path : QFileInfo(r.path).path()) : QFileInfo(r.path).path());
        m_tracker.reset();
    }
    m_task.clear();
    Q_EMIT busyChanged();
    if (task == "open"_L1 && r.error == Fine && r.report.files == 1) {
        if (isProgram(r.path))
            Q_EMIT program(QFileInfo(r.path).fileName());
        else
            QDesktopServices::openUrl(QUrl::fromLocalFile(r.path));
        return;
    }
    if ((task == "add"_L1 || task == "remove"_L1) && r.error == Fine)
        reload();
    if (r.error == Changed)
        reload();
    if (m_line) {
        m_lineGood &= r.error == Fine && !r.report.left;
        if (r.error == Cancelled)
            m_queue.clear();
    }
    Q_EMIT finished(task, why, about);
    if (m_line)
        nextInLine();
}

void Model::cancel()
{
    if (m_job)
        m_job->cancel();
}

void Model::answer(bool yes, int choice, bool all, const QString &password)
{
    if (m_job)
        m_job->answer({.yes = yes, .choice = choice, .all = all, .password = password.toUtf8()});
}

void Model::extract(const QUrl &folder, bool own, bool linksOut, bool onlyPicked)
{
    if (!m_index)
        return;
    Job::Plan plan = planFor(Job::Extract);
    if (onlyPicked)
        plan.nodes = pickedNodes();
    plan.folder = folder.toLocalFile();
    plan.own = own ? Job::Plan::Always : Job::Plan::Never;
    plan.linksOut = linksOut;
    if (plan.folder.isEmpty())
        return;
    start(plan, u"extract"_s, title(), tr("Extracting"), plan.folder);
}

void Model::extractPicked(const QString &folder)
{
    if (!m_index || m_dragged.isEmpty() || busy() || !QFileInfo(folder).isDir())
        return;
    m_picked = std::exchange(m_dragged, {});
    extract(QUrl::fromLocalFile(folder), false, false, true);
}

void Model::extractHere(const QStringList &archives, const QString &folder)
{
    m_queue = archives;
    m_queueFolder = folder;
    m_line = m_lineGood = true;
    nextInLine();
}

void Model::nextInLine()
{
    if (m_queue.isEmpty()) {
        m_line = false;
        Q_EMIT allDone(m_lineGood);
        return;
    }
    Job::Plan plan;
    plan.kind = Job::Extract;
    plan.archive = QFileInfo(m_queue.takeFirst()).absoluteFilePath();
    plan.folder = m_queueFolder.isEmpty() ? QFileInfo(plan.archive).path() : m_queueFolder;
    start(plan, u"extract"_s, QFileInfo(plan.archive).fileName(), tr("Extracting"), plan.folder);
}

void Model::openFile(int row)
{
    if (row < 0 || row >= int(m_rows.size()) || busy() || m_index->nodes[m_rows[row]].folder)
        return;
    const QString cache = QStandardPaths::writableLocation(QStandardPaths::CacheLocation);
    if (m_session.isEmpty()) {
        QDir().mkpath(cache);
        // the copies of a program that was killed
        for (const QString &old : QDir(cache).entryList({u"open-*"_s}, QDir::Dirs | QDir::NoDotAndDotDot))
            if (QLockFile lock(cache + u'/' + old + u"/lock"_s); lock.tryLock(0)) {
                lock.unlock();
                QDir(cache + u'/' + old).removeRecursively();
            }
        QTemporaryDir dir(cache + u"/open-XXXXXX"_s);
        dir.setAutoRemove(false);
        if (!dir.isValid())
            return;
        m_session = dir.path();
        auto lock = std::make_shared<QLockFile>(m_session + u"/lock"_s);
        lock->setStaleLockTime(0);
        lock->tryLock(0);
        m_sessionLock = lock;
    }
    Job::Plan plan = planFor(Job::Extract);
    plan.folder = m_session + u'/' + QString::number(++m_copies);
    if (mkdir(QFile::encodeName(plan.folder).constData(), 0700))
        return;
    plan.nodes = {m_rows[row]};
    plan.own = Job::Plan::Never;
    plan.readOnly = true;
    start(plan, u"open"_s, m_index->shown(m_rows[row]));
}

void Model::create(const QStringList &files, const QString &path, const QString &format, const QString &password, bool replace)
{
    static const QHash<QString, Format> formats{{u"zip"_s, Zip}, {u"7z"_s, SevenZip}, {u"tar"_s, Tar}, {u"tar.gz"_s, TarGz}, {u"tar.bz2"_s, TarBz2}, {u"tar.xz"_s, TarXz}, {u"tar.zst"_s, TarZst}, {u"tar.lz4"_s, TarLz4}};
    Job::Plan plan;
    plan.kind = Job::Create;
    plan.archive = path;
    plan.format = formats.value(format, None);
    plan.files = files;
    plan.password = password.toUtf8();
    plan.replace = replace;
    start(plan, u"create"_s, QFileInfo(path).fileName(), tr("Compressing"), path);
}

void Model::add(const QList<QUrl> &files)
{
    if (!editable())
        return;
    Job::Plan plan = planFor(Job::Edit);
    plan.files = paths(files);
    QByteArray into;
    for (int node = m_node; node > 0; node = m_index->nodes[node].parent)
        into = into.isEmpty() ? m_index->bytes(node) : m_index->bytes(node) + '/' + into;
    plan.into = QFile::decodeName(into);
    if (!plan.files.isEmpty())
        start(plan, u"add"_s, title(), tr("Compressing"), m_path);
}

void Model::remove()
{
    if (!editable() || m_picked.isEmpty())
        return;
    Job::Plan plan = planFor(Job::Edit);
    plan.drop = pickedNodes();
    start(plan, u"remove"_s, title(), tr("Compressing"), m_path);
}

void Model::test()
{
    if (m_index)
        start(planFor(Job::Test), u"test"_s, title());
}

void Model::dragOut(QQuickItem *from)
{
    if (!m_index || m_picked.isEmpty() || busy())
        return;
    static bool ready = false;
    if (!ready)
        ready = QDBusConnection::sessionBus().registerObject(DragPath, new DragOut(this), QDBusConnection::ExportScriptableSlots);
    m_dragged = m_picked;
    auto *data = new QMimeData;
    data->setData(u"application/x-kde-ark-dndextract-service"_s, QDBusConnection::sessionBus().baseService().toUtf8());
    data->setData(u"application/x-kde-ark-dndextract-path"_s, DragPath.toUtf8());
    auto *drag = new QDrag(from->window());
    drag->setMimeData(data);
    drag->setPixmap(QIcon::fromTheme(QStringLiteral(APP_ID), QIcon(u":/icon.svg"_s)).pixmap(48));
    drag->exec(Qt::CopyAction);
    // the call comes a moment after the drop, and nobody can ask later
    QTimer::singleShot(8000, this, [this] { m_dragged.clear(); });
}

// The rest

void Model::remember(const QString &path)
{
    if (!remembers())
        return;
    readRecent();
    m_recent.removeAll(path);
    m_recent.prepend(path);
    m_recent = m_recent.first(qMin<qsizetype>(12, m_recent.size()));
    m_times.insert(path, QDateTime::currentSecsSinceEpoch());
    keepRecent();
}

// Before each change: another window may have added to them, or forgotten them.
void Model::readRecent()
{
    const QSettings settings;
    m_recent = settings.value("recent"_L1).toStringList();
    const QStringList times = settings.value("recentTimes"_L1).toStringList();
    for (int i = 0; i < m_recent.size(); ++i)
        m_times.insert(m_recent[i], times.value(i).toLongLong());
}

void Model::keepRecent()
{
    QStringList times;
    for (const QString &path : std::as_const(m_recent))
        times << QString::number(m_times.value(path));
    QSettings settings;
    settings.setValue("recent"_L1, m_recent);
    settings.setValue("recentTimes"_L1, times);
    Q_EMIT recentChanged();
}

void Model::forgetRecent()
{
    m_recent.clear();
    m_times.clear();
    QSettings settings;
    settings.remove("recent"_L1);
    settings.remove("recentTimes"_L1);
    Q_EMIT recentChanged();
}

bool Model::remembers() const
{
    return QSettings().value("remember"_L1, true).toBool();
}

void Model::setRemembers(bool on)
{
    QSettings().setValue("remember"_L1, on);
    on ? Q_EMIT recentChanged() : forgetRecent();
}

void Model::showFolder(const QString &path) const
{
    auto call = QDBusMessage::createMethodCall(u"org.freedesktop.FileManager1"_s, u"/org/freedesktop/FileManager1"_s, u"org.freedesktop.FileManager1"_s, u"ShowItems"_s);
    call << QStringList{QUrl::fromLocalFile(path).toString(QUrl::FullyEncoded)} << QString();
    QDBusConnection::sessionBus().call(call, QDBus::NoBlock);
}

void Model::openFolder(const QString &path) const
{
    QFileInfo(path).isDir() ? void(QDesktopServices::openUrl(QUrl::fromLocalFile(path))) : showFolder(path);
}

QString Model::folder() const
{
    return m_path.isEmpty() ? QStandardPaths::writableLocation(QStandardPaths::HomeLocation) : QFileInfo(m_path).path();
}

QString Model::suggest(const QStringList &files) const
{
    if (files.isEmpty())
        return {};
    const QFileInfo first(files[0]);
    if (files.size() > 1)
        return QFileInfo(first.path()).fileName();
    return first.isDir() ? first.fileName() : QFile::decodeName(Names::stem(QFile::encodeName(first.fileName())));
}

bool Model::exists(const QString &path) const
{
    struct stat about;
    return !lstat(QFile::encodeName(path).constData(), &about);
}

bool Model::canWrite(const QString &folder) const
{
    return !access(QFile::encodeName(folder).constData(), W_OK | X_OK) && QFileInfo(folder).isDir();
}

QStringList Model::paths(const QList<QUrl> &urls) const
{
    QStringList all;
    for (const QUrl &url : urls)
        if (const QString path = QDir::cleanPath(url.toLocalFile()); !url.toLocalFile().isEmpty() && !all.contains(path))
            all.append(path);
    return all;
}

QString Model::size(qint64 bytes) const
{
    return bytes < 0 ? QString() : QLocale().formattedDataSize(bytes, bytes < 1000 ? 0 : 1, QLocale::DataSizeSIFormat);
}

QString Model::date(qint64 seconds) const
{
    return seconds ? QLocale().toString(QDateTime::fromSecsSinceEpoch(seconds), QLocale::ShortFormat) : QString();
}

#include "model.moc"
