// SPDX-License-Identifier: GPL-3.0-or-later
#include "model.h"
#include "engine.h"
#include "names.h"
#include "tracker.h"

#include <QApplication>
#include <QCryptographicHash>
#include <QDBusConnection>
#include <QDBusContext>
#include <QDBusMessage>
#include <QDirIterator>
#include <QJsonDocument>
#include <QJsonObject>
#include <QProcess>
#include <QRandomGenerator>
#include <QSettings>
#include <QSignalSpy>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QTest>
#include <archive.h>
#include <archive_entry.h>
#include <dirent.h>
#include <filesystem>
#include <fcntl.h>
#include <signal.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <thread>
#include <unistd.h>
#include <zlib.h>

using namespace Qt::StringLiterals;
using namespace Wire;
using Plan = Job::Plan;
using Question = Job::Question;
using Answer = Job::Answer;
using LeftOut = Placer::Left;

// Everything that is made here comes from this process, in folders of its own

struct Item {
    QByteArray name;
    QByteArray data;
    Type type = File;
    int mode = 0644;
    QByteArray target = {}; // of a link
    bool hard = false;
    int special = 0; // AE_IF...
    qint64 time = 1'700'000'000;
};

static void makeArchive(const QString &path, Format format, const QList<Item> &items, int filterLevel = -1)
{
    archive *a = archive_write_new();
    if (format == Zip)
        archive_write_set_format_zip(a);
    else if (format == SevenZip)
        archive_write_set_format_7zip(a);
    else
        archive_write_set_format_pax(a);
    if (format == TarGz)
        archive_write_add_filter_gzip(a);
    if (format == TarXz)
        archive_write_add_filter_xz(a);
    if (format == TarZst)
        archive_write_add_filter_zstd(a);
    if (format == TarBz2)
        archive_write_add_filter_bzip2(a);
    if (filterLevel >= 0)
        archive_write_set_options(a, "compression-level=1");
    QCOMPARE(archive_write_open_filename(a, QFile::encodeName(path).constData()), ARCHIVE_OK);
    for (const Item &item : items) {
        archive_entry *e = archive_entry_new();
        archive_entry_copy_pathname(e, item.name.constData());
        archive_entry_set_perm(e, mode_t(item.mode));
        archive_entry_set_mtime(e, item.time, 0);
        archive_entry_set_filetype(e, item.special ? unsigned(item.special) : item.type == Dir ? AE_IFDIR : item.type == Link ? AE_IFLNK : AE_IFREG);
        if (item.type == Link)
            archive_entry_copy_symlink(e, item.target.constData());
        if (item.hard)
            archive_entry_copy_hardlink(e, item.target.constData());
        if (item.special)
            archive_entry_set_rdev(e, 0x103);
        archive_entry_set_size(e, item.data.size());
        if (archive_write_header(a, e) < ARCHIVE_WARN)
            qFatal("%s: %s", item.name.constData(), archive_error_string(a));
        if (!item.data.isEmpty())
            archive_write_data(a, item.data.constData(), size_t(item.data.size()));
        archive_entry_free(e);
    }
    archive_write_close(a);
    archive_write_free(a);
}

// A zip by hand, for what no program would write
struct RawFile {
    QByteArray name, data;
    int flags = 0;
    qint64 says = -1; // its size
    quint32 mode = 0;
    qint64 crc = -1;
};
static QByteArray rawZip(const QList<RawFile> &files)
{
    QByteArray body, end;
    const auto put = [](QByteArray &to, quint64 value, int size) {
        for (int i = 0; i < size; ++i)
            to.append(char(value >> (8 * i)));
    };
    for (const RawFile &f : files) {
        const quint32 crc = f.crc >= 0 ? quint32(f.crc) : quint32(crc32(0, reinterpret_cast<const Bytef *>(f.data.constData()), uInt(f.data.size())));
        const quint32 size = quint32(f.says >= 0 ? f.says : f.data.size()), at = quint32(body.size());
        put(body, 0x04034b50, 4), put(body, 20, 2), put(body, quint64(f.flags), 2), put(body, 0, 2), put(body, 0x5a21, 4), put(body, crc, 4), put(body, quint64(f.data.size()), 4), put(body, size, 4), put(body, quint64(f.name.size()), 2), put(body, 0, 2);
        body += f.name + f.data;
        put(end, 0x02014b50, 4), put(end, f.mode ? 0x0314 : 20, 2), put(end, 20, 2), put(end, quint64(f.flags), 2), put(end, 0, 2), put(end, 0x5a21, 4), put(end, crc, 4), put(end, quint64(f.data.size()), 4), put(end, size, 4), put(end, quint64(f.name.size()), 2);
        put(end, 0, 8), put(end, quint64(f.mode) << 16, 4), put(end, at, 4);
        end += f.name;
    }
    const quint32 at = quint32(body.size()), size = quint32(end.size());
    body += end;
    put(body, 0x06054b50, 4), put(body, 0, 4), put(body, quint64(files.size()), 2), put(body, quint64(files.size()), 2), put(body, size, 4), put(body, at, 4), put(body, 0, 2);
    return body;
}

// RAR 5, with files that aren't compressed: only WinRAR makes these, but its format is described
static QByteArray rawRar(const QList<RawFile> &files)
{
    const auto number = [](quint64 v) {
        QByteArray out;
        do {
            out.append(char((v & 127) | (v > 127 ? 128 : 0)));
            v >>= 7;
        } while (v);
        return out;
    };
    const auto fixed = [](quint32 v) { return QByteArray(reinterpret_cast<const char *>(&v), 4); };
    const auto block = [&](const QByteArray &head) {
        const QByteArray all = number(quint64(head.size())) + head;
        return fixed(quint32(crc32(0, reinterpret_cast<const Bytef *>(all.constData()), uInt(all.size())))) + all;
    };
    QByteArray out("Rar!\x1a\x07\x01\x00", 8);
    out += block(number(1) + number(0) + number(0));
    for (const RawFile &f : files) {
        const quint32 crc = quint32(crc32(0, reinterpret_cast<const Bytef *>(f.data.constData()), uInt(f.data.size())));
        out += block(number(2) + number(2) + number(quint64(f.data.size())) + number(6) + number(quint64(f.data.size())) + number(0100644) + fixed(1'700'000'000) + fixed(crc) + number(0) + number(1) + number(quint64(f.name.size())) + f.name) + f.data;
    }
    return out + block(number(5) + number(0) + number(0));
}

static void save(const QString &path, const QByteArray &data, int mode = 0644)
{
    QDir().mkpath(QFileInfo(path).path());
    QFile file(path);
    QVERIFY2(file.open(QFile::WriteOnly), qPrintable(path));
    file.write(data);
    file.close();
    ::chmod(QFile::encodeName(path).constData(), mode_t(mode));
}
static QByteArray load(const QString &path)
{
    QFile file(path);
    return file.open(QFile::ReadOnly) ? file.readAll() : QByteArray("(missing)");
}

struct Exact {
    bool modes = true;
    qint64 step = 1; // ns
    bool links = true, folderTimes = true, onlyNames = false;
    QByteArray skip{}; // at the top
};
// All that is in a folder, a line for each
static QStringList picture(const QByteArray &folder, const Exact &exact = {}, const QByteArray &at = {})
{
    QStringList all;
    DIR *dir = opendir(folder.constData());
    if (!dir)
        return {u"(no folder)"_s};
    while (const dirent *one = readdir(dir)) {
        const QByteArray name = one->d_name;
        if (name == "." || name == ".." || (at.isEmpty() && name == exact.skip))
            continue;
        const QByteArray path = folder + '/' + name;
        struct stat about;
        lstat(path.constData(), &about);
        QString line = QString::fromLatin1((at + name).toPercentEncoding("/ .-_()"));
        const qint64 time = (about.st_mtim.tv_sec * 1'000'000'000 + about.st_mtim.tv_nsec) / exact.step * exact.step;
        if (exact.onlyNames) {
            if (S_ISDIR(about.st_mode))
                all += picture(path, exact, at + name + '/');
        } else if (S_ISLNK(about.st_mode)) {
            char target[5000];
            const ssize_t n = readlink(path.constData(), target, sizeof target);
            line += u" -> "_s + QString::fromLatin1(QByteArray(target, n).toPercentEncoding("/."));
        } else if (S_ISDIR(about.st_mode)) {
            line += u'/' + (exact.modes ? QString::number(about.st_mode & 07777, 8) : QString()) + (exact.folderTimes ? u' ' + QString::number(time) : QString());
            all += picture(path, exact, at + name + '/');
        } else {
            line += u" %1 "_s.arg(about.st_size) + (exact.modes ? QString::number(about.st_mode & 07777, 8) : QString()) + u' ' + QString::number(time) + (exact.links ? u" x%1"_s.arg(about.st_nlink) : QString());
            QFile file(QFile::decodeName(path));
            if (S_ISREG(about.st_mode)) {
                const int fd = open(path.constData(), O_RDONLY);
                if (file.open(fd, QFile::ReadOnly, QFile::AutoCloseHandle)) {
                    QCryptographicHash hash(QCryptographicHash::Sha256);
                    hash.addData(&file);
                    line += u' ' + QString::fromLatin1(hash.result().toHex().first(16));
                }
            } else {
                line += u" special"_s;
            }
        }
        all += line;
    }
    closedir(dir);
    all.sort();
    return all;
}
static QStringList picture(const QString &folder, const Exact &exact = {}) { return picture(QFile::encodeName(folder), exact); }
static QStringList names(const QString &folder) { return picture(folder, {.onlyNames = true}); }

static void clear(const QString &folder) { std::filesystem::remove_all(QFile::encodeName(folder).toStdString()); } // names that aren't text too

using Reply = std::function<Answer(const Question &)>;
static Job::Result run(const Plan &plan, const Reply &reply = {}, const std::function<void(Job &)> &with = {})
{
    Job job(plan);
    QObject::connect(&job, &Job::asked, &job, [&](const Question &q) { job.answer(reply ? reply(q) : Answer{}); });
    QEventLoop loop;
    QObject::connect(&job, &QThread::finished, &loop, &QEventLoop::quit);
    job.start();
    if (with)
        with(job);
    loop.exec();
    return job.result;
}
static Job::Result list(const QString &archive, const QByteArray &encoding = {}) { return run({.kind = Job::List, .archive = archive, .encoding = encoding}); }
static Plan extraction(const QString &archive, const QString &folder, Plan::Own own = Plan::Never)
{
    Plan plan{.kind = Job::Extract, .archive = archive};
    plan.folder = folder;
    plan.own = own;
    return plan;
}
static Plan making(const QString &archive, Format format, const QStringList &files, const QByteArray &password = {})
{
    Plan plan{.kind = Job::Create, .archive = archive, .password = password};
    plan.format = format;
    plan.files = files;
    return plan;
}
static QStringList why(const Job::Result &r)
{
    static const char *const all[] = {"outside", "long", "special", "link", "damaged", "failed"};
    QStringList out;
    for (const LeftOut &one : r.report.some)
        out += QString::fromLatin1(all[one.why]) + u' ' + one.path;
    out.sort();
    return out;
}
static int shell(const QString &command, QByteArray *out = nullptr)
{
    QProcess p;
    p.setProcessChannelMode(QProcess::MergedChannels);
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.insert(u"LC_ALL"_s, u"C.UTF-8"_s); // bsdtar and others need one with UTF-8
    p.setProcessEnvironment(environment);
    p.start(u"sh"_s, {u"-c"_s, command});
    p.waitForFinished(60000);
    if (out)
        *out = p.readAll();
    return p.exitStatus() == QProcess::NormalExit ? p.exitCode() : -1;
}
static bool have(const char *program) { return !QStandardPaths::findExecutable(QString::fromLatin1(program)).isEmpty(); }

// One task in another process, for what can't be done in this one: "--job extract archive folder"
static int oneJob(const QStringList &a)
{
    Plan plan;
    if (a[0] == "extract"_L1)
        plan = extraction(a[1], a[2]);
    else if (a[0] == "create"_L1)
        plan = making(a[1], a[1].endsWith(".zip"_L1) ? Zip : a[1].endsWith(".7z"_L1) ? SevenZip : a[1].endsWith(".gz"_L1) ? TarGz : a[1].endsWith(".xz"_L1) ? TarXz : TarZst, a.sliced(2));
    else if (a[0] == "add"_L1) {
        plan = {.kind = Job::Edit, .archive = a[1], .index = list(a[1]).index};
        plan.files = a.sliced(2);
    }
    plan.always = Placer::Replace;
    const Job::Result r = run(plan);
    printf("%s\n", QJsonDocument(QJsonObject{{u"error"_s, int(r.error)}, {u"files"_s, r.report.files}, {u"renamed"_s, r.report.renamed}, {u"left"_s, r.report.left}, {u"path"_s, r.path}, {u"name"_s, r.name}, {u"need"_s, r.need}, {u"have"_s, r.have}}).toJson(QJsonDocument::Compact).constData());
    return r.error;
}

// The server of Plasma, as much as it is needed
class Server : public QObject, protected QDBusContext
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.JobViewServerV2")

public:
    QVariantMap hints;
    int views = 0;
public Q_SLOTS:
    Q_SCRIPTABLE QDBusObjectPath requestView(const QString &, int, const QVariantMap &given)
    {
        hints = given;
        ++views;
        return QDBusObjectPath(u"/view"_s);
    }
};
class View : public QObject
{
    Q_OBJECT
    Q_CLASSINFO("D-Bus Interface", "org.kde.JobViewV3")

public:
    QVariantMap all;
    int code = -1;
public Q_SLOTS:
    Q_SCRIPTABLE void update(const QVariantMap &what) { all.insert(what); }
    Q_SCRIPTABLE void terminate(uint code, const QString &, const QVariantMap &) { this->code = int(code); }
Q_SIGNALS:
    Q_SCRIPTABLE void cancelRequested();
};

class TestArchive : public QObject
{
    Q_OBJECT

    QTemporaryDir m_dir;
    QString at(const QString &name) const { return m_dir.filePath(name); }
    QString fresh(const QString &name)
    {
        clear(at(name));
        QDir().mkpath(at(name));
        return at(name);
    }
    // files of many kinds, the same ones each time
    QString sample()
    {
        const QString top = at(u"sample/tree"_s);
        if (QFileInfo::exists(top))
            return top;
        QRandomGenerator random(7);
        const auto noise = [&](int size) {
            QByteArray data(size, Qt::Uninitialized);
            for (char &c : data)
                c = char(random.bounded(256));
            return data;
        };
        save(top + u"/empty"_s, {});
        save(top + u"/one byte"_s, "x");
        save(top + u"/noise.bin"_s, noise(3'000'001));
        save(top + u"/zeros.bin"_s, QByteArray(5'000'000, 0));
        save(top + u"/ação é ñandú.txt"_s, "áéí\n");
        save(top + u"/写真/日本語 🎉.txt"_s, "ok");
        save(top + u"/bin/run.sh"_s, "#!/bin/sh\n", 0755);
        save(top + u"/bin/private"_s, "secret", 0600);
        save(top + u"/bin/read only"_s, "r", 0444);
        save(top + "/new\nline"_L1, "n");
        save(top + u"/ spaces at the ends "_s, "s");
        save(top + u"/-rf"_s, "dash");
        save(top + u"/a/b/c/d/e/f/deep.txt"_s, noise(70'000));
        save(top + u'/' + QString(250, u'n'), "long name");
        QDir().mkpath(top + u"/empty folder"_s);
        ::symlink("bin/run.sh", QFile::encodeName(top + u"/link"_s).constData());
        ::symlink("../../bin", QFile::encodeName(top + u"/a/b/up"_s).constData());
        ::symlink("not there", QFile::encodeName(top + u"/broken link"_s).constData());
        qint64 time = 1'600'000'000;
        QDirIterator it(top, QDir::AllEntries | QDir::NoDotAndDotDot | QDir::Hidden | QDir::System, QDirIterator::Subdirectories);
        QStringList all;
        while (it.hasNext())
            all.prepend(it.next());
        all.append(top);
        for (const QString &one : std::as_const(all)) {
            const timespec times[2] = {{time, 0}, {time, 123'456'789}};
            time += 86'399;
            utimensat(AT_FDCWD, QFile::encodeName(one).constData(), times, AT_SYMLINK_NOFOLLOW);
        }
        return top;
    }
    // A folder with things around it that must stay as they are
    struct Arena {
        QString outer, target;
        QStringList before;
    };
    Arena arena(const QString &name)
    {
        Arena a{fresh(name), at(name + u"/chosen"_s), {}};
        QDir().mkpath(a.target);
        QDir().mkpath(a.outer + u"/outside"_s);
        save(a.outer + u"/outside/victim"_s, "untouched");
        save(a.outer + u"/victim"_s, "untouched");
        a.before = around(a);
        return a;
    }
    static QStringList around(const Arena &a) { return picture(a.outer, {.folderTimes = false, .skip = "chosen"}); }

private Q_SLOTS:
    void initTestCase()
    {
        QVERIFY(m_dir.isValid());
        umask(022);
        Stage::ledger = at(u"ledger/unfinished"_s);
        qputenv("XDG_CACHE_HOME", QFile::encodeName(at(u"cache"_s)));
    }

    void confined()
    {
        save(at(u"secret.txt"_s), "secret");
        const QString stage = fresh(u"confined"_s);
        QByteArray out;
        const int code = shell(u"'%1' --probe '%2' '%3'"_s.arg(QCoreApplication::applicationFilePath(), at(u"secret.txt"_s), stage), &out);
        if (code == 77)
            QSKIP("this kernel has no landlock");
        QCOMPARE(out.trimmed(), "read:no write:no chmod:no net:no run:no inside:yes link:no folder:no");
        QCOMPARE(load(at(u"secret.txt"_s)), "secret");
        QCOMPARE(names(stage), QStringList{u"inside"_s});
    }

    void roundTrip_data()
    {
        QTest::addColumn<int>("format");
        QTest::addColumn<QString>("end");
        QTest::addColumn<qint64>("step");
        QTest::newRow("zip") << int(Zip) << u"zip"_s << 1'000'000'000ll;
        QTest::newRow("7z") << int(SevenZip) << u"7z"_s << 100ll;
        QTest::newRow("tar") << int(Tar) << u"tar"_s << 1ll;
        QTest::newRow("tar.gz") << int(TarGz) << u"tar.gz"_s << 1ll;
        QTest::newRow("tar.bz2") << int(TarBz2) << u"tar.bz2"_s << 1ll;
        QTest::newRow("tar.xz") << int(TarXz) << u"tar.xz"_s << 1ll;
        QTest::newRow("tar.zst") << int(TarZst) << u"tar.zst"_s << 1ll;
        QTest::newRow("tar.lz4") << int(TarLz4) << u"tar.lz4"_s << 1ll;
    }
    void roundTrip()
    {
        QFETCH(int, format);
        QFETCH(QString, end);
        QFETCH(qint64, step);
        const QString archive = at(u"round."_s + end), to = fresh(u"round-"_s + end), of = sample();
        QFile::remove(archive);
        const Job::Result made = run(making(archive, Format(format), {of}));
        QCOMPARE(int(made.error), int(Fine));
        QCOMPARE(made.path, archive);
        QCOMPARE(made.left, 0);
        const Job::Result listed = list(archive);
        QCOMPARE(int(listed.error), int(Fine));
        QCOMPARE(int(Job::writable(*listed.index)), format);
        Plan plan = extraction(archive, to, Plan::Auto); // one folder at the top needs none around it
        plan.index = listed.index;
        const Job::Result r = run(plan);
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(why(r), QStringList());
        QCOMPARE(r.path, to + u"/tree"_s);
        const Exact exact{.step = step};
        QCOMPARE(picture(to + u"/tree"_s, exact), picture(of, exact));
        QCOMPARE(names(to).filter(u".waldrich"_s), QStringList()); // nothing of the work is left
        // and without a list before
        QCOMPARE(int(run(extraction(archive, fresh(u"round-quick"_s))).error), int(Fine));
        QCOMPARE(picture(at(u"round-quick/tree"_s), exact), picture(of, exact));
        const Job::Result tested = run({.kind = Job::Test, .archive = archive});
        QCOMPARE(int(tested.error), int(Fine));
        QCOMPARE(tested.left, 0);
        QCOMPARE(names(m_dir.path()).filter(u".waldrich"_s), QStringList());
    }

    void macNames() // letters and accents apart: a tar keeps them; of the others libarchive makes one letter, and still no file is lost
    {
        const QString of = fresh(u"mac"_s) + u"/tree"_s, to = at(u"mac/to"_s);
        save(of + u"/cafe\u0301"_s, "apart");
        save(of + u"/caf\u00e9"_s, "one");
        save(at(u"mac/x"_s), "x");
        for (const auto &[end, format] : {std::pair("tar", Tar), std::pair("tar.zst", TarZst), std::pair("zip", Zip), std::pair("7z", SevenZip)}) {
            const QString archive = at(u"mac/a."_s + QLatin1String(end));
            QCOMPARE(int(run(making(archive, format, {of})).error), int(Fine));
            for (const bool edited : {false, true}) {
                if (edited) {
                    Plan plan{.kind = Job::Edit, .archive = archive, .index = list(archive).index};
                    plan.files = {at(u"mac/x"_s)};
                    QCOMPARE(int(run(plan).error), int(Fine));
                }
                clear(to);
                QDir().mkpath(to);
                QCOMPARE(int(run(extraction(archive, to)).error), int(Fine));
                QCOMPARE(load(to + (format >= Tar ? u"/tree/cafe\u0301"_s : u"/tree/caf\u00e9"_s)), "apart");
                QCOMPARE(load(to + (format >= Tar ? u"/tree/caf\u00e9"_s : u"/tree/caf\u00e9 (2)"_s)), "one");
            }
        }
    }

    void hardLinks()
    {
        const QString of = fresh(u"hard"_s) + u"/tree"_s;
        save(of + u"/first"_s, "the data");
        ::link(QFile::encodeName(of + u"/first"_s).constData(), QFile::encodeName(of + u"/second"_s).constData());
        QDir().mkpath(of + u"/sub"_s);
        ::link(QFile::encodeName(of + u"/first"_s).constData(), QFile::encodeName(of + u"/sub/third"_s).constData());
        const QString archive = at(u"hard/a.tar.zst"_s);
        QCOMPARE(int(run(making(archive, TarZst, {of})).error), int(Fine));
        const QString to = fresh(u"hard-to"_s);
        QCOMPARE(int(run(extraction(archive, to)).error), int(Fine));
        QCOMPARE(picture(to + u"/tree"_s), picture(of));
        QVERIFY(picture(to + u"/tree"_s).filter(u" x3 "_s).size() == 3);
        // only one of them
        Plan plan = extraction(archive, fresh(u"hard-one"_s));
        plan.index = list(archive).index;
        plan.nodes = {plan.index->find("tree/sub/third", false)};
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(names(at(u"hard-one"_s)), QStringList{u"third"_s});
        QCOMPARE(load(at(u"hard-one/third"_s)), "the data");
        // zip has no such links: each is a file
        QCOMPARE(int(run(making(at(u"hard/a.zip"_s), Zip, {of})).error), int(Fine));
        QCOMPARE(int(run(extraction(at(u"hard/a.zip"_s), fresh(u"hard-zip"_s))).error), int(Fine));
        QCOMPARE(load(at(u"hard-zip/tree/sub/third"_s)), "the data");
    }

    void otherPrograms_data()
    {
        QTest::addColumn<QString>("needs");
        QTest::addColumn<QString>("write"); // %1 the archive, %2 the folder "tree" is in
        QTest::addColumn<QString>("read"); // %1 the archive, in an empty folder
        QTest::addColumn<int>("format");
        QTest::addColumn<QString>("end");
        const QString python = u"python3 -I -c 'import shutil,sys; shutil.make_archive(sys.argv[1][:-len(sys.argv[3])-1], sys.argv[4], sys.argv[2], \"tree\")' %1 %2 "_s, unpython = u"python3 -I -c 'import shutil,sys; shutil.unpack_archive(sys.argv[1], \".\", sys.argv[2])' %1 "_s;
        QTest::newRow("zip, unzip") << u"zip"_s << u"cd %2 && zip -qry %1 tree"_s << u"unzip -q %1"_s << int(Zip) << u"zip"_s;
        QTest::newRow("bsdtar zip") << u"bsdtar"_s << u"bsdtar --format zip -cf %1 -C %2 tree"_s << u"bsdtar -xf %1"_s << int(Zip) << u"zip"_s;
        QTest::newRow("bsdtar 7z") << u"bsdtar"_s << u"bsdtar --format 7zip -cf %1 -C %2 tree"_s << u"bsdtar -xf %1"_s << int(SevenZip) << u"7z"_s;
        QTest::newRow("tar") << u"tar"_s << u"tar --format=gnu -cf %1 -C %2 tree"_s << u"tar -xf %1"_s << int(Tar) << u"tar"_s;
        QTest::newRow("tar zst") << u"tar"_s << u"tar --zstd --format=posix -cf %1 -C %2 tree"_s << u"tar --zstd -xf %1"_s << int(TarZst) << u"tar.zst"_s;
        QTest::newRow("tar xz") << u"tar"_s << u"tar -cJf %1 -C %2 tree"_s << u"tar -xJf %1"_s << int(TarXz) << u"tar.xz"_s;
        QTest::newRow("tar bz2") << u"tar"_s << u"tar -cjf %1 -C %2 tree"_s << u"tar -xjf %1"_s << int(TarBz2) << u"tar.bz2"_s;
        QTest::newRow("python zip") << u"python3"_s << python + u"zip zip"_s << unpython + u"zip"_s << int(Zip) << u"zip"_s;
        QTest::newRow("python tar.gz") << u"python3"_s << python + u"tar.gz gztar"_s << unpython + u"gztar"_s << int(TarGz) << u"tar.gz"_s;
    }
    void otherPrograms()
    {
        QFETCH(QString, needs);
        QFETCH(QString, write);
        QFETCH(QString, read);
        QFETCH(int, format);
        QFETCH(QString, end);
        if (!have(qPrintable(needs)))
            QSKIP(qPrintable(needs + u" isn't installed"_s));
        // python forgets modes and links, and unzip asks about names with control letters
        const bool python = needs == "python3"_L1, plain = python || needs == "zip"_L1;
        QString of = sample();
        if (plain) {
            of = fresh(u"other-plain"_s) + u"/tree"_s;
            QCOMPARE(shell(u"mkdir -p %1 && cp -a %2/. %1/ && cd %1 && find . -type l -delete && find . -name '*line' -delete"_s.arg(of, sample())), 0);
        }
        const Exact exact{.modes = !python, .step = format == Zip ? 2'000'000'000 : 1'000'000'000, .folderTimes = !plain};
        const QString theirs = fresh(u"other"_s) + u"/theirs."_s + end, ours = at(u"other/ours."_s + end);
        QByteArray out;
        QVERIFY2(!shell(write.arg(theirs, QFileInfo(of).path()), &out), out.constData());
        const Job::Result r = run(extraction(theirs, fresh(u"other/a"_s)));
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(why(r), QStringList());
        Exact in = exact;
        if (python && format == Zip)
            in.step = 1ll << 60; // it writes the time of the place it is in, and says so nowhere
        QCOMPARE(picture(at(u"other/a/tree"_s), in), picture(of, in));
        QCOMPARE(int(run(making(ours, Format(format), {of})).error), int(Fine));
        QVERIFY2(!shell(u"mkdir %1/b && cd %1/b && "_s.arg(at(u"other"_s)) + read.arg(ours), &out), out.constData());
        QCOMPARE(picture(at(u"other/b/tree"_s), in), picture(of, in));
    }

    void onlyRead()
    {
        save(at(u"r.rar"_s), rawRar({{"folder/ação.txt", "from a rar"}, {"b", "2"}}));
        Job::Result r = list(at(u"r.rar"_s));
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(int(Job::writable(*r.index)), int(None));
        QCOMPARE(int(run(extraction(at(u"r.rar"_s), fresh(u"r"_s))).error), int(Fine));
        QCOMPARE(load(at(u"r/folder/ação.txt"_s)), "from a rar");
        // one compressed file
        const QString of = sample();
        QCOMPARE(shell(u"gzip -c '%1/a/b/c/d/e/f/deep.txt' > '%2'"_s.arg(of, at(u"deep.txt.gz"_s))), 0);
        r = list(at(u"deep.txt.gz"_s));
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(r.index->path(1), u"deep.txt"_s);
        QCOMPARE(int(run(extraction(at(u"deep.txt.gz"_s), fresh(u"g"_s), Plan::Auto)).error), int(Fine));
        QCOMPARE(load(at(u"g/deep.txt"_s)), load(of + u"/a/b/c/d/e/f/deep.txt"_s));
        for (const auto &[format, end] : {std::pair("iso9660", "iso"), std::pair("newc", "cpio"), std::pair("xar", "xar")}) {
            if (!have("bsdtar"))
                break;
            const QString path = at(u"o."_s + QLatin1String(end)), to = fresh(u"o-"_s + QLatin1String(end));
            QByteArray out;
            QVERIFY2(!shell(u"cd %1 && bsdtar --format %2 -cf %3 bin zeros.bin"_s.arg(of, QLatin1String(format), path), &out), out.constData());
            QCOMPARE(int(run(extraction(path, to)).error), int(Fine));
            QCOMPARE(load(to + u"/bin/private"_s), "secret");
            QCOMPARE(load(to + u"/zeros.bin"_s), load(of + u"/zeros.bin"_s));
        }
        for (const QByteArray &no : {QByteArray(), QByteArray("hello, this is text\n"), QByteArray("#mtree\n./a type=file contents=/etc/passwd\n"), QByteArray(300, 'x')}) {
            save(at(u"no"_s), no);
            QCOMPARE(int(list(at(u"no"_s)).error), int(NotArchive));
        }
        QCOMPARE(int(list(at(u"nowhere.zip"_s)).error), int(Missing));
        QCOMPARE(int(list(m_dir.path()).error), int(NotArchive));
    }

    // Paths that want to be somewhere else

    void hostile_data()
    {
        QTest::addColumn<QList<Item>>("items");
        QTest::addColumn<QStringList>("left"); // what is refused
        QTest::addColumn<QStringList>("there"); // what is made
        const QByteArray victim = QFile::encodeName(at(u"arena/outside/victim"_s)), outside = QFile::encodeName(at(u"arena/outside"_s));
        QTest::newRow("dots") << QList<Item>{{"../victim", "bad"}, {"a/../../victim", "bad"}, {"a/b/../../../victim", "bad"}, {"./../victim", "bad"}, {"..", "bad"}, {"ok", "1"}} << QStringList{u"outside .."_s, u"outside ../victim"_s, u"outside ./../victim"_s, u"outside a/../../victim"_s, u"outside a/b/../../../victim"_s} << QStringList{u"ok"_s};
        QTest::newRow("absolute") << QList<Item>{{victim, "bad"}, {"//etc//x", "in"}} << QStringList() << QStringList{u"etc"_s, u"etc/x"_s, u"(victim)"_s};
        QTest::newRow("through a link") << QList<Item>{{"way", {}, Link, 0777, outside}, {"way/victim", "bad"}, {"way/new", "bad"}} << QStringList{u"link way"_s} << QStringList{u"way"_s, u"way/new"_s, u"way/victim"_s};
        QTest::newRow("through a link with dots") << QList<Item>{{"way", {}, Link, 0777, "../outside"}, {"way/victim", "bad"}} << QStringList{u"link way"_s} << QStringList{u"way"_s, u"way/victim"_s};
        QTest::newRow("through two links") << QList<Item>{{"here", {}, Link, 0777, "."}, {"up", {}, Link, 0777, "here/.."}, {"up/outside/victim", "bad"}} << QStringList{u"link up"_s} << QStringList{u"here"_s, u"up"_s, u"up/outside"_s, u"up/outside/victim"_s};
        QTest::newRow("over a link") << QList<Item>{{"f", {}, Link, 0777, victim}, {"f", "bad"}} << QStringList() << QStringList{u"f"_s};
        QTest::newRow("a link after the folder") << QList<Item>{{"way/a", "1"}, {"way", {}, Link, 0777, outside}, {"way/victim", "bad"}} << QStringList{u"link way"_s} << QStringList{u"way"_s, u"way/a"_s, u"way/victim"_s};
        QTest::newRow("a link that stays, and a folder with its name") << QList<Item>{{"real/x", "1"}, {"way", {}, Link, 0777, "real"}, {"way/x", "2"}} << QStringList() << QStringList{u"real"_s, u"real/x"_s, u"way"_s, u"way (2)"_s, u"way/x"_s};
        QTest::newRow("hard link outside") << QList<Item>{{"h", {}, File, 0644, victim, true}, {"h2", {}, File, 0644, "../outside/victim", true}} << QStringList{u"special h"_s, u"special h2"_s} << QStringList();
        QTest::newRow("hard link to a link outside") << QList<Item>{{"l", {}, Link, 0777, victim}, {"h", {}, File, 0644, "l", true}, {"h", "bad"}} << QStringList{u"link l"_s, u"special h"_s} << QStringList{u"h"_s};
        QTest::newRow("devices") << QList<Item>{{"disk", {}, Special, 0666, {}, false, AE_IFBLK}, {"char", {}, Special, 0666, {}, false, AE_IFCHR}, {"pipe", {}, Special, 0666, {}, false, AE_IFIFO}} << QStringList{u"special char"_s, u"special disk"_s, u"special pipe"_s} << QStringList();
        QTest::newRow("a file and a folder") << QList<Item>{{"same", "file"}, {"same/in", "2"}} << QStringList() << QStringList{u"same"_s, u"same (2)"_s, u"same/in"_s};
        QTest::newRow("twice") << QList<Item>{{"t", "old"}, {"t", "new"}} << QStringList() << QStringList{u"t"_s};
        QTest::newRow("letters") << QList<Item>{{"README", "1"}, {"readme", "2"}, {"caf\xc3\xa9", "3"}, {"cafe\xcc\x81", "4"}} << QStringList() << QStringList{u"README"_s, u"caf%C3%A9"_s, u"caf%C3%A9 (2)"_s, u"readme"_s};
        QTest::newRow("strange") << QList<Item>{{"a\nb", "1"}, {"\xff\xfe", "2"}, {"\x1b[31m", "3"}, {" ", "4"}, {"...", "5"}, {"a\\..\\b", "6"}, {"C:/x", "7"}, {".waldrich-archive-1", "8"}} << QStringList() << QStringList{u" "_s, u"%1B%5B31m"_s, u"%FF%FE"_s, u"..."_s, u".waldrich-archive-1"_s, u"C%3A"_s, u"C%3A/x"_s, u"a%0Ab"_s, u"a%5C..%5Cb"_s};
        QTest::newRow("long") << QList<Item>{{QByteArray(256, 'l'), "1"}, {QByteArray("d/").repeated(900) + "x", "2"}, {QByteArray(255, 'k'), "3"}} << QStringList{u"long "_s + QString(256, u'l'), u"long "_s + u"d/"_s.repeated(900) + u'x'} << QStringList{QString(255, u'k')};
        QTest::newRow("the folder itself") << QList<Item>{{"./", {}, Dir, 0777}, {"./a", "1"}, {".", {}, Dir, 0}} << QStringList() << QStringList{u"a"_s};
    }
    void hostile()
    {
        QFETCH(QList<Item>, items);
        QFETCH(QStringList, left);
        QFETCH(QStringList, there);
        const Arena a = arena(u"arena"_s);
        const QString archive = a.outer + u"/hostile.tar"_s;
        makeArchive(archive, Tar, items);
        const QStringList before = around(a);
        if (there.removeAll(u"(victim)"_s)) { // the path without its first "/"
            QString path;
            for (const QString &part : (a.outer.sliced(1) + u"/outside/victim"_s).split(u'/'))
                there += path += (path.isEmpty() ? QString() : u"/"_s) + part;
            there.sort();
        }
        for (const bool listed : {true, false}) {
            clear(a.target);
            QDir().mkpath(a.target);
            Plan plan = extraction(archive, a.target);
            if (listed)
                plan.index = list(archive).index;
            const Job::Result r = run(plan);
            QCOMPARE(int(r.error), int(Fine));
            left.sort();
            QCOMPARE(why(r).join(u'|'), left.join(u'|'));
            const QStringList now = names(a.target);
            there.sort();
            QCOMPARE(now.join(u'|'), there.join(u'|'));
            QCOMPARE(around(a), before);
            QCOMPARE(load(a.outer + u"/outside/victim"_s), "untouched");
            for (const QString &one : now)
                QVERIFY(!one.contains(u"victim"_s) || !QFileInfo(a.target + u'/' + one).isSymLink());
        }
        // the links that lead out can be asked for, and still nothing goes through them
        clear(a.target);
        QDir().mkpath(a.target);
        Plan plan = extraction(archive, a.target);
        plan.linksOut = true;
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(around(a), before);
    }

    void insideLinks()
    {
        QVERIFY(Placer::leadsOut("/etc", 3));
        QVERIFY(Placer::leadsOut("..", 0));
        QVERIFY(!Placer::leadsOut("..", 1));
        QVERIFY(!Placer::leadsOut("../../x", 2));
        QVERIFY(Placer::leadsOut("../../x", 1));
        QVERIFY(Placer::leadsOut("a/..", 5)); // "a" may be a link itself
        QVERIFY(!Placer::leadsOut("./a//b", 0));
        QVERIFY(Placer::leadsOut("", 0));
    }

    void modes()
    {
        const QString archive = at(u"modes.tar"_s), to = fresh(u"modes"_s);
        makeArchive(archive, Tar, {{"root", "x", File, 06755}, {"all", "x", File, 0777}, {"none", "x", File, 0}, {"d", {}, Dir, 03777}, {"d/sticky", "x", File, 01644}, {"shut", {}, Dir, 0}, {"shut/in", "x"}});
        QCOMPARE(int(run(extraction(archive, to)).error), int(Fine));
        const auto mode = [&](const char *name) {
            struct stat about{};
            lstat(QFile::encodeName(to + u'/' + QLatin1String(name)).constData(), &about);
            return int(about.st_mode & 07777);
        };
        QCOMPARE(mode("root"), 0755);
        QCOMPARE(mode("all"), 0755); // as umask says
        QCOMPARE(mode("none"), 0);
        QCOMPARE(mode("d"), 0755);
        QCOMPARE(mode("d/sticky"), 0644);
        QCOMPARE(mode("shut"), 0500);
        QCOMPARE(mode("shut/in"), 0644);
        ::chmod(QFile::encodeName(to + u"/shut"_s).constData(), 0700);
    }

    // Another program turns folders into links, and back, all the time
    void race()
    {
        const Arena a = arena(u"race"_s);
        const QString archive = a.outer + u"/a.tar"_s;
        QList<Item> items;
        for (int i = 0; i < 1500; ++i)
            items.append({"sub/deep/" + QByteArray::number(i), "bad"});
        makeArchive(archive, Tar, items);
        const QStringList before = around(a);
        std::atomic_bool stop = false;
        std::atomic_int turns = 0;
        std::thread other([&] {
            const QByteArray top = QFile::encodeName(a.target), sub = top + "/sub", out = QFile::encodeName(a.outer + u"/outside"_s);
            for (int i = 0; !stop; ++i) {
                const QByteArray name = i % 2 ? sub : sub + "/deep", away = top + "/away" + QByteArray::number(i % 7);
                if (!::rename(name.constData(), away.constData()))
                    ++turns;
                ::symlink(out.constData(), name.constData());
                std::this_thread::sleep_for(std::chrono::microseconds(i % 40));
                ::unlink(name.constData());
                ::rename(away.constData(), name.constData());
            }
        });
        const auto end = qScopeGuard([&] {
            stop = true;
            if (other.joinable())
                other.join();
        });
        int files = 0;
        for (int i = 0; i < 25; ++i) {
            Plan plan = extraction(archive, a.target);
            plan.always = i % 2 ? Placer::Replace : Placer::Both;
            files += run(plan).report.files;
            QCOMPARE(around(a), before);
        }
        stop = true;
        other.join();
        QCOMPARE(around(a), before);
        QVERIFY2(turns > 100, qPrintable(QString::number(turns)));
        QVERIFY(files > 1500);
    }

    // What is there already

    void clashes()
    {
        const QString archive = at(u"clash.zip"_s);
        makeArchive(archive, Zip, {{"d/one.txt", "new 1"}, {"d/two.txt", "new 2"}, {"d/three.txt", "new 3"}, {"top.txt", "new"}});
        const auto prepare = [&] {
            const QString to = fresh(u"clash"_s);
            save(to + u"/d/one.txt"_s, "old 1");
            save(to + u"/d/two.txt"_s, "old 2");
            save(to + u"/d/mine.txt"_s, "mine");
            save(to + u"/top.txt"_s, "old");
            return to;
        };
        for (const bool listed : {true, false}) {
            const auto go = [&](const Reply &reply) {
                Plan plan = extraction(archive, prepare());
                if (listed)
                    plan.index = list(archive).index;
                return run(plan, reply);
            };
            int asked = 0;
            Job::Result r = go([&](const Question &q) {
                ++asked;
                if (q.kind != Question::Clash || q.size < 3 || q.oldSize < 3)
                    qFatal("not this question");
                return Answer{.choice = q.name == "d/one.txt"_L1 ? Placer::Replace : q.name == "d/two.txt"_L1 ? Placer::Skip : Placer::Both};
            });
            QCOMPARE(int(r.error), int(Fine));
            QCOMPARE(asked, 3);
            QCOMPARE(r.report.skipped, 1);
            QCOMPARE(r.report.renamed, 1);
            QCOMPARE(load(at(u"clash/d/one.txt"_s)), "new 1");
            QCOMPARE(load(at(u"clash/d/two.txt"_s)), "old 2");
            QCOMPARE(load(at(u"clash/d/three.txt"_s)), "new 3");
            QCOMPARE(load(at(u"clash/d/mine.txt"_s)), "mine");
            QCOMPARE(load(at(u"clash/top.txt"_s)), "old");
            QCOMPARE(load(at(u"clash/top (2).txt"_s)), "new");
            // one answer for all
            asked = 0;
            r = go([&](const Question &) { ++asked; return Answer{.choice = Placer::Both, .all = true}; });
            QCOMPARE(asked, 1);
            QCOMPARE(r.report.renamed, 3);
            QCOMPARE(load(at(u"clash/d/one.txt"_s)), "old 1");
            QCOMPARE(load(at(u"clash/d/one (2).txt"_s)), "new 1");
            // no answer
            r = go({});
            QCOMPARE(int(r.error), int(Cancelled));
            QCOMPARE(load(at(u"clash/d/one.txt"_s)), "old 1");
            QCOMPARE(names(at(u"clash"_s)), (QStringList{u"d"_s, u"d/mine.txt"_s, u"d/one.txt"_s, u"d/two.txt"_s, u"top.txt"_s}));
        }
        // a folder where a file should go, and the other way round: neither is touched
        const QString to = fresh(u"clash"_s);
        save(to + u"/top.txt/inside"_s, "kept");
        save(to + u"/d"_s, "a file");
        const Job::Result r = run(extraction(archive, to), [](const Question &) { return Answer{.choice = Placer::Replace, .all = true}; });
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(load(to + u"/top.txt/inside"_s), "kept");
        QCOMPARE(load(to + u"/d"_s), "a file");
        QCOMPARE(load(to + u"/top (2).txt"_s), "new");
        QCOMPARE(load(to + u"/d (2)/one.txt"_s), "new 1");
        // a link of the person: it is replaced, not what it leads to
        const QString links = fresh(u"clash"_s);
        save(at(u"precious"_s), "precious");
        ::symlink(QFile::encodeName(at(u"precious"_s)).constData(), QFile::encodeName(links + u"/top.txt"_s).constData());
        QCOMPARE(int(run(extraction(archive, links), [](const Question &) { return Answer{.choice = Placer::Replace, .all = true}; }).error), int(Fine));
        QCOMPARE(load(at(u"precious"_s)), "precious");
        QVERIFY(!QFileInfo(links + u"/top.txt"_s).isSymLink());
    }

    // A file that appears after the question
    void lateClash()
    {
        const QString archive = at(u"late.tar"_s), to = fresh(u"late"_s);
        makeArchive(archive, Tar, {{"a", "new"}, {"b", "new"}});
        save(to + u"/a"_s, "old a");
        Plan plan = extraction(archive, to);
        plan.index = list(archive).index;
        const Job::Result r = run(plan, [&](const Question &) {
            save(to + u"/b"_s, "old b"); // the question is about "a"
            return Answer{.choice = Placer::Replace, .all = true};
        });
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(load(to + u"/a"_s), "new");
        // "b" was looked at after that answer, or before: either way nothing is lost without the person's word
        QVERIFY(load(to + u"/b"_s) == "new" || load(to + u"/b (2)"_s) == "new");
        QCOMPARE(int(run(extraction(archive, fresh(u"late"_s))).error), int(Fine));
    }

    void ownFolder()
    {
        const QString many = at(u"photos.tar.gz"_s), one = at(u"single.zip"_s), to = fresh(u"own"_s);
        makeArchive(many, TarGz, {{"a", "1"}, {"b", "2"}});
        makeArchive(one, Zip, {{"only/a", "1"}});
        QCOMPARE(run(extraction(many, to, Plan::Auto)).path, to + u"/photos"_s);
        QCOMPARE(run(extraction(many, to, Plan::Auto)).path, to + u"/photos (2)"_s); // never into the one that is there
        QCOMPARE(run(extraction(one, to, Plan::Auto)).path, to + u"/only"_s);
        QCOMPARE(run(extraction(one, to, Plan::Always)).path, to + u"/single"_s);
        QCOMPARE(names(to), (QStringList{u"only"_s, u"only/a"_s, u"photos"_s, u"photos (2)"_s, u"photos (2)/a"_s, u"photos (2)/b"_s, u"photos/a"_s, u"photos/b"_s, u"single"_s, u"single/only"_s, u"single/only/a"_s}));
    }

    void selection()
    {
        const QString archive = at(u"pick.7z"_s), to = fresh(u"pick"_s);
        makeArchive(archive, SevenZip, {{"x/y/a", "1"}, {"x/y/b", "2"}, {"x/c", "3"}, {"d", "4"}});
        Plan plan = extraction(archive, to);
        plan.index = list(archive).index;
        plan.nodes = {plan.index->find("x/y", true), plan.index->find("d", false)};
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(names(to), (QStringList{u"d"_s, u"y"_s, u"y/a"_s, u"y/b"_s}));
    }

    // Too much

    void bombs()
    {
        Job::huge = 20'000'000;
        Job::most = 10;
        const QString zeros = at(u"zeros.tar.gz"_s), to = fresh(u"bomb"_s);
        makeArchive(zeros, TarGz, {{"z", QByteArray(60'000'000, 0)}});
        int asked = 0;
        const auto no = [&](const Question &q) {
            asked += q.kind == Question::Huge && q.size >= 20'000'000;
            return Answer{};
        };
        const auto yes = [&](const Question &q) {
            asked += q.kind == Question::Huge;
            return Answer{.yes = true};
        };
        for (const bool listed : {true, false}) { // by what it says, and by what comes out
            asked = 0;
            Plan plan = extraction(zeros, to);
            if (listed)
                plan.index = list(zeros).index;
            QCOMPARE(int(run(plan, no).error), int(Cancelled));
            QCOMPARE(asked, 1);
            QCOMPARE(names(to), QStringList());
            QCOMPARE(int(run(plan, yes).error), int(Fine));
            QCOMPARE(QFileInfo(to + u"/z"_s).size(), 60'000'000);
            QFile::remove(to + u"/z"_s);
        }
        // more than the disk has, and it says so
        const QString lies = at(u"lies.zip"_s);
        QList<RawFile> files;
        for (int i = 0; i < 3000; ++i)
            files.append({"f" + QByteArray::number(i), "x", 0, 0xfffffff0ll});
        save(lies, rawZip(files));
        Plan plan = extraction(lies, to);
        plan.index = list(lies).index;
        QVERIFY(plan.index);
        const Job::Result r = run(plan, yes);
        QCOMPARE(int(r.error), int(NoSpace));
        QVERIFY(r.need > r.have);
        QCOMPARE(names(to), QStringList());
        // one inside of another: only the outer one is opened
        makeArchive(at(u"nest1.zip"_s), Zip, {{"z", QByteArray(60'000'000, 0)}});
        makeArchive(at(u"nest2.zip"_s), Zip, {{"1.zip", load(at(u"nest1.zip"_s))}, {"2.zip", load(at(u"nest1.zip"_s))}});
        QCOMPARE(int(run(extraction(at(u"nest2.zip"_s), to)).error), int(Fine));
        QCOMPARE(names(to), (QStringList{u"1.zip"_s, u"2.zip"_s}));
        Job::huge = 8ll << 30;
        Job::most = 100;
    }

    void manyEntries()
    {
        // written by hand, as a tar of 120,000 empty files is only headers
        const QString archive = at(u"many.tar.gz"_s);
        QList<Item> items;
        for (int i = 0; i < 120'000; ++i)
            items.append({"f/" + QByteArray::number(i % 300) + "/file " + QByteArray::number(i), {}});
        makeArchive(archive, TarGz, items, 1);
        int beats = 0; // of the window
        QTimer beat;
        connect(&beat, &QTimer::timeout, &beat, [&] { ++beats; });
        beat.start(5);
        QElapsedTimer clock;
        clock.start();
        const Job::Result r = list(archive);
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(r.index->nodes[0].files, 120'000);
        QVERIFY2(beats > clock.elapsed() / 5 / 4, qPrintable(u"%1 beats in %2 ms"_s.arg(beats).arg(clock.elapsed())));
        Index full;
        EntryHead head{};
        full.entries.resize(MostEntries);
        QVERIFY(!full.add(head, nullptr)); // the most
    }

    void sparse()
    {
        if (!have("tar") || !have("truncate"))
            QSKIP("no GNU tar");
        const QString of = fresh(u"sparse"_s);
        QCOMPARE(shell(u"cd %1 && truncate -s 3G big && printf end | dd of=big bs=1 seek=3221225469 conv=notrunc 2>/dev/null && tar -S -cf a.tar big"_s.arg(of)), 0);
        const QString to = fresh(u"sparse-to"_s);
        Plan plan = extraction(of + u"/a.tar"_s, to);
        plan.index = list(plan.archive).index;
        QCOMPARE(int(run(plan).error), int(Fine));
        struct stat about;
        QCOMPARE(::stat(QFile::encodeName(to + u"/big"_s).constData(), &about), 0);
        QCOMPARE(about.st_size, 3ll << 30);
        QVERIFY(about.st_blocks < 1000);
        QCOMPARE(shell(u"tail -c 3 %1/big | grep -q end"_s.arg(to)), 0);
    }

    // Stopping

    void cancel()
    {
        const QString of = fresh(u"cancel"_s) + u"/tree"_s, to = fresh(u"cancel-to"_s), archive = at(u"cancel/a.tar.xz"_s);
        QRandomGenerator random(3);
        for (int i = 0; i < 12; ++i) {
            QByteArray data(2'000'000, Qt::Uninitialized);
            for (char &c : data)
                c = char(random.bounded(60));
            save(of + u"/%1"_s.arg(i), data);
        }
        QCOMPARE(int(run(making(archive, TarXz, {of})).error), int(Fine));
        const QByteArray whole = load(archive);
        save(to + u"/tree/3"_s, "old");
        const QStringList before = picture(to, {.folderTimes = false});
        int stopped = 0;
        for (const int ms : {0, 1, 5, 10, 20, 35, 50, 80, 120}) {
            const auto later = [ms](Job &job) { QTimer::singleShot(ms, &job, [&job] { job.cancel(); }); };
            Plan plan = extraction(archive, to);
            plan.always = Placer::Replace;
            QElapsedTimer clock;
            clock.start();
            Job::Result r = run(plan, {}, later);
            if (r.error == Cancelled && !r.report.files) {
                ++stopped;
                QCOMPARE(picture(to, {.folderTimes = false}), before);
            }
            QVERIFY(clock.elapsed() < 3000);
            QDir(to + u"/tree"_s).removeRecursively();
            save(to + u"/tree/3"_s, "old");
            ::utimensat(AT_FDCWD, QFile::encodeName(to + u"/tree/3"_s).constData(), nullptr, 0);
            // making one over one that is there
            Plan make = making(archive, TarXz, {of});
            make.replace = true;
            r = run(make, {}, later);
            if (r.error != Fine) {
                QCOMPARE(int(r.error), int(Cancelled));
                QVERIFY(load(archive) == whole);
                ++stopped;
            }
            // changing it
            Plan add{.kind = Job::Edit, .archive = archive, .index = list(archive).index};
            add.files = {QCoreApplication::applicationFilePath()};
            r = run(add, {}, later);
            if (r.error != Fine) {
                QCOMPARE(int(r.error), int(Cancelled));
                QVERIFY(load(archive) == whole);
                ++stopped;
            } else {
                save(archive, whole);
            }
            QCOMPARE(names(to).filter(u".waldrich"_s), QStringList());
            QCOMPARE(names(at(u"cancel"_s)).filter(u".waldrich"_s), QStringList());
            const_cast<QStringList &>(before) = picture(to, {.folderTimes = false});
        }
        QVERIFY2(stopped > 6, qPrintable(QString::number(stopped)));
    }

    // The whole program is gone at once, at any moment
    void killed()
    {
        const QString of = fresh(u"kill"_s) + u"/tree"_s, archive = at(u"kill/a.tar.zst"_s), made = at(u"kill/made.zip"_s);
        QRandomGenerator random(5);
        QByteArray data(1'500'000, Qt::Uninitialized);
        for (int i = 0; i < 30; ++i) {
            for (char &c : data)
                c = char(random.bounded(90));
            save(of + u"/%1"_s.arg(i), data);
        }
        QCOMPARE(int(run(making(archive, TarZst, {of})).error), int(Fine));
        QCOMPARE(int(run(making(made, Zip, {of + u"/1"_s})).error), int(Fine));
        const QByteArray whole = load(archive), old = load(made);
        QHash<QString, QByteArray> sums;
        for (int i = 0; i < 30; ++i)
            sums[QString::number(i)] = QCryptographicHash::hash(load(of + u"/%1"_s.arg(i)), QCryptographicHash::Sha256);
        int partly = 0, stages = 0;
        const auto hit = [&](const QStringList &arguments, int us) {
            QProcess p;
            p.setProcessChannelMode(QProcess::ForwardedErrorChannel);
            p.start(QCoreApplication::applicationFilePath(), QStringList{u"--job"_s, Stage::ledger} + arguments);
            p.waitForStarted();
            QTest::qSleep(us / 1000);
            ::kill(pid_t(p.processId()), SIGKILL);
            p.waitForFinished();
            return p.exitStatus() == QProcess::CrashExit;
        };
        const QString to = fresh(u"kill-to"_s);
        for (int i = 0; i < 24; ++i) {
            clear(to);
            QDir().mkpath(to + u"/tree"_s);
            save(to + u"/tree/7"_s, "old");
            partly += hit({u"extract"_s, archive, to}, 15000 + i * 7000);
            for (const QString &name : QDir(to + u"/tree"_s).entryList(QDir::Files | QDir::Hidden)) {
                const QByteArray now = load(to + u"/tree/"_s + name);
                QVERIFY2((name == "7"_L1 && now == "old") || QCryptographicHash::hash(now, QCryptographicHash::Sha256) == sums[name], qPrintable(name)); // whole, or not there
            }
            stages += !QDir(to).entryList({u".waldrich-archive-*"_s}, QDir::Dirs | QDir::Hidden).isEmpty();
            const auto left = [&](const QString &folder) {
                Stage::sweep(); // as the next start does
                return QDir(folder).entryList({u".waldrich-archive-*"_s}, QDir::Dirs | QDir::Hidden);
            };
            QTRY_COMPARE(left(to), QStringList()); // the helper may still be on its way out
            hit({u"add"_s, archive, of + u"/3"_s}, 20000 + i * 12000);
            const QByteArray now = load(archive);
            if (now != whole) { // or it was done already
                QCOMPARE(int(run({.kind = Job::Test, .archive = archive}).error), int(Fine));
                save(archive, whole);
            }
            hit({u"create"_s, made, of}, 20000 + i * 12000);
            if (load(made) != old) {
                QCOMPARE(int(run({.kind = Job::Test, .archive = made}).error), int(Fine));
                save(made, old);
            }
            QTRY_COMPARE(left(at(u"kill"_s)), QStringList());
        }
        QVERIFY2(partly > 8 && stages > 4, qPrintable(u"%1 killed, %2 with a stage"_s.arg(partly).arg(stages)));
    }

    // Only our own folders that nobody uses are swept
    void sweep()
    {
        const QString top = fresh(u"sweep"_s);
        const QStringList all{u"precious"_s, u".waldrich-archive-used"_s, u".waldrich-archive-left"_s, u".waldrich-archive-unlisted"_s};
        QByteArray lines = "rubbish\n\n/\n";
        for (const QString &one : all) {
            save(top + u'/' + one + u"/file"_s, "1");
            if (!one.endsWith(u"unlisted"_s))
                lines += QFile::encodeName(top + u'/' + one) + '\n';
        }
        ::symlink("precious", QFile::encodeName(top + u"/.waldrich-archive-link"_s).constData());
        const QByteArray away = QFile::encodeName(top) + "/no disk/.waldrich-archive-1\n", used = QFile::encodeName(top) + "/.waldrich-archive-used";
        save(Stage::ledger, lines + QFile::encodeName(top) + "/.waldrich-archive-link\n" + away.toPercentEncoding("/\n"));
        const Fd owner(open(used.constData(), O_RDONLY | O_DIRECTORY));
        flock(owner, LOCK_EX);
        Stage::sweep();
        QCOMPARE(QDir(top).entryList(QDir::AllEntries | QDir::Hidden | QDir::System | QDir::NoDotAndDotDot), (QStringList{u".waldrich-archive-link"_s, u".waldrich-archive-unlisted"_s, u".waldrich-archive-used"_s, u"precious"_s}));
        QCOMPARE(load(top + u"/precious/file"_s), "1");
        QCOMPARE(load(Stage::ledger), used + '\n' + QFile::encodeName(top) + "/.waldrich-archive-link\n" + away.toPercentEncoding("/\n"));
        QFile::remove(Stage::ledger);
    }

    // Disks that are full or have other rules, made for this in a namespace of its own
    bool onDisk(const QString &options, const QString &command, QByteArray *out)
    {
        return shell(u"unshare -Urm true"_s) == 0 && shell(u"unshare -Urm sh -c 'mkdir -p %1 && mount -t tmpfs -o %2 none %1 && cd %1 && %3'"_s.arg(at(u"disk"_s), options, command), out) >= 0;
    }
    void fullDisk()
    {
        const QString of = fresh(u"full"_s) + u"/tree"_s, archive = at(u"full/a.tar.gz"_s), me = QCoreApplication::applicationFilePath() + u" --job "_s + at(u"full/ledger"_s);
        QRandomGenerator random(5);
        QByteArray data(3'000'000, Qt::Uninitialized);
        for (char &c : data)
            c = char(random.bounded(256));
        save(of + u"/a"_s, data);
        save(of + u"/b"_s, data);
        QCOMPARE(int(run(making(archive, TarGz, {of})).error), int(Fine));
        // what comes out is more than it says, so only the disk itself can tell
        const QString raw = at(u"full/raw.bin.gz"_s);
        QCOMPARE(shell(u"cat %1/a %1/b | gzip -1 > %2"_s.arg(of, raw)), 0);
        QByteArray out;
        const QString look = u"; ls -A; cat old; "_s;
        if (!onDisk(u"size=4m"_s, u"echo old > old; %1 extract %2 . "_s.arg(me, archive) + look + u"%1 extract %2 ."_s.arg(me, raw) + look + u"%1 create ./new.zip %2"_s.arg(me, of) + look, &out))
            QSKIP("no namespaces here");
        if (out.contains("mount: "))
            QSKIP("no mounts here");
        QCOMPARE(QString::fromUtf8(out).replace(QRegularExpression(u"\\{\"error\":(\\d+).*?\\}"_s), u"\\1"_s).simplified(), u"%1 old old %1 old old %1 old old"_s.arg(int(NoSpace)));
        // an archive on a full disk is changed
        QVERIFY(onDisk(u"size=9m"_s, u"cp %2 a.tar.gz; sum=$(cksum < a.tar.gz); %1 add ./a.tar.gz %3; [ \"$sum\" = \"$(cksum < a.tar.gz)\" ] && echo same; ls -A"_s.arg(me, archive, of + u"/a"_s), &out));
        QCOMPARE(QString::fromUtf8(out).replace(QRegularExpression(u"\\{\"error\":(\\d+).*?\\}"_s), u"\\1"_s).simplified(), u"%1 same a.tar.gz"_s.arg(int(NoSpace)));
    }
    void sameLetters() // a disk where "README" and "readme" are one name, as on a USB stick
    {
        const QString archive = at(u"letters.tar"_s);
        makeArchive(archive, Tar, {{"README", "1"}, {"readme", "2"}, {"Dir/a", "3"}, {"dir/A", "4"}, {"dir/b", "5"}, {"caf\xc3\xa9", "6"}, {"cafe\xcc\x81", "7"}});
        QByteArray out;
        if (!onDisk(u"size=9m,casefold"_s, u"mkdir f && chattr +F f && cd f && touch x X && [ $(ls | wc -l) = 1 ] && rm x && %1 --job %2 extract %3 . >/dev/null; find . -type f -exec cat {} + | fold -w1 | sort | tr -d \"\\n\""_s.arg(QCoreApplication::applicationFilePath(), at(u"ledger2"_s), archive), &out) || out.contains("mount: ") || out.contains("chattr"))
            QSKIP("no such disk can be made here");
        QCOMPARE(out.trimmed(), "1234567"); // all are there, none was written over
    }

    void noPermission()
    {
        if (!geteuid())
            QSKIP("root may do everything");
        const QString archive = at(u"perm.zip"_s), to = fresh(u"perm"_s);
        makeArchive(archive, Zip, {{"a", "1"}});
        ::chmod(QFile::encodeName(to).constData(), 0500);
        QCOMPARE(int(run(extraction(archive, to)).error), int(Denied));
        QCOMPARE(int(run(making(to + u"/n.zip"_s, Zip, {archive})).error), int(Denied));
        ::chmod(QFile::encodeName(to).constData(), 0700);
        ::chmod(QFile::encodeName(archive).constData(), 0);
        QCOMPARE(int(list(archive).error), int(Denied));
        ::chmod(QFile::encodeName(archive).constData(), 0444);
        Plan plan{.kind = Job::Edit, .archive = archive, .index = list(archive).index};
        plan.files = {QCoreApplication::applicationFilePath()};
        QCOMPARE(int(run(plan).error), int(Denied)); // it is only for reading
    }

    // Broken files

    void truncated_data() { roundTrip_data(); }
    void truncated()
    {
        QFETCH(int, format);
        QFETCH(QString, end);
        const QString good = at(u"good."_s + end), bad = at(u"bad."_s + end);
        if (!QFileInfo::exists(good))
            QCOMPARE(int(run(making(good, Format(format), {sample()})).error), int(Fine));
        const QByteArray whole = load(good);
        for (const double part : {0.0005, 0.3, 0.95}) {
            save(bad, whole.first(qsizetype(double(whole.size()) * part)));
            const Job::Result listed = list(bad);
            const QString to = fresh(u"cut"_s);
            save(to + u"/tree/noise.bin"_s, "old");
            const QStringList before = picture(to);
            // no: nothing is touched
            Job::Result r = run(extraction(bad, to));
            QVERIFY(r.error != Fine);
            QCOMPARE(picture(to), before);
            // yes: only what is whole
            r = run(extraction(bad, to), [](const Question &q) { return Answer{.yes = q.kind == Question::Keep, .choice = Placer::Both, .all = true}; });
            for (const QString &one : names(to)) {
                const QString path = to + u'/' + QUrl::fromPercentEncoding(one.toLatin1()), first = sample() + path.sliced(to.size() + 5);
                if (QFileInfo(path).isFile() && !QFileInfo(path).isSymLink() && !QFileInfo(first).isSymLink() && !one.contains(u"noise"_s))
                    QCOMPARE(load(path), load(first));
            }
            QCOMPARE(load(to + u"/tree/noise.bin"_s), "old");
            // and it isn't changed
            if (listed.index) {
                Plan plan{.kind = Job::Edit, .archive = bad, .index = listed.index};
                plan.files = {QCoreApplication::applicationFilePath()};
                if (Job::writable(*listed.index) != None) {
                    QVERIFY(run(plan).error != Fine);
                    QCOMPARE(load(bad), whole.first(qsizetype(double(whole.size()) * part)));
                }
            }
        }
    }

    void damaged() // changed bytes, a few hundred times
    {
        const Arena a = arena(u"fuzz"_s);
        QRandomGenerator random(11);
        const QList<Item> items{{"dir/one.txt", QByteArray("hello ").repeated(300)}, {"dir/link", {}, Link, 0777, "one.txt"}, {"two", QByteArray(5000, 'z')}, {"dir/hard", {}, File, 0644, "two", true}, {"empty", {}}};
        int broken = 0, opened = 0;
        QList<std::pair<QString, QByteArray>> all;
        for (const Format format : {Zip, SevenZip, Tar, TarGz, TarXz, TarZst}) {
            QList<Item> some = items;
            if (format == Zip || format == SevenZip)
                some.removeAt(3);
            makeArchive(at(u"fuzz.src"_s), format, some);
            all.append({QString::number(format), load(at(u"fuzz.src"_s))});
        }
        all.append({u"rar"_s, rawRar({{"dir/a", "from a rar"}, {"b", QByteArray(900, 'q')}})});
        const QStringList before = around(a);
        for (const auto &[name, whole] : std::as_const(all))
            for (int i = 0; i < 45; ++i) {
                QByteArray bytes = whole;
                for (int n = 1 + i % 5; n > 0; --n)
                    bytes[random.bounded(quint32(bytes.size()))] = char(random.bounded(256));
                save(at(u"fuzz.bin"_s), bytes);
                const Job::Result r = run(extraction(at(u"fuzz.bin"_s), a.target), [](const Question &q) { return Answer{.yes = q.kind == Question::Keep, .choice = Placer::Replace, .all = true}; });
                broken += r.error != Fine;
                opened += r.report.files > 0;
                QVERIFY2(r.error != Error::Stopped, qPrintable(name));
            }
        QCOMPARE(around(a), before);
        QVERIFY(broken > 60);
        QVERIFY(opened > 60);
        QVERIFY(Fd(open("/dev/null", O_RDONLY)) < 60); // none is left open
    }

    // The helper was taken over, and says what it wants
    void hostileHelper()
    {
        const Arena a = arena(u"helper"_s);
        const QString archive = a.outer + u"/a.zip"_s;
        makeArchive(archive, Zip, {{"a", "1"}});
        const QStringList before = around(a);
        for (int mode = 1; mode <= 12; ++mode) {
            qputenv("WALDRICH_TEST_HELPER", QByteArray::number(mode) + ' ' + QFile::encodeName(a.outer + u"/outside"_s));
            const Job::Result listed = list(archive);
            const Job::Result r = run(extraction(archive, a.target), [](const Question &) { return Answer{.yes = true, .choice = Placer::Replace, .all = true}; });
            const Job::Result tested = run({.kind = Job::Test, .archive = archive});
            Q_UNUSED(listed)
            Q_UNUSED(tested)
            QCOMPARE(around(a), before);
            for (const QString &one : picture(a.target))
                QVERIFY2(!one.contains(u"special"_s) && !one.contains(u"->"_s), qPrintable(one));
        }
        qunsetenv("WALDRICH_TEST_HELPER");
    }

    // Changing

    void edit_data()
    {
        QTest::addColumn<int>("format");
        for (const auto &[name, format] : {std::pair("zip", Zip), std::pair("7z", SevenZip), std::pair("tar", Tar), std::pair("tar.gz", TarGz), std::pair("tar.xz", TarXz), std::pair("tar.zst", TarZst), std::pair("tar.bz2", TarBz2)})
            QTest::newRow(name) << int(format);
    }
    void edit()
    {
        QFETCH(int, format);
        const QString top = fresh(u"edit"_s), archive = top + u"/a"_s, link = top + u"/link"_s;
        makeArchive(archive, Format(format), {{"keep/run", "1", File, 0755}, {"keep/link", {}, Link, 0777, "run"}, {"gone/a", "2"}, {"gone/b/c", "3"}, {"same.txt", "old"}, {"empty", {}, Dir, 0755}});
        ::chmod(QFile::encodeName(archive).constData(), 0640);
        ::symlink("a", QFile::encodeName(link).constData());
        save(top + u"/in/same.txt"_s, "new");
        save(top + u"/in/more/x"_s, "x", 0700);
        const auto content = [&] {
            run(extraction(archive, fresh(u"edit-to"_s)));
            return names(at(u"edit-to"_s));
        };
        // through a link: the file behind it changes, and the link stays
        Plan plan{.kind = Job::Edit, .archive = link, .index = list(link).index};
        plan.files = {top + u"/in/same.txt"_s, top + u"/in/more"_s};
        plan.drop = {plan.index->find("gone", true)};
        Job::Result r = run(plan, [](const Question &q) { return Answer{.choice = q.kind == Question::Clash && q.name == "same.txt"_L1 && q.link ? Placer::Replace : Placer::Cancel}; });
        QCOMPARE(int(r.error), int(Fine));
        QVERIFY(QFileInfo(link).isSymLink());
        QCOMPARE(int(list(archive).index->format), int(plan.index->format));
        QCOMPARE(int(Job::writable(*list(archive).index)), format);
        QCOMPARE(content(), (QStringList{u"empty"_s, u"keep"_s, u"keep/link"_s, u"keep/run"_s, u"more"_s, u"more/x"_s, u"same.txt"_s}));
        QCOMPARE(load(at(u"edit-to/same.txt"_s)), "new");
        struct stat about;
        ::stat(QFile::encodeName(at(u"edit-to/keep/run"_s)).constData(), &about);
        QCOMPARE(int(about.st_mode & 0777), 0755);
        QCOMPARE(about.st_mtime, 1'700'000'000);
        ::stat(QFile::encodeName(archive).constData(), &about);
        QCOMPARE(int(about.st_mode & 0777), 0640);
        // into a folder, keeping both
        plan = {.kind = Job::Edit, .archive = archive, .index = list(archive).index};
        plan.into = u"keep"_s;
        plan.files = {top + u"/in/same.txt"_s, top + u"/in/more"_s};
        QCOMPARE(int(run(plan).error), int(Fine));
        plan.index = list(archive).index;
        plan.always = Placer::Both;
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(content().filter(u"keep/"_s), (QStringList{u"keep/link"_s, u"keep/more"_s, u"keep/more (2)"_s, u"keep/more (2)/x"_s, u"keep/more/x"_s, u"keep/run"_s, u"keep/same (2).txt"_s, u"keep/same.txt"_s}));
        // skipping, and no answer
        const QByteArray whole = load(archive);
        plan.index = list(archive).index;
        plan.always = Placer::Skip;
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(load(archive), whole);
        plan.always = -1;
        QCOMPARE(int(run(plan).error), int(Cancelled));
        QCOMPARE(load(archive), whole);
        // somebody else changes the archive meanwhile
        plan.always = Placer::Replace;
        bool changed = false;
        plan.files.append(sample());
        r = run(plan, {}, [&](Job &job) {
            connect(&job, &Job::progress, &job, [&] {
                if (!std::exchange(changed, true))
                    save(archive, whole + "more");
            });
        });
        QVERIFY(changed);
        QVERIFY(r.error != Fine);
        QCOMPARE(load(archive), whole + "more");
        QCOMPARE(names(top).filter(u".waldrich"_s), QStringList());
    }

    void editLinks() // the data of a file that goes stays with the hard links to it
    {
        const QString archive = at(u"heir.tar"_s);
        makeArchive(archive, Tar, {{"first", "the data"}, {"second", {}, File, 0644, "first", true}, {"third", {}, File, 0644, "first", true}, {"v", "old"}, {"v", "new"}});
        Plan plan{.kind = Job::Edit, .archive = archive, .index = list(archive).index};
        plan.drop = {plan.index->find("first", false)};
        QCOMPARE(int(run(plan).error), int(Fine));
        const QString to = fresh(u"heir"_s);
        QCOMPARE(int(run(extraction(archive, to)).error), int(Fine));
        QCOMPARE(names(to), (QStringList{u"second"_s, u"third"_s, u"v"_s}));
        QCOMPARE(load(to + u"/second"_s), "the data");
        QCOMPARE(load(to + u"/third"_s), "the data");
        QCOMPARE(load(to + u"/v"_s), "new");
        // a file that is in there twice goes with its older version
        plan.index = list(archive).index;
        plan.drop = {plan.index->find("v", false)};
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(list(archive).index->nodes[0].files, 2);
    }

    void everythingRemoved()
    {
        for (const auto &[end, format] : {std::pair("zip", Zip), std::pair("7z", SevenZip), std::pair("tar.gz", TarGz)}) {
            const QString archive = at(u"all."_s + QLatin1String(end));
            makeArchive(archive, format, {{"a", "1"}, {"b", "2"}});
            const QByteArray whole = load(archive);
            Plan plan{.kind = Job::Edit, .archive = archive, .index = list(archive).index};
            plan.drop = {1, 2};
            const Job::Result r = run(plan);
            if (r.error == Fine)
                QCOMPARE(list(archive).index->nodes[0].files, 0);
            else
                QCOMPARE(load(archive), whole);
        }
    }

    // Making

    void making_()
    {
        const QString top = fresh(u"make"_s);
        save(top + u"/in/a.txt"_s, "1");
        save(top + u"/other/a.txt"_s, "2");
        // two files with the same name
        QCOMPARE(int(run(making(top + u"/a.zip"_s, Zip, {top + u"/in/a.txt"_s, top + u"/other/a.txt"_s})).error), int(Fine));
        QCOMPARE(int(run(extraction(top + u"/a.zip"_s, fresh(u"make-to"_s))).error), int(Fine));
        QCOMPARE(names(at(u"make-to"_s)), (QStringList{u"a (2).txt"_s, u"a.txt"_s}));
        // over one that is there: only when that was asked for
        const QByteArray old = load(top + u"/a.zip"_s);
        Job::Result r = run(making(top + u"/a.zip"_s, Zip, {top + u"/in/a.txt"_s}));
        QCOMPARE(r.path, top + u"/a (2).zip"_s);
        QCOMPARE(load(top + u"/a.zip"_s), old);
        Plan plan = making(top + u"/a.zip"_s, Zip, {top + u"/in/a.txt"_s});
        plan.replace = true;
        QCOMPARE(run(plan).path, top + u"/a.zip"_s);
        QVERIFY(load(top + u"/a.zip"_s) != old);
        // into the folder that is compressed
        r = run(making(top + u"/in/self.tar"_s, Tar, {top + u"/in"_s}));
        QCOMPARE(int(r.error), int(Fine));
        QVERIFY(list(top + u"/in/self.tar"_s).index->find("in/a.txt", false) > 0);
        // pipes can't be read, and nothing waits for them; a yes leaves them out
        ::mkfifo(QFile::encodeName(top + u"/other/pipe"_s).constData(), 0600);
        r = run(making(top + u"/p.tar"_s, Tar, {top + u"/other"_s}));
        QCOMPARE(int(r.error), int(Cancelled));
        QVERIFY(!QFileInfo::exists(top + u"/p.tar"_s));
        r = run(making(top + u"/p.tar"_s, Tar, {top + u"/other"_s}), [](const Question &q) { return Answer{.yes = q.kind == Question::Unread && q.name == "other/pipe"_L1}; });
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(r.left, 1);
        QCOMPARE(why(r), QStringList{u"failed other/pipe"_s});
        // names that aren't text can only be in a tar
        const QByteArray odd = QFile::encodeName(top + u"/odd/"_s) + "caf\xe9";
        QDir().mkpath(top + u"/odd"_s);
        ::close(::open(odd.constData(), O_CREAT | O_WRONLY, 0644));
        QCOMPARE(int(run(making(top + u"/o.zip"_s, Zip, {top + u"/odd"_s})).error), int(Name));
        QCOMPARE(int(run(making(top + u"/o.7z"_s, SevenZip, {top + u"/odd"_s})).error), int(Name));
        QVERIFY(!QFileInfo::exists(top + u"/o.zip"_s));
        QCOMPARE(int(run(making(top + u"/o.tar.gz"_s, TarGz, {top + u"/odd"_s})).error), int(Fine));
        QCOMPARE(int(run(extraction(top + u"/o.tar.gz"_s, fresh(u"make-to"_s))).error), int(Fine));
        QCOMPARE(names(at(u"make-to"_s)), (QStringList{u"odd"_s, u"odd/caf%E9"_s}));
        // who made it isn't in it
        QCOMPARE(int(run(making(top + u"/who.tar"_s, Tar, {top + u"/in/a.txt"_s})).error), int(Fine));
        QVERIFY(!load(top + u"/who.tar"_s).contains(qgetenv("USER").isEmpty() ? QByteArray("nobody at all") : qgetenv("USER")));
        QCOMPARE(int(run(making(top + u"/none.zip"_s, Zip, {top + u"/not there"_s})).error), int(Cancelled));
        QVERIFY(!QFileInfo::exists(top + u"/none.zip"_s));
    }

    void shrinking() // a file that gets shorter while it is read
    {
        const QString top = fresh(u"shrink"_s), big = top + u"/big"_s;
        save(big, QByteArray(60'000'000, 'a'));
        const Job::Result r = run(making(top + u"/a.tar.gz"_s, TarGz, {big}), {}, [&](Job &job) {
            connect(&job, &Job::progress, &job, [&] { ::truncate(QFile::encodeName(big).constData(), 1000); });
        });
        QCOMPARE(int(r.error), int(Shrunk));
        QVERIFY(!QFileInfo::exists(top + u"/a.tar.gz"_s));
    }

    // Passwords

    void passwords()
    {
        const QString archive = at(u"secret.zip"_s), to = fresh(u"secret"_s), of = sample();
        QFile::remove(archive);
        QCOMPARE(int(run(making(archive, Zip, {of}, "não é 123")).error), int(Fine));
        QVERIFY(!load(archive).contains("dash"));
        const Job::Result listed = list(archive); // the names aren't hidden
        QCOMPARE(int(listed.error), int(Fine));
        QVERIFY(listed.index->encrypted);
        for (size_t i = 0; i < listed.index->entries.size(); ++i)
            QVERIFY(listed.index->entries[i].type != File || !listed.index->entries[i].size || listed.index->entries[i].flags & Encrypted);
        int asked = 0;
        // cancelled
        QCOMPARE(int(run(extraction(archive, to)).error), int(Cancelled));
        QCOMPARE(names(to), QStringList());
        // wrong twice, then right
        const Job::Result r = run(extraction(archive, to), [&](const Question &q) {
            if (q.kind != Question::Password || q.again != (asked > 0))
                qFatal("not this question");
            return Answer{.yes = true, .password = ++asked < 3 ? "wrong" : "não é 123"};
        });
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(asked, 3);
        QCOMPARE(r.password, "não é 123");
        QCOMPARE(picture(to + u"/tree"_s, {.step = 1'000'000'000}), picture(of, {.step = 1'000'000'000}));
        // what is added gets the same password
        Plan plan{.kind = Job::Edit, .archive = archive, .index = listed.index};
        save(at(u"added.txt"_s), "added and secret");
        plan.files = {at(u"added.txt"_s)};
        QCOMPARE(int(run(plan).error), int(Cancelled));
        QCOMPARE(int(run(plan, [](const Question &) { return Answer{.yes = true, .password = "não é 123"}; }).error), int(Fine));
        QVERIFY(!load(archive).contains("added and secret"));
        plan = extraction(archive, fresh(u"secret"_s));
        plan.password = "não é 123";
        QCOMPARE(int(run(plan).error), int(Fine));
        QCOMPARE(load(at(u"secret/added.txt"_s)), "added and secret");
        QCOMPARE(int(run({.kind = Job::Test, .archive = archive, .password = "não é 123"}).error), int(Fine));
        // only zip can have one here
        for (const Format format : {SevenZip, TarZst})
            QCOMPARE(int(run(making(at(u"no.7z"_s), format, {of}, "x")).error), int(Locked));
        QVERIFY(!QFileInfo::exists(at(u"no.7z"_s)));
    }
    void passwordsOfOthers() // AES by libzip, both ways
    {
        if (!have("ziptool"))
            QSKIP("ziptool isn't installed");
        const QString top = fresh(u"aes"_s);
        save(top + u"/in.txt"_s, "for both");
        QCOMPARE(int(run(making(top + u"/ours.zip"_s, Zip, {top + u"/in.txt"_s}, "abc")).error), int(Fine));
        QByteArray out;
        QCOMPARE(shell(u"cd %1 && ziptool ours.zip set_password abc cat 0"_s.arg(top), &out), 0);
        QCOMPARE(out, "for both");
        QVERIFY(shell(u"cd %1 && ziptool ours.zip set_password no cat 0"_s.arg(top)));
        for (const QString &kind : {u"AES-128"_s, u"AES-256"_s}) {
            const QString theirs = top + u'/' + kind + u".zip"_s;
            QVERIFY2(!shell(u"ziptool %1 add x.txt 'made by libzip' set_file_encryption 0 %2 abc"_s.arg(theirs, kind), &out), out.constData());
            QVERIFY(!load(theirs).contains("libzip"));
            Plan plan = extraction(theirs, fresh(u"aes/to"_s));
            plan.password = "abc";
            QCOMPARE(int(run(plan).error), int(Fine));
            QCOMPARE(load(top + u"/to/x.txt"_s), "made by libzip");
        }
    }
    void oldPasswords() // ZipCrypto, by zip
    {
        if (!have("zip"))
            QSKIP("zip isn't installed");
        const QString archive = at(u"weak.zip"_s);
        QFile::remove(archive);
        QCOMPARE(shell(u"cd %1 && zip -qr -P abc %2 bin noise.bin"_s.arg(sample(), archive)), 0);
        const QString to = fresh(u"weak"_s);
        int wrong = 0;
        const Job::Result r = run(extraction(archive, to), [&](const Question &q) {
            return q.kind == Question::Password ? Answer{.yes = true, .password = ++wrong < 300 ? "wrong" + QByteArray::number(wrong) : "abc"} : Answer{};
        }); // so many that some pass its only check by chance
        QCOMPARE(int(r.error), int(Fine));
        QCOMPARE(wrong, 300);
        QCOMPARE(load(to + u"/noise.bin"_s), load(sample() + u"/noise.bin"_s));
    }

    // Names

    void oldNames_data()
    {
        QTest::addColumn<QByteArray>("encoding");
        QTest::addColumn<QStringList>("names");
        QTest::newRow("CP437") << QByteArray("CP437") << QStringList{u"café.txt"_s, u"naïve/ñandú.doc"_s, u"Übung für später.txt"_s};
        QTest::newRow("CP850") << QByteArray("CP850") << QStringList{u"relatório de ações.txt"_s, u"São João/não é.doc"_s, u"INFORMAÇÕES.TXT"_s, u"coração.txt"_s};
        QTest::newRow("Shift-JIS") << QByteArray("CP932") << QStringList{u"日本語の写真.txt"_s, u"フォルダ/テスト.doc"_s, u"表.txt"_s, u"ソフト.txt"_s};
        QTest::newRow("Windows-1252") << QByteArray("CP1252") << QStringList{u"relatório de ações.txt"_s, u"São João/não é.doc"_s, u"coração.txt"_s};
        QTest::newRow("Cyrillic") << QByteArray("CP866") << QStringList{u"Привет мир.txt"_s, u"Документы/отчёт.doc"_s};
    }
    void oldNames()
    {
        QFETCH(QByteArray, encoding);
        QFETCH(QStringList, names);
        QList<RawFile> files;
        QStringList wanted;
        for (const QString &name : names) {
            const QString in = QString::fromLatin1(encoding);
            QProcess p;
            p.start(u"iconv"_s, {u"-f"_s, u"UTF-8"_s, u"-t"_s, in});
            p.write(name.toUtf8());
            p.closeWriteChannel();
            p.waitForFinished();
            files.append({p.readAll(), name.toUtf8()});
            QVERIFY(!files.last().name.isEmpty());
        }
        const QString archive = at(u"old.zip"_s), to = fresh(u"old"_s);
        save(archive, rawZip(files));
        const Job::Result listed = list(archive);
        QCOMPARE(listed.index->encoding, encoding);
        QCOMPARE(int(run(extraction(archive, to)).error), int(Fine));
        for (const QString &name : names)
            QCOMPARE(load(to + u'/' + name), name.toUtf8());
        // chosen by hand
        QCOMPARE(list(archive, "KOI8-R").index->encoding, "KOI8-R");
        // after a change the names are UTF-8
        Plan plan{.kind = Job::Edit, .archive = archive, .encoding = listed.index->encoding, .index = listed.index};
        plan.files = {QFile::decodeName(QFile::encodeName(sample())) + u"/one byte"_s};
        QCOMPARE(int(run(plan).error), int(Fine));
        const Job::Result again = list(archive);
        QVERIFY(again.index->encoding.isEmpty());
        for (const QString &name : names)
            QVERIFY2(again.index->find(name.toUtf8(), false) > 0, qPrintable(name));
    }
    void unreadableNames()
    {
        QCOMPARE(Names::shown("a\nb\x7f"), u"a\u240ab\u2423"_s);
        QCOMPARE(Names::shown("photo\u202egpj.exe"_ba), u"photo\u2423gpj.exe"_s);
        QCOMPARE(Names::shown("caf\xe9 \xc3\xa9"), u"caf\\xe9 é"_s);
        QCOMPARE(Names::next("a.tar.gz", 2), "a (2).tar.gz");
        QCOMPARE(Names::next(".bashrc", 2), ".bashrc (2)");
        QCOMPARE(Names::next(QByteArray(255, 'x'), 12).size(), 255);
        QVERIFY(Names::next(("é"_ba).repeated(127), 2).isValidUtf8());
        QCOMPARE(Names::stem("photos.tar.zst"), "photos");
        QCOMPARE(Names::stem("a.b.zip"), "a.b");
        QCOMPARE(Names::stem(".zip"), ".zip");
    }

    // The list in the window

    void model()
    {
        const QString path = at(u"model.zip"_s);
        makeArchive(path, Zip, {{"b10.txt", QByteArray(10, 'x'), File, 0644, {}, false, 0, 1'700'000'300}, {"b9.txt", QByteArray(90, 'x'), File, 0644, {}, false, 0, 1'700'000'100}, {"Á.txt", "1", File, 0644, {}, false, 0, 1'700'000'200}, {"z/in/deep.png", "12345"}, {"z/a", "1"}});
        Model archive;
        const auto rows = [&] {
            QStringList all;
            for (int i = 0; i < archive.count(); ++i)
                all += archive.data(archive.index(i), Qt::UserRole).toString();
            return all;
        };
        QSignalSpy opened(&archive, &Model::opened);
        archive.openPath(path);
        QTRY_VERIFY(archive.some());
        QCOMPARE(rows(), (QStringList{u"z"_s, u"Á.txt"_s, u"b9.txt"_s, u"b10.txt"_s}));
        QCOMPARE(archive.files(), 5);
        QCOMPARE(archive.kind(), u"ZIP"_s);
        archive.sortBy(u"size"_s);
        QCOMPARE(rows(), (QStringList{u"z"_s, u"b9.txt"_s, u"b10.txt"_s, u"Á.txt"_s}));
        archive.sortBy(u"size"_s);
        QCOMPARE(rows(), (QStringList{u"z"_s, u"Á.txt"_s, u"b10.txt"_s, u"b9.txt"_s}));
        archive.sortBy(u"date"_s);
        QCOMPARE(rows(), (QStringList{u"z"_s, u"b10.txt"_s, u"Á.txt"_s, u"b9.txt"_s}));
        archive.sortBy(u"name"_s);
        archive.pick(1, u"only"_s);
        archive.pick(3, u"to"_s);
        QCOMPARE(archive.picked(), 3);
        QCOMPARE(archive.property("pickedWeight").toLongLong(), 101);
        archive.pick(2, u"turn"_s);
        QCOMPARE(archive.picked(), 2);
        archive.enter(0);
        QCOMPARE(archive.crumbs(), QStringList{u"z"_s});
        QCOMPARE(archive.picked(), 0);
        archive.enter(0);
        QCOMPARE(rows(), QStringList{u"deep.png"_s});
        archive.up();
        QVERIFY(archive.isPicked(0));
        archive.goTo(0);
        archive.look(u"DEEP"_s);
        QCOMPARE(rows(), QStringList{u"deep.png"_s});
        archive.pickAll(true);
        const QString to = fresh(u"model"_s);
        QSignalSpy done(&archive, &Model::finished);
        archive.extract(QUrl::fromLocalFile(to), false, false, true);
        QTRY_COMPARE(done.size(), 1);
        QCOMPARE(names(to), QStringList{u"deep.png"_s});
        // a folder and what is in it, both picked: once
        archive.look({});
        archive.look(u"in"_s);
        QCOMPARE(rows(), QStringList{u"in"_s});
        archive.look(u"e"_s); // deep.png, *.txt
        archive.pickAll(true);
        fresh(u"model"_s);
        // the file is removed from the archive, which is then shown again
        archive.look(u"b9"_s);
        archive.pickAll(true);
        archive.remove();
        QTRY_COMPARE(done.size(), 2);
        QTRY_COMPARE(archive.files(), 4);
        archive.openPath(at(u"no"_s));
        QTRY_VERIFY(!archive.loading());
        QVERIFY(!archive.some());
        // the recent ones
        const auto recent = [] { return QSettings().value(u"recent"_s).toStringList(); };
        QCOMPARE(recent().value(0), path);
        QCOMPARE(QSettings().value(u"recentTimes"_s).toStringList().size(), recent().size());
        archive.setRemembers(false); // what was there is forgotten too
        archive.openPath(path);
        QTRY_VERIFY(archive.some());
        QVERIFY(recent().isEmpty() && !QSettings().contains(u"recentTimes"_s));
        archive.setRemembers(true);
        archive.reload();
        QTRY_COMPARE(recent(), QStringList{path});
        archive.forgetRecent();
        QVERIFY(recent().isEmpty());
    }

    void quickLine() // several archives, one after the other
    {
        const QString to = fresh(u"line"_s);
        makeArchive(to + u"/a.zip"_s, Zip, {{"1", "1"}, {"2", "2"}});
        makeArchive(to + u"/b.tar.gz"_s, TarGz, {{"only", "1"}});
        save(to + u"/c.zip"_s, "not a zip");
        Model archive;
        QSignalSpy all(&archive, &Model::allDone), one(&archive, &Model::finished);
        archive.extractHere({to + u"/a.zip"_s, to + u"/c.zip"_s, to + u"/b.tar.gz"_s}, {});
        QTRY_COMPARE(all.size(), 1);
        QCOMPARE(all[0][0].toBool(), false);
        QCOMPARE(one.size(), 3);
        QCOMPARE(names(to), (QStringList{u"a"_s, u"a.zip"_s, u"a/1"_s, u"a/2"_s, u"b.tar.gz"_s, u"c.zip"_s, u"only"_s}));
    }

    // What Plasma and the island hear

    void tracker()
    {
        auto bus = QDBusConnection::sessionBus();
        if (!bus.isConnected() || !bus.registerService(u"org.kde.kuiserver"_s))
            QSKIP("no bus of its own");
        Server server;
        View view;
        QVERIFY(bus.registerObject(u"/JobViewServer"_s, &server, QDBusConnection::ExportScriptableSlots));
        QVERIFY(bus.registerObject(u"/view"_s, &view, QDBusConnection::ExportScriptableContents));
        {
            Tracker quick(u"extract"_s, u"Extracting"_s, u"/a.zip"_s, u"/b"_s, nullptr);
            quick.finish(0, {}, {});
            QTest::qWait(700);
            QCOMPARE(server.views, 0); // what is done in a moment is no news
        }
        Tracker tracker(u"extract"_s, u"Extracting"_s, u"/a.zip"_s, u"/b"_s, nullptr);
        QSignalSpy cancelled(&tracker, &Tracker::cancelled);
        QTRY_COMPARE(server.views, 1);
        QTRY_COMPARE(view.all.value(u"descriptionValue1"_s).toString(), u"/a.zip"_s);
        QTest::qWait(300);
        tracker.progress(50, 200);
        QTRY_COMPARE(view.all.value(u"percent"_s).toInt(), 25);
        QCOMPARE(view.all.value(u"waldrichJob"_s).toString(), u"extract"_s);
        // the view of Plasma, and who only listens
        Q_EMIT view.cancelRequested();
        QTRY_COMPARE(cancelled.size(), 1);
        auto call = QDBusMessage::createMethodCall(bus.baseService(), view.all.value(u"waldrichCancel"_s).toString(), u"lu.waldrich.Job"_s, u"Cancel"_s);
        QCOMPARE(bus.call(call).type(), QDBusMessage::ReplyMessage);
        QCOMPARE(cancelled.size(), 2);
        tracker.finish(0, {}, u"/b/a"_s);
        QTRY_COMPARE(view.code, 0);
        QCOMPARE(view.all.value(u"destUrl"_s).toString(), u"file:///b/a"_s);
    }
};

// A helper that lies
static int hostileHelper(const QByteArray &how)
{
    const int mode = how.split(' ').first().toInt();
    const QByteArray outside = how.sliced(how.indexOf(' ') + 1);
    quint32 length = 0;
    if (read(Talk, &length, sizeof length) != sizeof length)
        return 1;
    QByteArray asked(length, 0);
    for (quint32 at = 0; at < length;)
        at += quint32(qMax<ssize_t>(1, read(Talk, asked.data() + at, length - at)));
    QByteArray out;
    const auto frame = [&](quint32 kind, const QByteArray &body, qint64 says = -1) {
        const Header header{kind, says >= 0 ? quint32(says) : quint32(body.size())};
        out += QByteArray(reinterpret_cast<const char *>(&header), sizeof header) + body;
    };
    const auto bytes = [](const auto &body) { return QByteArray(reinterpret_cast<const char *>(&body), sizeof body); };
    const auto entry = [&](const QByteArray &name, Type type, int link = -1, const QByteArray &target = {}, qint64 size = 1) {
        EntryHead head{};
        head.size = size;
        head.type = type;
        head.link = link;
        head.mode = 07777;
        head.name = quint32(name.size());
        head.target = quint32(target.size());
        frame(Entry, bytes(head) + name + target);
    };
    const auto end = [&] { frame(End, bytes(EndBody{})); };
    const auto whole = [&](qint32 i) { frame(Whole, bytes(i)); };
    frame(Begin, bytes(BeginBody{ARCHIVE_FORMAT_ZIP, 0, 1}));
    switch (mode) {
    case 1:
        frame(Entry, "short");
        break;
    case 2:
        frame(Entry, {}, 0xffffffff);
        break;
    case 3:
        out = QByteArray(1 << 22, '\xff');
        break;
    case 4: // links to what isn't there
        entry("a", File, 5);
        break;
    case 5:
        entry("a", File);
        whole(-7);
        whole(1 << 30);
        end();
        break;
    case 6: // a link in the stage instead of a file
        entry("a", File);
        if (symlinkat((outside + "/victim").constData(), Folder, "0"))
            return 1;
        whole(0);
        end();
        break;
    case 7: // a folder
        entry("a", File);
        mkdirat(Folder, "0", 0700);
        whole(0);
        end();
        break;
    case 8: // a pipe
        entry("a", File);
        mkfifoat(Folder, "0", 0600);
        whole(0);
        end();
        break;
    case 9: // it says that it is done, and nothing is there
        entry("../../outside/victim", File);
        entry("b", File);
        whole(0);
        whole(1);
        end();
        break;
    case 10:
        entry("a", File, -1, {}, -5);
        break;
    case 11: { // names that are longer than they are
        EntryHead head{};
        head.name = 0xffffff00;
        head.target = 0x100;
        frame(Entry, bytes(head) + "a");
        break;
    }
    case 12:
        frame(End, bytes(EndBody{.error = 9999, .entries = -1, .bytes = -1, .left = -1}));
        break;
    }
    for (qsizetype at = 0; at < out.size();) {
        const ssize_t sent = write(Talk, out.constData() + at, size_t(out.size() - at));
        if (sent <= 0)
            break;
        at += sent;
    }
    return 0;
}

static int probe(char *argv[]) // what is the helper still able to do?
{
    const int stage = open(argv[3], O_RDONLY | O_DIRECTORY);
    if (!Engine::confine(stage, nullptr, 0))
        return 77;
    const auto say = [](const char *what, bool can) { printf("%s:%s ", what, can ? "yes" : "no"); };
    say("read", open(argv[2], O_RDONLY) >= 0);
    say("write", open(argv[2], O_WRONLY) >= 0 || open((QByteArray(argv[2]) + "x").constData(), O_WRONLY | O_CREAT, 0600) >= 0);
    say("chmod", !chmod(argv[2], 0777) || !fchmodat(AT_FDCWD, argv[2], 0777, 0) || !utimensat(AT_FDCWD, argv[2], nullptr, 0) || !truncate(argv[2], 0));
    say("net", socket(AF_INET, SOCK_STREAM, 0) >= 0 || socket(AF_UNIX, SOCK_STREAM, 0) >= 0);
    char *const arguments[] = {const_cast<char *>("true"), nullptr};
    say("run", execv("/usr/bin/true", arguments) == 0 || errno != EPERM);
    const int fd = openat(stage, "inside", O_WRONLY | O_CREAT, 0600);
    say("inside", fd >= 0 && write(fd, "x", 1) == 1);
    say("link", !symlinkat("/etc", stage, "link") || !linkat(AT_FDCWD, argv[2], stage, "hard", 0));
    say("folder", !mkdirat(stage, "folder", 0700));
    return 0;
}

int main(int argc, char *argv[])
{
    if (argc == 2 && !qstrcmp(argv[1], "--engine"))
        return qEnvironmentVariableIsSet("WALDRICH_TEST_HELPER") ? hostileHelper(qgetenv("WALDRICH_TEST_HELPER")) : Engine::run();
    if (argc == 4 && !qstrcmp(argv[1], "--probe"))
        return probe(argv);
    if (argc > 4 && !qstrcmp(argv[1], "--job")) {
        QCoreApplication app(argc, argv);
        Stage::ledger = app.arguments()[2];
        return oneJob(app.arguments().sliced(3));
    }
    qputenv("QT_QPA_PLATFORM", "offscreen");
    QStandardPaths::setTestModeEnabled(true);
    QApplication app(argc, argv);
    app.setOrganizationName(u"waldrich-archive-test"_s);
    TestArchive test;
    return QTest::qExec(&test, argc, argv);
}

#include "tst_archive.moc"
