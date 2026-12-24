// SPDX-License-Identifier: GPL-3.0-or-later
#include "engine.h"
#include "names.h"
#include "request.h"

#include <QByteArray>
#include <algorithm>
#include <archive.h>
#include <archive_entry.h>
#include <cerrno>
#include <chrono>
#include <clocale>
#include <csignal>
#include <cstddef>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/landlock.h>
#include <linux/seccomp.h>
#include <map>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <thread>
#include <unistd.h>
#include <vector>

using namespace Wire;

namespace Engine
{
static bool confineFiles(int folder, const char *const *readable, int count)
{
    const int abi = int(syscall(SYS_landlock_create_ruleset, nullptr, 0, LANDLOCK_CREATE_RULESET_VERSION));
    if (abi < 1)
        return false;
    constexpr __u64 Write = LANDLOCK_ACCESS_FS_WRITE_FILE | LANDLOCK_ACCESS_FS_READ_FILE | LANDLOCK_ACCESS_FS_MAKE_REG | LANDLOCK_ACCESS_FS_REMOVE_FILE;
    const __u64 cut = abi >= 3 ? LANDLOCK_ACCESS_FS_TRUNCATE : 0;
    landlock_ruleset_attr all{};
    all.handled_access_fs = Write | cut | LANDLOCK_ACCESS_FS_EXECUTE | LANDLOCK_ACCESS_FS_READ_DIR | LANDLOCK_ACCESS_FS_REMOVE_DIR | LANDLOCK_ACCESS_FS_MAKE_CHAR | LANDLOCK_ACCESS_FS_MAKE_DIR
        | LANDLOCK_ACCESS_FS_MAKE_SOCK | LANDLOCK_ACCESS_FS_MAKE_FIFO | LANDLOCK_ACCESS_FS_MAKE_BLOCK | LANDLOCK_ACCESS_FS_MAKE_SYM;
    const int rules = int(syscall(SYS_landlock_create_ruleset, &all, sizeof(all.handled_access_fs), 0));
    if (rules < 0)
        return false;
    const auto allow = [&](int fd, __u64 what) {
        landlock_path_beneath_attr rule{};
        rule.allowed_access = what;
        rule.parent_fd = fd;
        return !syscall(SYS_landlock_add_rule, rules, LANDLOCK_RULE_PATH_BENEATH, &rule, 0);
    };
    const auto read = [&](const char *path) {
        const int fd = open(path, O_PATH | O_CLOEXEC | O_NOFOLLOW);
        struct stat about;
        if (fd >= 0 && !fstat(fd, &about) && !S_ISLNK(about.st_mode))
            allow(fd, LANDLOCK_ACCESS_FS_READ_FILE | (S_ISDIR(about.st_mode) ? LANDLOCK_ACCESS_FS_READ_DIR : 0));
        if (fd >= 0)
            close(fd);
    };
    for (const char *path : {"/usr", "/nix/store", "/proc/self", "/sys/devices/system/cpu"})
        read(path);
    for (int i = 0; i < count; ++i)
        read(readable[i]);
    const bool good = (folder < 0 || allow(folder, Write | cut)) && !syscall(SYS_landlock_restrict_self, rules, 0);
    close(rules);
    return good;
}

// No sockets, no programs, and nothing that changes a file by its path, as the rules above don't cover that.
static bool confineCalls()
{
#if defined(__x86_64__)
    constexpr unsigned Arch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr unsigned Arch = AUDIT_ARCH_AARCH64;
#elif defined(__riscv) && __riscv_xlen == 64
    constexpr unsigned Arch = AUDIT_ARCH_RISCV64;
#else
    return false;
    constexpr unsigned Arch = 0;
#endif
    static constexpr unsigned Refused[] = {SYS_socket, SYS_connect, SYS_bind, SYS_execve, SYS_execveat, SYS_ptrace, SYS_process_vm_readv, SYS_process_vm_writev, SYS_io_uring_setup, SYS_kill, SYS_tkill, SYS_fchmodat,
        SYS_fchownat, SYS_utimensat, SYS_fchmod, SYS_fchown, SYS_setxattr, SYS_lsetxattr, SYS_fsetxattr, SYS_fremovexattr, SYS_removexattr, SYS_lremovexattr, SYS_mount, SYS_unshare, SYS_setns, SYS_add_key, SYS_keyctl, SYS_bpf, SYS_userfaultfd, SYS_perf_event_open, 452 /* fchmodat2 */,
#ifdef __x86_64__
        SYS_chmod, SYS_chown, SYS_lchown, SYS_utime, SYS_utimes, SYS_futimesat, SYS_fork, SYS_vfork,
#endif
    };
    std::vector<sock_filter> code{
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, arch)), BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, Arch, 1, 0), BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, nr)), BPF_JUMP(BPF_JMP | BPF_JGE | BPF_K, 0x40000000, 0, 1), BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM), // x32
    };
    for (const unsigned call : Refused) {
        code.push_back(BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, call, 0, 1));
        code.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ERRNO | EPERM));
    }
    code.push_back(BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW));
    const sock_fprog program{static_cast<unsigned short>(code.size()), code.data()};
    return !prctl(PR_SET_SECCOMP, SECCOMP_MODE_FILTER, &program);
}

bool confine(int folder, const char *const *readable, int count)
{
    if (prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0))
        return false;
    const bool files = confineFiles(folder, readable, count);
    return confineCalls() && files;
}

namespace
{
class Talker
{
public:
    void send(Frame kind, const void *body, size_t size, const char *more = nullptr, size_t moreSize = 0, const char *last = nullptr, size_t lastSize = 0)
    {
        const Header header{kind, quint32(size + moreSize + lastSize)};
        put(&header, sizeof header);
        put(body, size);
        put(more, moreSize);
        put(last, lastSize);
        if (m_buffer.size() > 60000)
            flush();
    }
    void flush()
    {
        for (size_t at = 0; at < m_buffer.size();) {
            const ssize_t sent = write(Talk, m_buffer.data() + at, m_buffer.size() - at);
            if (sent < 0 && errno == EINTR)
                continue;
            if (sent <= 0)
                _exit(1); // the window is gone
            at += size_t(sent);
        }
        m_buffer.clear();
    }

private:
    void put(const void *data, size_t size)
    {
        if (size)
            m_buffer.append(static_cast<const char *>(data), size);
    }
    std::string m_buffer;
};

struct Stop { // thrown to end the task
    Error error;
    QByteArray name = {};
};

class Task
{
public:
    explicit Task(Request request)
        : m_request(std::move(request))
    {
    }

    void run()
    {
        EndBody end{};
        QByteArray name;
        try {
            if (m_request.op == Create || m_request.op == Edit)
                write();
            else
                read();
            end.error = m_worst;
            name = m_worstName;
        } catch (const Stop &stop) {
            end.error = stop.error;
            name = stop.name;
        } catch (const std::bad_alloc &) {
            end.error = Memory;
        }
        end.entries = m_good;
        end.bytes = m_written;
        end.left = m_left;
        name.truncate(4096);
        m_out.send(End, &end, sizeof end, name.constData(), size_t(name.size()));
        m_out.flush();
    }

private:
    struct Reader {
        archive *a = nullptr;
        ~Reader() { archive_read_free(a); }
    };

    // What libarchive says is only text, so that is where the reason is
    static Error reason(archive *a, bool password)
    {
        const QByteArray text = QByteArray(archive_error_string(a)).toLower();
        const int number = archive_errno(a);
        if (text.contains("incorrect passphrase") || text.contains("too many incorrect"))
            return password ? WrongPassword : NeedsPassword;
        if (text.contains("passphrase"))
            return password ? WrongPassword : NeedsPassword;
        if (text.contains("encrypt") || text.contains("crypto"))
            return Locked;
        if (number == ENOMEM || text.contains("allocate"))
            return Memory;
        if (text.contains("unsupported") || text.contains("not supported") || text.contains("unknown compression") || text.contains("codec"))
            return Method;
        if (text.contains("unrecognized archive format"))
            return NotArchive;
        return Damaged;
    }

    void open(Reader &reader)
    {
        const auto begin = [&](bool raw) {
            archive_read_free(reader.a);
            archive *a = reader.a = archive_read_new();
            if (!a)
                throw std::bad_alloc();
            // not all of them: some start other programs, and "mtree" reads files of the disk
            for (const auto filter : {archive_read_support_filter_gzip, archive_read_support_filter_bzip2, archive_read_support_filter_xz, archive_read_support_filter_lzma, archive_read_support_filter_lzip, archive_read_support_filter_zstd,
                     archive_read_support_filter_lz4, archive_read_support_filter_compress, archive_read_support_filter_rpm, archive_read_support_filter_uu})
                filter(a);
            if (raw)
                archive_read_support_format_raw(a);
            else
                for (const auto format : {archive_read_support_format_zip, archive_read_support_format_7zip, archive_read_support_format_tar, archive_read_support_format_rar, archive_read_support_format_rar5,
                         archive_read_support_format_iso9660, archive_read_support_format_cab, archive_read_support_format_cpio, archive_read_support_format_lha, archive_read_support_format_xar, archive_read_support_format_ar,
                         archive_read_support_format_warc})
                    format(a);
            if (!m_request.password.isEmpty())
                archive_read_add_passphrase(a, m_request.password.constData());
            lseek(Archive, 0, SEEK_SET);
            return archive_read_open_fd(a, Archive, 65536) < ARCHIVE_WARN ? ARCHIVE_FATAL : archive_read_next_header(a, &m_entry);
        };
        m_status = begin(false);
        if (m_status == ARCHIVE_FATAL && reason(reader.a, false) == NotArchive) {
            m_status = begin(true); // one compressed file
            if (m_status < ARCHIVE_WARN || archive_filter_count(reader.a) < 2)
                throw Stop{NotArchive};
        }
        const BeginBody body{archive_format(reader.a), archive_filter_code(reader.a, 0), archive_filter_count(reader.a)};
        m_out.send(Begin, &body, sizeof body);
    }

    void progress(archive *a, bool now = false)
    {
        const auto time = std::chrono::steady_clock::now();
        if (!now && time - m_told < std::chrono::milliseconds(80))
            return;
        m_told = time;
        const ProgressBody body{a ? archive_filter_bytes(a, -1) : 0, m_written};
        m_out.send(Progress, &body, sizeof body);
        m_out.flush();
    }

    void complain(Error error, const QByteArray &name)
    {
        ++m_left;
        if (m_worst == Fine) {
            m_worst = error;
            m_worstName = name;
        }
    }

    struct Seen {
        QByteArray name;
        int link = -1;
        Type type = File;
    };
    // Tells the window about the entry
    Seen look(archive *a, int index)
    {
        Seen seen;
        const char *name = archive_entry_pathname(m_entry);
        seen.name = name ? QByteArray(name) : QByteArray();
        const mode_t type = archive_entry_filetype(m_entry);
        const char *target = archive_entry_symlink(m_entry), *hard = archive_entry_hardlink(m_entry);
        seen.type = type == AE_IFDIR ? Dir : type == AE_IFLNK ? Link : type == AE_IFREG ? File : hard && !type ? File : !type && archive_format(a) == ARCHIVE_FORMAT_RAW ? File : Special;
        const int family = archive_format(a) & ARCHIVE_FORMAT_BASE_MASK;
        if (family != ARCHIVE_FORMAT_ZIP && family != ARCHIVE_FORMAT_7ZIP) {
            if (hard) {
                const auto it = m_paths.find(hard);
                if (it == m_paths.end())
                    seen.type = Special; // to something that isn't in here
                else
                    seen.link = it->second;
            }
            if (seen.type == File && seen.link < 0)
                m_paths[seen.name.toStdString()] = index;
            else if (seen.link >= 0)
                m_paths[seen.name.toStdString()] = seen.link;
        }
        EntryHead head{};
        head.size = archive_entry_size_is_set(m_entry) ? archive_entry_size(m_entry) : 0;
        head.time = archive_entry_mtime_is_set(m_entry) ? archive_entry_mtime(m_entry) : 0;
        head.nano = archive_entry_mtime_is_set(m_entry) ? quint32(archive_entry_mtime_nsec(m_entry)) : 0;
        head.mode = archive_entry_perm(m_entry);
        head.link = seen.link;
        head.type = seen.type;
        head.flags = (archive_entry_is_encrypted(m_entry) ? Encrypted : 0) | (archive_entry_sparse_count(m_entry) > 0 ? Sparse : 0) | (archive_entry_size_is_set(m_entry) ? 0 : SizeUnknown);
        head.name = quint32(qMin<qsizetype>(seen.name.size(), 100000));
        head.target = target ? quint32(qMin<size_t>(strlen(target), 100000)) : 0;
        m_out.send(Entry, &head, sizeof head, seen.name.constData(), head.name, target, head.target);
        return seen;
    }

    // Reads the data of the entry. False when it is damaged and the next one may still be good.
    template<typename Take>
    bool data(archive *a, const QByteArray &name, const Take &take)
    {
        for (;;) {
            const void *bytes = nullptr;
            size_t size = 0;
            la_int64_t at = 0;
            const int status = archive_read_data_block(a, &bytes, &size, &at);
            if (status == ARCHIVE_EOF)
                return true;
            if (status == ARCHIVE_RETRY)
                continue;
            if (status < ARCHIVE_OK) {
                Error why = reason(a, !m_request.password.isEmpty());
                // the old encryption of zip lets one wrong password in 256 pass, and then the data is rubbish
                if (why == Damaged && archive_entry_is_encrypted(m_entry) && !QByteArray(archive_error_string(a)).contains("uthentication"))
                    why = WrongPassword;
                if (archive_entry_is_encrypted(m_entry) && (archive_format(a) & ARCHIVE_FORMAT_BASE_MASK) != ARCHIVE_FORMAT_ZIP)
                    why = Locked; // and the others in it may not be
                if (status == ARCHIVE_FATAL || why == NeedsPassword || why == WrongPassword || why == Memory)
                    throw Stop{why, name};
                complain(why, name);
                return false;
            }
            take(static_cast<const char *>(bytes), size, qint64(at));
            progress(a);
        }
    }

    bool next(archive *a)
    {
        do
            m_status = archive_read_next_header(a, &m_entry);
        while (m_status == ARCHIVE_RETRY);
        return m_status != ARCHIVE_EOF;
    }

    void spend(qint64 size)
    {
        m_spent += size;
        if (m_request.most >= 0 && m_spent > m_request.most)
            throw Stop{TooMuch};
    }

    void read()
    {
        Reader reader;
        open(reader);
        archive *a = reader.a;
        int index = 0;
        for (bool more = m_status != ARCHIVE_EOF; more; more = next(a), ++index) {
            if (m_status < ARCHIVE_WARN) {
                const Error why = reason(a, !m_request.password.isEmpty());
                if (m_status == ARCHIVE_FATAL || why == NeedsPassword || why == WrongPassword || why == Locked)
                    throw Stop{why};
            }
            if (index >= MostEntries)
                throw Stop{TooMany};
            const Seen seen = look(a, index);
            if (m_status < ARCHIVE_WARN) {
                complain(reason(a, true), seen.name);
                continue;
            }
            if (m_request.op == List || seen.type != File || (!m_request.all && !m_request.wanted.contains(index))) {
                progress(a);
                continue;
            }
            if (m_request.op == Test) {
                if (data(a, seen.name, [&](const char *, size_t size, qint64) { m_written += qint64(size); }))
                    ++m_good;
                continue;
            }
            extract(a, seen, index);
        }
        progress(a, true);
    }

    void extract(archive *a, const Seen &seen, int index)
    {
        // a hard link may bring the data of the file that it belongs to
        const int owner = seen.link >= 0 ? seen.link : index;
        int fd = -1;
        qint64 end = 0;
        const auto make = [&] {
            fd = openat(Folder, QByteArray::number(owner).constData(), O_WRONLY | O_CREAT | O_TRUNC | O_NOFOLLOW | O_CLOEXEC, 0600);
            if (fd < 0)
                throw Stop{errno == ENOSPC || errno == EDQUOT ? NoSpace : Error::Write, seen.name};
            spend(4096);
        };
        struct Closer {
            int &fd;
            ~Closer()
            {
                if (fd >= 0)
                    ::close(fd);
            }
        } closer{fd};
        if (seen.link < 0)
            make();
        const bool good = data(a, seen.name, [&](const char *bytes, size_t size, qint64 at) {
            if (fd < 0)
                make();
            spend(qint64(size));
            for (size_t done = 0; done < size;) {
                const ssize_t part = pwrite(fd, bytes + done, size - done, at + qint64(done));
                if (part < 0 && errno == EINTR)
                    continue;
                if (part <= 0)
                    throw Stop{errno == ENOSPC || errno == EDQUOT ? NoSpace : Error::Write, seen.name};
                done += size_t(part);
            }
            m_written += qint64(size);
            end = at + qint64(size);
        });
        if (fd >= 0 && archive_entry_size_is_set(m_entry) && archive_entry_size(m_entry) > end && ftruncate(fd, archive_entry_size(m_entry))) // a hole at the end
            throw Stop{NoSpace, seen.name};
        if (!good)
            return;
        ++m_good;
        const qint32 whole = index;
        m_out.send(Whole, &whole, sizeof whole);
    }

    // Writing

    void check(int status)
    {
        if (status >= ARCHIVE_WARN)
            return;
        const int number = archive_errno(m_to);
        throw Stop{number == ENOSPC || number == EDQUOT ? NoSpace : number == ENOMEM ? Memory : Error::Write};
    }

    void put(const char *bytes, size_t size)
    {
        while (size) {
            const la_ssize_t done = archive_write_data(m_to, bytes, size);
            if (done < 0)
                check(int(done));
            if (done <= 0)
                throw Stop{Error::Write};
            bytes += done;
            size -= size_t(done);
        }
    }

    void header(const QByteArray &name, const char *target)
    {
        const bool strict = m_request.format == Zip || m_request.format == SevenZip;
        if (strict && (!name.isValidUtf8() || (target && !QByteArrayView(target).isValidUtf8())))
            throw Stop{Name, name};
        const int status = archive_write_header(m_to, m_entry);
        if (status < ARCHIVE_WARN) {
            if (archive_errno(m_to) == ENOSPC || archive_errno(m_to) == EDQUOT)
                throw Stop{NoSpace};
            throw Stop{Name, name};
        }
        ++m_good;
    }

    void write()
    {
        m_to = archive_write_new();
        if (!m_to)
            throw std::bad_alloc();
        struct Closer {
            archive *&a;
            ~Closer() { archive_write_free(a); }
        } closer{m_to};
        for (const Source &source : std::as_const(m_request.sources))
            measure(AT_FDCWD, source.path.constData(), 0);
        const QByteArray threads = QByteArray::number(qBound(1u, std::thread::hardware_concurrency() / 2, 8u));
        switch (m_request.format) {
        case Zip:
            check(archive_write_set_format_zip(m_to));
            if (!m_request.password.isEmpty()) {
                if (archive_write_set_options(m_to, "zip:encryption=aes256") != ARCHIVE_OK) // never without, or with a weaker one
                    throw Stop{Locked};
                check(archive_write_set_passphrase(m_to, m_request.password.constData()));
            }
            break;
        case SevenZip:
            check(archive_write_set_format_7zip(m_to));
            check(archive_write_set_options(m_to, "7zip:compression=lzma2"));
            break;
        default:
            check(archive_write_set_format_pax(m_to)); // the "restricted" one drops the parts of a second
            if (m_apart || m_request.apart) // names whose bytes would come back as others, as "e" and an accent become one letter
                archive_write_set_options(m_to, "pax:hdrcharset=BINARY");
        }
        if (!m_request.password.isEmpty() && m_request.format != Zip)
            throw Stop{Locked};
        switch (m_request.format) {
        case TarGz:
            check(archive_write_add_filter_gzip(m_to));
            break;
        case TarBz2:
            check(archive_write_add_filter_bzip2(m_to));
            break;
        case TarXz:
            check(archive_write_add_filter_xz(m_to));
            archive_write_set_options(m_to, ("xz:threads=" + threads).constData());
            break;
        case TarZst:
            check(archive_write_add_filter_zstd(m_to));
            archive_write_set_options(m_to, ("zstd:threads=" + threads).constData());
            break;
        case TarLz4:
            check(archive_write_add_filter_lz4(m_to));
            break;
        default:
            break;
        }
        archive_write_set_bytes_per_block(m_to, 1 << 17);
        archive_write_set_bytes_in_last_block(m_to, 1);
        check(archive_write_open_fd(m_to, Out));

        if (m_request.op == Edit) {
            struct stat about;
            if (!fstat(Archive, &about))
                m_self = {about.st_dev, about.st_ino};
            copy();
        }
        m_out.send(Total, &m_total, sizeof m_total);
        archive_entry *entry = archive_entry_new();
        if (!entry)
            throw std::bad_alloc();
        m_entry = entry;
        for (const Source &source : std::as_const(m_request.sources))
            add(AT_FDCWD, source.path, source.name, 0);
        archive_entry_free(entry);
        check(archive_write_close(m_to));
        progress(nullptr, true);
    }

    void copy()
    {
        Reader reader;
        open(reader);
        archive *a = reader.a;
        int index = 0;
        std::map<int, QByteArray> names;
        static const char zeros[65536] = {};
        for (bool more = m_status != ARCHIVE_EOF; more; more = next(a), ++index) {
            if (m_status < ARCHIVE_WARN)
                throw Stop{reason(a, !m_request.password.isEmpty())};
            if (index >= MostEntries)
                throw Stop{TooMany};
            const Seen seen = look(a, index);
            QByteArray name = m_request.names.value(index, seen.name);
            names[index] = name;
            if (m_request.drop.contains(index))
                continue;
            if (name.isEmpty() || (seen.type == File && !archive_entry_size_is_set(m_entry)))
                throw Stop{Damaged, name};
            if (name != seen.name)
                archive_entry_copy_pathname(m_entry, name.constData());
            const qint64 size = seen.type == File && archive_entry_size_is_set(m_entry) ? archive_entry_size(m_entry) : 0;
            if (seen.link >= 0) {
                if (size > 0) // with its own data: then it is a file
                    archive_entry_set_hardlink(m_entry, nullptr);
                else
                    archive_entry_copy_hardlink(m_entry, names[seen.link].constData());
            }
            header(name, archive_entry_symlink(m_entry));
            if (!size)
                continue;
            qint64 end = 0;
            const auto fill = [&](qint64 to) {
                for (; end < to; end += qMin<qint64>(to - end, sizeof zeros))
                    put(zeros, size_t(qMin<qint64>(to - end, sizeof zeros)));
            };
            if (!data(a, name, [&](const char *bytes, size_t part, qint64 at) {
                    fill(at);
                    put(bytes, part);
                    end = at + qint64(part);
                    m_written += qint64(part);
                }))
                throw Stop{m_worst, name}; // nothing is rewritten from what is damaged
            fill(size);
            if (end != size)
                throw Stop{Damaged, name};
        }
    }

    static std::vector<std::string> children(int fd)
    {
        std::vector<std::string> names;
        const int other = dup(fd);
        DIR *dir = other < 0 ? nullptr : fdopendir(other);
        if (!dir) {
            if (other >= 0)
                close(other);
            return names;
        }
        while (const dirent *one = readdir(dir))
            if (strcmp(one->d_name, ".") && strcmp(one->d_name, ".."))
                names.push_back(one->d_name);
        closedir(dir);
        std::ranges::sort(names);
        return names;
    }
    static constexpr int Deepest = 400; // each one is an open file

    void measure(int parent, const char *name, int depth)
    {
        struct stat about;
        if (fstatat(parent, name, &about, AT_SYMLINK_NOFOLLOW))
            return;
        m_apart |= Names::apart(name);
        if (S_ISREG(about.st_mode))
            m_total += about.st_size;
        if (!S_ISDIR(about.st_mode) || depth > Deepest)
            return;
        const int fd = openat(parent, name, O_RDONLY | O_DIRECTORY | O_NOFOLLOW | O_CLOEXEC);
        if (fd < 0)
            return;
        for (const std::string &one : children(fd))
            measure(fd, one.c_str(), depth + 1);
        close(fd);
    }

    void lost(const QByteArray &name)
    {
        if (!m_request.skip)
            throw Stop{Unread, name};
        ++m_left;
        m_out.send(Left, name.constData(), size_t(qMin<qsizetype>(name.size(), 100000)));
    }

    void add(int parent, const QByteArray &path, const QByteArray &name, int depth)
    {
        struct stat about;
        if (fstatat(parent, path.constData(), &about, AT_SYMLINK_NOFOLLOW) || depth > Deepest)
            return lost(name);
        if (S_ISREG(about.st_mode) && m_self == std::pair(about.st_dev, about.st_ino))
            return; // the archive itself
        if (!S_ISREG(about.st_mode) && !S_ISDIR(about.st_mode) && !S_ISLNK(about.st_mode))
            return lost(name); // a device, a pipe
        struct Fd {
            int fd = -1;
            ~Fd()
            {
                if (fd >= 0)
                    close(fd);
            }
        } file;
        if (!S_ISLNK(about.st_mode)) {
            file.fd = openat(parent, path.constData(), O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_NOCTTY | O_CLOEXEC | (S_ISDIR(about.st_mode) ? O_DIRECTORY : 0));
            struct stat now;
            if (file.fd < 0 || fstat(file.fd, &now) || (now.st_mode & S_IFMT) != (about.st_mode & S_IFMT))
                return lost(name);
            about = now;
        }
        archive_entry_clear(m_entry);
        archive_entry_copy_pathname(m_entry, name.constData());
        archive_entry_set_filetype(m_entry, about.st_mode & S_IFMT);
        archive_entry_set_perm(m_entry, about.st_mode & 0777);
        archive_entry_set_mtime(m_entry, about.st_mtim.tv_sec, about.st_mtim.tv_nsec);
        // the archive doesn't say whose files these were
        archive_entry_set_uid(m_entry, 0);
        archive_entry_set_gid(m_entry, 0);
        if (S_ISLNK(about.st_mode)) {
            char target[4097];
            const ssize_t length = readlinkat(parent, path.constData(), target, sizeof target - 1);
            if (length <= 0)
                return lost(name);
            target[length] = 0;
            archive_entry_copy_symlink(m_entry, target);
            archive_entry_set_size(m_entry, 0);
            return header(name, target);
        }
        if (S_ISDIR(about.st_mode)) {
            header(name, nullptr);
            for (const std::string &one : children(file.fd))
                add(file.fd, QByteArray::fromStdString(one), name + '/' + QByteArray::fromStdString(one), depth + 1);
            return;
        }
        if (about.st_nlink > 1 && m_request.format >= Tar) {
            const auto [it, first] = m_links.try_emplace({about.st_dev, about.st_ino}, name);
            if (!first) {
                archive_entry_copy_hardlink(m_entry, it->second.constData());
                archive_entry_set_size(m_entry, 0);
                m_written += about.st_size;
                return header(name, nullptr);
            }
        }
        archive_entry_set_size(m_entry, about.st_size);
        header(name, nullptr);
        posix_fadvise(file.fd, 0, 0, POSIX_FADV_SEQUENTIAL);
        m_buffer.resize(1 << 20);
        for (qint64 rest = about.st_size; rest > 0;) {
            const ssize_t part = ::read(file.fd, m_buffer.data(), size_t(qMin<qint64>(rest, qint64(m_buffer.size()))));
            if (part < 0 && errno == EINTR)
                continue;
            if (part <= 0) // its size is already written, so there is no way back
                throw Stop{part < 0 ? Unread : Shrunk, name};
            put(m_buffer.data(), size_t(part));
            rest -= part;
            m_written += part;
            progress(nullptr);
        }
    }

    const Request m_request;
    Talker m_out;
    archive_entry *m_entry = nullptr;
    archive *m_to = nullptr;
    int m_status = ARCHIVE_OK;
    std::map<std::string, int, std::less<>> m_paths; // for hard links
    std::map<std::pair<dev_t, ino_t>, QByteArray> m_links;
    std::pair<dev_t, ino_t> m_self{};
    std::vector<char> m_buffer;
    std::chrono::steady_clock::time_point m_told{};
    qint64 m_written = 0, m_spent = 0, m_total = 0;
    int m_good = 0, m_left = 0;
    bool m_apart = false;
    Error m_worst = Fine;
    QByteArray m_worstName;
};
}

int run()
{
    prctl(PR_SET_PDEATHSIG, SIGKILL);
    // a broken file isn't a crash to report, and none may eat all of the memory
    prctl(PR_SET_DUMPABLE, 0); // the limit of 1 can't be set where the session allows 0, and 0 still reports
    const rlimit none{1, 1};
    setrlimit(RLIMIT_CORE, &none);
#ifndef __SANITIZE_ADDRESS__ // that takes terabytes of addresses
    const qint64 memory = qint64(sysconf(_SC_PHYS_PAGES)) * sysconf(_SC_PAGESIZE);
    const rlimit most{rlim_t(qMin<qint64>(memory / 2, 4ll << 30)), rlim_t(qMin<qint64>(memory / 2, 4ll << 30))};
    setrlimit(RLIMIT_AS, &most);
#endif
    // names are bytes in here, whatever the language of the session is
    setlocale(LC_ALL, "C.UTF-8");
    setenv("TMPDIR", "/proc/self/fd/6", 1); // 7z needs a file on the side

    quint32 length = 0;
    const auto take = [](void *to, size_t size) {
        for (size_t at = 0; at < size;) {
            const ssize_t part = read(Talk, static_cast<char *>(to) + at, size - at);
            if (part < 0 && errno == EINTR)
                continue;
            if (part <= 0)
                return false;
            at += size_t(part);
        }
        return true;
    };
    if (!take(&length, sizeof length))
        return 1;
    QByteArray bytes(length, Qt::Uninitialized);
    if (!take(bytes.data(), length))
        return 1;
    Request request = unpack(bytes);
    std::vector<const char *> readable;
    for (const Source &source : std::as_const(request.sources))
        readable.push_back(source.path.constData());
    // before anything is read from the archive; an old kernel can't, then it is still another process with limits
    confine(fcntl(Folder, F_GETFD) < 0 ? -1 : Folder, readable.data(), int(readable.size()));
    Task(std::move(request)).run();
    return 0;
}
}
