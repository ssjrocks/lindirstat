#include "dupes.h"
#include "volumes.h"
#include <QCryptographicHash>
#include <algorithm>
#include <chrono>
#include <cstring>
#include <fcntl.h>
#include <map>
#include <sys/stat.h>
#include <unistd.h>
#include <unordered_map>
#include <unordered_set>
#define XXH_INLINE_ALL
#include <xxhash.h>

static constexpr int64_t HeadSize = 16 * 1024;
static constexpr int64_t SparseFrom = 64ll << 20;
static constexpr size_t BufferSize = 1 << 20;

QString hashName(Hash h) {
    static const char *const names[] = {"XXH3 (128 bit)", "SHA-256", "SHA-512", "SHA-1", "MD5", "BLAKE2b (256 bit)"};
    return QString::fromLatin1(names[int(h)]);
}

namespace {
class Hasher {
public:
    explicit Hasher(Hash h) : kind(h), qt(algorithm(h)) {
        if (kind == Hash::XXH3) {
            xx = XXH3_createState();
            XXH3_128bits_reset(xx);
        }
    }
    ~Hasher() {
        if (xx)
            XXH3_freeState(xx);
    }
    Hasher(const Hasher &) = delete;
    Hasher &operator=(const Hasher &) = delete;
    void add(const char *p, size_t n) {
        if (xx)
            XXH3_128bits_update(xx, p, n);
        else
            qt.addData(QByteArrayView(p, qsizetype(n)));
    }
    QByteArray result() {
        if (!xx)
            return qt.result().toHex();
        XXH128_canonical_t c;
        XXH128_canonicalFromHash(&c, XXH3_128bits_digest(xx));
        return QByteArray(reinterpret_cast<const char *>(c.digest), sizeof c.digest).toHex();
    }

private:
    static QCryptographicHash::Algorithm algorithm(Hash h) {
        switch (h) {
        case Hash::SHA512: return QCryptographicHash::Sha512;
        case Hash::SHA1: return QCryptographicHash::Sha1;
        case Hash::MD5: return QCryptographicHash::Md5;
        case Hash::BLAKE2b: return QCryptographicHash::Blake2b_256;
        default: return QCryptographicHash::Sha256;
        }
    }
    Hash kind;
    QCryptographicHash qt;
    XXH3_state_t *xx = nullptr;
};

class File {
public:
    explicit File(const QByteArray &path) {
        const int flags = O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK;
        fd = ::open(path.constData(), flags | O_NOATIME);
        if (fd < 0 && errno == EPERM)
            fd = ::open(path.constData(), flags);
        struct stat st;
        if (fd >= 0 && (::fstat(fd, &st) != 0 || !S_ISREG(st.st_mode))) {
            ::close(fd);
            fd = -1;
        }
    }
    ~File() {
        if (fd >= 0)
            ::close(fd);
    }
    // Reads until n bytes or the end; -1 on an error.
    ssize_t read(char *p, size_t n, int64_t at) const {
        size_t got = 0;
        while (got < n) {
            const ssize_t r = ::pread(fd, p + got, n - got, at + int64_t(got));
            if (r < 0 && errno == EINTR)
                continue;
            if (r < 0)
                return -1;
            if (!r)
                break;
            got += size_t(r);
        }
        return ssize_t(got);
    }
    int fd = -1;
};
} // namespace

QByteArray hashFile(const QByteArray &path, Hash h, const std::atomic<bool> *stop, const std::function<void(int64_t)> &read) {
    const File f(path);
    if (f.fd < 0)
        return {};
    ::posix_fadvise(f.fd, 0, 0, POSIX_FADV_SEQUENTIAL);
    Hasher hasher(h);
    std::vector<char> buffer(BufferSize);
    for (int64_t at = 0;;) {
        if (stop && *stop)
            return {};
        const ssize_t n = f.read(buffer.data(), buffer.size(), at);
        if (n < 0)
            return {};
        hasher.add(buffer.data(), size_t(n));
        at += n;
        if (read)
            read(n);
        if (size_t(n) < buffer.size())
            return hasher.result();
    }
}

bool sameContent(const QByteArray &a, const QByteArray &b) {
    const File x(a), y(b);
    if (x.fd < 0 || y.fd < 0)
        return false;
    std::vector<char> p(BufferSize), q(BufferSize);
    for (int64_t at = 0;;) {
        const ssize_t n = x.read(p.data(), p.size(), at), m = y.read(q.data(), q.size(), at);
        if (n < 0 || n != m || memcmp(p.data(), q.data(), size_t(n)) != 0)
            return false;
        if (size_t(n) < p.size())
            return true;
        at += n;
    }
}

DupeFinder::DupeFinder(const Tree &, Node *under, const DupeOptions &o) : options(o) {
    std::unordered_map<int64_t, std::vector<Node *>> bySize;
    std::unordered_map<uint32_t, bool> usable; // by file system
    Tree::walk(under, [&](Node *n) {
        if (n->kind == Kind::File && !n->has(LinkCopy) && n->size >= std::max<int64_t>(options.smallest, 1))
            bySize[n->size].push_back(n);
        return true;
    });
    int threadLimit = std::clamp(int(std::thread::hardware_concurrency()) / 2, 1, 8);
    for (auto &[size, nodes] : bySize) {
        if (nodes.size() < 2)
            continue;
        Set s;
        for (Node *n : nodes) {
            const auto known = usable.find(n->dev);
            bool use = known != usable.end() && known->second;
            const QByteArray p = Tree::path(n);
            if (known == usable.end()) {
                use = options.network || !isNetworkType(typeOf(p));
                usable[n->dev] = use;
                if (use && isSpinning(n->dev))
                    threadLimit = 1;
            }
            if (use)
                s.push_back({n, p});
        }
        if (s.size() < 2)
            continue;
        filesTotal += s.size();
        bytesTotal += size * int64_t(s.size());
        sets.push_back(std::move(s));
    }
    // The largest first: that is where duplicates cost the most.
    std::sort(sets.begin(), sets.end(), [](const Set &a, const Set &b) { return a[0].node->size > b[0].node->size; });
    threadCount = options.threads > 0 ? options.threads : threadLimit;
}

DupeFinder::~DupeFinder() {
    cancel();
    wait();
}

void DupeFinder::start() {
    running = threadCount;
    for (int i = 0; i < threadCount; ++i)
        threads.emplace_back([this] { run(); });
}

void DupeFinder::wait() {
    for (std::thread &t : threads)
        if (t.joinable())
            t.join();
}

void DupeFinder::run() {
    for (;;) {
        while (paused && !stop)
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        const size_t i = next++;
        if (stop || i >= sets.size())
            break;
        handle(sets[i]);
    }
    if (!--running)
        finished = true;
}

void DupeFinder::handle(const Set &set) {
    const int64_t size = set[0].node->size;
    std::vector<char> buffer(size_t(std::min(size, HeadSize)));
    std::map<QByteArray, std::vector<const Candidate *>> heads;
    const auto drop = [&](bool failed) { // this file is settled without reading all of it
        filesDone++;
        bytesDone += size;
        unreadable += failed ? 1 : 0;
    };
    for (const Candidate &c : set) {
        if (stop)
            return;
        const File f(c.path);
        // Changed since the scan: whatever it holds now, it's not the file that was listed.
        struct stat st;
        if (f.fd < 0 || ::fstat(f.fd, &st) != 0 || st.st_size != size || f.read(buffer.data(), buffer.size(), 0) != ssize_t(buffer.size())) {
            drop(true);
            continue;
        }
        const bool whole = size <= HeadSize;
        Hasher h(whole ? options.hash : Hash::XXH3);
        h.add(buffer.data(), buffer.size());
        heads[h.result()].push_back(&c);
    }
    const auto report = [&](const std::map<QByteArray, std::vector<const Candidate *>> &same, bool probable) {
        for (const auto &[hash, files] : same) {
            if (files.size() < 2)
                continue;
            DupeGroup g{hash, size, probable, {}};
            for (const Candidate *c : files)
                g.files.push_back(c->node);
            std::lock_guard l(lock);
            found.push_back(std::move(g));
        }
    };
    if (size <= HeadSize) {
        report(heads, false);
        for (size_t i = 0; i < set.size(); ++i)
            filesDone++, bytesDone += size;
        return;
    }
    const bool sampled = options.sparse && size > SparseFrom;
    for (const auto &[head, files] : heads) {
        if (files.size() < 2) {
            drop(false);
            continue;
        }
        std::map<QByteArray, std::vector<const Candidate *>> full;
        for (const Candidate *c : files) {
            if (stop)
                return;
            QByteArray hash;
            int64_t counted = 0;
            if (sampled) {
                // 32 samples of 256 KiB spread over the file, its end included.
                constexpr int Samples = 32;
                std::vector<char> part(256 * 1024);
                const File f(c->path);
                Hasher h(options.hash);
                bool ok = f.fd >= 0;
                for (int i = 0; ok && i < Samples; ++i) {
                    const int64_t at = (size - int64_t(part.size())) / (Samples - 1) * i;
                    ok = f.read(part.data(), part.size(), i == Samples - 1 ? size - int64_t(part.size()) : at) == ssize_t(part.size());
                    h.add(part.data(), part.size());
                }
                if (ok)
                    hash = h.result();
            } else {
                hash = hashFile(c->path, options.hash, &stop, [&](int64_t n) {
                    counted += n;
                    bytesDone += n;
                    while (paused && !stop)
                        std::this_thread::sleep_for(std::chrono::milliseconds(50));
                });
            }
            if (stop)
                return;
            bytesDone += size - counted;
            filesDone++;
            if (hash.isEmpty())
                unreadable++;
            else
                full[hash].push_back(c);
        }
        report(full, sampled);
    }
}

DupeFinder::Progress DupeFinder::progress() const {
    return {filesDone, filesTotal, bytesDone, bytesTotal, unreadable, finished};
}

std::vector<DupeGroup> DupeFinder::take() {
    std::lock_guard g(lock);
    return std::exchange(found, {});
}
