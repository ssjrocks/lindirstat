#include "tree.h"
#include <QHash>
#include <algorithm>
#include <cstring>
#include <sys/stat.h>
#include <sys/statvfs.h>

static constexpr size_t NodesPerBlock = 2048;
static constexpr size_t NameBlock = 64 * 1024;

Node *Arena::node() {
    if (nodeBlocks.empty() || nodesUsed == NodesPerBlock) {
        nodeBlocks.push_back(std::make_unique<Node[]>(NodesPerBlock));
        nodesUsed = 0;
    }
    return &nodeBlocks.back()[nodesUsed++];
}
DirInfo *Arena::dir() {
    return &dirs.emplace_back();
}
const char *Arena::name(std::string_view s) {
    const size_t need = s.size() + 1;
    if (nameUsed + need > nameSize) {
        nameSize = std::max(NameBlock, need);
        nameBlocks.push_back(std::make_unique_for_overwrite<char[]>(nameSize));
        nameUsed = 0;
    }
    char *p = nameBlocks.back().get() + nameUsed;
    memcpy(p, s.data(), s.size());
    p[s.size()] = 0;
    nameUsed += need;
    return p;
}
Arena *ArenaSet::add() {
    std::lock_guard g(lock);
    arenas.push_back(std::make_unique<Arena>());
    return arenas.back().get();
}

Tree::Tree() : arenas(std::make_shared<ArenaSet>()), own(arenas->add()) {}
Tree::~Tree() = default;

static Node *makePlace(Arena *a, const QByteArray &path) {
    Node *n = a->node();
    n->dir = a->dir();
    n->kind = Kind::Root;
    n->name = a->name({path.constData(), size_t(path.size())});
    n->dir->pending = 1;
    struct stat st;
    if (::stat(path.constData(), &st) == 0) {
        n->ino = st.st_ino;
        n->dev = uint32_t(st.st_dev);
        n->mode = st.st_mode;
        n->uid = st.st_uid;
        n->gid = st.st_gid;
        n->links = uint32_t(st.st_nlink);
        n->time = n->dir->ownTime = st.st_mtime;
    }
    return n;
}

std::vector<Node *> Tree::setPlaces(const std::vector<QByteArray> &paths) {
    std::vector<Node *> out;
    for (const QByteArray &p : paths)
        out.push_back(makePlace(own, p));
    adopt(out);
    return out;
}

void Tree::adopt(const std::vector<Node *> &out) {
    if (out.size() == 1) {
        rootNode = out.front();
        return;
    }
    rootNode = own->node();
    rootNode->kind = Kind::Places;
    rootNode->dir = own->dir();
    for (Node *n : out) {
        n->parent = rootNode;
        n->row = uint32_t(rootNode->dir->children.size());
        rootNode->dir->children.push_back(n);
        rootNode->dir->dirs++;
        rootNode->dir->pending++;
        rootNode->time = std::max(rootNode->time, n->time);
    }
}

std::vector<Node *> Tree::places() const {
    if (!rootNode)
        return {};
    if (rootNode->kind == Kind::Places)
        return rootNode->dir->children;
    return {rootNode};
}

void Tree::touch(Node *dir) {
    dir->dir->bySizeBasis = -1;
}

void Tree::addUp(Node *from, int64_t size, int64_t alloc, int64_t files, int64_t dirs) {
    for (Node *p = from; p; p = p->parent) {
        p->size += size;
        p->alloc += alloc;
        p->dir->files += uint64_t(files);
        p->dir->dirs += uint64_t(dirs);
        touch(p);
    }
}

void Tree::attach(Batch &b) {
    Node *d = b.dir;
    if (d->has(Gone))
        return;
    for (Node *c : b.children)
        if (c->parent == d) // (files in a group already have the group as parent)
            c->row = uint32_t(&c - b.children.data());
    d->dir->children = std::move(b.children);
    const uint32_t failed = b.error ? 1 : 0;
    if (b.error)
        d->flags |= ReadError;
    for (Node *p = d; p; p = p->parent) {
        p->size += b.size;
        p->alloc += b.alloc;
        p->time = std::max(p->time, b.time);
        p->dir->files += b.files;
        p->dir->dirs += b.dirs;
        p->dir->pending += b.toRead;
        p->dir->pending -= 1;
        p->dir->errors += failed;
        touch(p);
    }
    for (Node *n : b.linked)
        link(n);
}

void Tree::link(Node *n) {
    auto &v = hardLinks[{n->ino, n->dev}];
    if (!v.empty()) {
        n->flags |= LinkCopy;
        addUp(n->parent, -n->size, -n->alloc, 0, 0);
    }
    v.push_back(n);
}

void Tree::unlink(Node *n) {
    const auto it = hardLinks.find({n->ino, n->dev});
    if (it == hardLinks.end())
        return;
    auto &v = it->second;
    std::erase(v, n);
    if (v.empty()) {
        hardLinks.erase(it);
        return;
    }
    if (n->has(LinkCopy))
        return;
    // The counted name goes away: the next one carries the size from now on.
    Node *next = v.front();
    next->flags &= uint16_t(~LinkCopy);
    addUp(next->parent, next->size, next->alloc, 0, 0);
}

void Tree::walk(Node *n, const std::function<bool(Node *)> &f) {
    std::vector<Node *> todo{n};
    while (!todo.empty()) {
        Node *x = todo.back();
        todo.pop_back();
        if (!f(x) || !x->dir)
            continue;
        todo.insert(todo.end(), x->dir->children.rbegin(), x->dir->children.rend());
    }
}

// Flags a subtree as gone. Its hard links are settled first, while the parents still lead to the root.
void Tree::forget(Node *subtree) {
    std::vector<Node *> linked;
    walk(subtree, [&](Node *x) {
        x->flags |= Gone;
        if (x->links > 1 && x->isFileLike())
            linked.push_back(x);
        return true;
    });
    // Copies first, so a size never moves to a name that is about to go as well.
    std::stable_partition(linked.begin(), linked.end(), [](Node *x) { return x->has(LinkCopy); });
    for (Node *x : linked) {
        const bool counted = !x->has(LinkCopy);
        unlink(x);
        if (counted)
            x->flags |= LinkCopy, addUp(x->parent, -x->size, -x->alloc, 0, 0);
    }
}

void Tree::newestUp(Node *from) {
    for (Node *p = from; p; p = p->parent) {
        int64_t t = p->dir->ownTime;
        for (const Node *c : p->dir->children)
            t = std::max(t, c->time);
        p->time = t;
    }
}

void Tree::remove(Node *n) {
    if (n->has(Gone) || n == rootNode)
        return;
    const uint32_t pending = n->dir ? n->dir->pending : 0;
    const uint32_t errors = n->dir ? n->dir->errors : 0;
    forget(n);
    Node *p = n->parent;
    if (n->dir)
        addUp(p, -n->size, -n->alloc, -int64_t(n->dir->files), -int64_t(n->dir->dirs) - (n->kind == Kind::Group ? 0 : 1));
    else
        addUp(p, -weight(n, Basis::Apparent), -weight(n, Basis::Disk), n->isFileLike() ? -1 : 0, 0);
    for (Node *q = p; q; q = q->parent) {
        q->dir->pending -= pending;
        q->dir->errors -= errors;
    }
    std::erase(p->dir->children, n);
    // An emptied files group has nothing left to stand for.
    if (p->kind == Kind::Group && p->dir->children.empty()) {
        Node *folder = p->parent;
        p->flags |= Gone;
        std::erase(folder->dir->children, p);
        touch(folder);
        p = folder;
    }
    newestUp(p);
}

void Tree::clear(Node *d) {
    const auto kids = d->dir->children;
    const int64_t files = int64_t(d->dir->files), dirs = int64_t(d->dir->dirs);
    for (Node *c : kids)
        forget(c);
    const int64_t s = d->size, a = d->alloc;
    const uint32_t pending = d->dir->pending, errors = d->dir->errors;
    d->dir->children.clear();
    addUp(d, -s, -a, -files, -dirs);
    for (Node *q = d; q; q = q->parent) {
        q->dir->pending += 1 - pending;
        q->dir->errors -= errors;
    }
    d->flags &= uint16_t(~(ReadError | Unfinished | NotEntered));
    struct stat st;
    if (::lstat(path(d).constData(), &st) == 0) {
        d->dir->ownTime = st.st_mtime;
        d->mode = st.st_mode;
        d->uid = st.st_uid;
        d->gid = st.st_gid;
    }
    newestUp(d);
}

void Tree::add(Node *parentDir, Node *child) {
    Node *to = parentDir;
    if (grouping && child->isFileLike())
        for (Node *c : parentDir->dir->children)
            if (c->kind == Kind::Group)
                to = c;
    child->parent = to;
    to->dir->children.push_back(child);
    if (child->dir) {
        addUp(to, child->size, child->alloc, int64_t(child->dir->files), int64_t(child->dir->dirs) + 1);
        for (Node *q = to; q; q = q->parent)
            q->dir->pending += child->dir->pending;
    } else {
        addUp(to, child->size, child->alloc, child->isFileLike() ? 1 : 0, 0);
        if (child->links > 1 && child->isFileLike())
            link(child);
    }
    for (Node *q = to; q; q = q->parent)
        q->time = std::max(q->time, child->time);
}

void Tree::setFile(Node *n, int64_t size, int64_t alloc, int64_t time) {
    if (!n->has(LinkCopy))
        addUp(n->parent, size - n->size, alloc - n->alloc, 0, 0);
    n->size = size;
    n->alloc = alloc;
    n->time = time;
    newestUp(n->parent);
}

void Tree::markUnfinished() {
    if (!rootNode)
        return;
    walk(rootNode, [](Node *n) {
        if (!n->dir || !n->dir->pending)
            return false;
        uint32_t below = 0;
        for (const Node *c : n->dir->children)
            if (c->dir)
                below += c->dir->pending;
        if (n->dir->pending > below && n->isFolder())
            n->flags |= Unfinished;
        return true;
    });
    walk(rootNode, [](Node *n) {
        if (!n->dir || !n->dir->pending)
            return false;
        n->dir->pending = 0;
        return true;
    });
}

void Tree::finish(bool space) {
    if (!rootNode)
        return;
    settleLinks();
    updateSpace(space);
    countExtensions();
}

void Tree::finishLoaded() {
    settleLinks();
    countExtensions();
}

void Tree::settleLinks() {
    // Which name of a file came first depended on thread timing. Let the first in path order count, so that two scans
    // of the same place give the same result.
    for (auto &[key, v] : hardLinks) {
        if (v.size() < 2)
            continue;
        std::vector<std::pair<QByteArray, Node *>> named;
        named.reserve(v.size());
        for (Node *n : v)
            named.emplace_back(path(n), n);
        std::sort(named.begin(), named.end());
        Node *counted = nullptr;
        for (Node *n : v)
            if (!n->has(LinkCopy))
                counted = n;
        Node *first = named.front().second;
        for (size_t i = 0; i < v.size(); ++i)
            v[i] = named[i].second;
        if (counted && counted != first) {
            counted->flags |= LinkCopy;
            addUp(counted->parent, -counted->size, -counted->alloc, 0, 0);
            first->flags &= uint16_t(~LinkCopy);
            addUp(first->parent, first->size, first->alloc, 0, 0);
        }
    }
}

void Tree::updateSpace(bool show) {
    for (Node *place : places()) {
        const auto kids = place->dir->children;
        for (Node *c : kids)
            if (c->kind == Kind::Free || c->kind == Kind::Unknown)
                remove(c);
        if (!show || !place->has(MountPoint))
            continue;
        struct statvfs v;
        if (::statvfs(place->name, &v) != 0 || !v.f_blocks)
            continue;
        const int64_t unit = int64_t(v.f_frsize ? v.f_frsize : v.f_bsize);
        const int64_t free = int64_t(v.f_bfree) * unit;
        const int64_t used = int64_t(v.f_blocks - v.f_bfree) * unit;
        const int64_t unknown = used - place->alloc;
        const auto put = [&](Kind k, int64_t bytes) {
            Node *n = own->node();
            n->kind = k;
            n->size = n->alloc = bytes;
            add(place, n);
        };
        put(Kind::Free, free);
        if (unknown > 0)
            put(Kind::Unknown, unknown);
    }
}

static QString extensionOf(const char *name) {
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || !dot[1] || strlen(dot) > 24)
        return {};
    for (const char *p = dot + 1; *p; ++p)
        if (uchar(*p) <= ' ')
            return {};
    return QString::fromUtf8(dot).toLower();
}

void Tree::countExtensions() {
    exts.clear();
    if (!rootNode)
        return;
    QHash<QByteArray, uint32_t> byRaw; // as written in the name, so most files need no conversion
    QHash<QString, uint32_t> byName;
    walk(rootNode, [&](Node *n) {
        if (!n->isFileLike())
            return true;
        const char *dot = strrchr(n->name, '.');
        const QByteArray raw = !dot || dot == n->name ? QByteArray() : QByteArray::fromRawData(dot, qsizetype(strlen(dot)));
        auto it = byRaw.constFind(raw);
        if (it == byRaw.constEnd()) {
            const QString e = extensionOf(n->name);
            auto known = byName.constFind(e);
            if (known == byName.constEnd()) {
                known = byName.insert(e, uint32_t(exts.size()));
                exts.push_back({e});
            }
            it = byRaw.insert(QByteArray(raw.constData(), raw.size()), *known);
        }
        n->ext = *it;
        Extension &x = exts[n->ext];
        x.size += weight(n, Basis::Apparent);
        x.alloc += weight(n, Basis::Disk);
        x.files++;
        return true;
    });
}

void Tree::setGrouping(bool on) {
    if (grouping == on)
        return;
    grouping = on;
    if (!rootNode)
        return;
    std::vector<Node *> folders;
    walk(rootNode, [&](Node *n) {
        if (n->isFolder())
            folders.push_back(n);
        return n->dir != nullptr;
    });
    for (Node *d : folders) {
        auto &kids = d->dir->children;
        touch(d);
        if (!on) {
            const auto g = std::find_if(kids.begin(), kids.end(), [](Node *c) { return c->kind == Kind::Group; });
            if (g == kids.end())
                continue;
            Node *group = *g;
            kids.erase(g);
            for (Node *f : group->dir->children)
                f->parent = d;
            kids.insert(kids.end(), group->dir->children.begin(), group->dir->children.end());
            group->dir->children.clear();
            group->flags |= Gone;
            continue;
        }
        const auto files = std::count_if(kids.begin(), kids.end(), [](Node *c) { return c->isFileLike(); });
        const auto dirs = std::count_if(kids.begin(), kids.end(), [](Node *c) { return c->isFolder(); });
        if (files < 2 || !dirs)
            continue;
        Node *group = own->node();
        group->kind = Kind::Group;
        group->dir = own->dir();
        group->parent = d;
        std::vector<Node *> rest;
        for (Node *c : kids) {
            if (!c->isFileLike()) {
                rest.push_back(c);
                continue;
            }
            c->parent = group;
            group->dir->children.push_back(c);
            group->size += weight(c, Basis::Apparent);
            group->alloc += weight(c, Basis::Disk);
            group->time = std::max(group->time, c->time);
            group->dir->files++;
        }
        rest.push_back(group);
        kids = std::move(rest);
    }
}

const std::vector<Node *> &Tree::largestFirst(Node *dir, Basis b) {
    DirInfo &d = *dir->dir;
    if (d.bySizeBasis != int8_t(b)) {
        d.bySize.clear();
        for (Node *c : d.children)
            if (weight(c, b) > 0)
                d.bySize.push_back(c);
        std::sort(d.bySize.begin(), d.bySize.end(), [b](const Node *x, const Node *y) {
            const int64_t wx = weight(x, b), wy = weight(y, b);
            return wx != wy ? wx > wy : strcmp(x->name, y->name) < 0;
        });
        d.bySizeBasis = int8_t(b);
    }
    return d.bySize;
}

std::vector<Node *> Tree::otherNames(const Node *n) const {
    const auto it = hardLinks.find({n->ino, n->dev});
    if (it == hardLinks.end())
        return {};
    std::vector<Node *> v = it->second;
    std::erase(v, n);
    return v;
}

QByteArray Tree::path(const Node *n) {
    if (n->kind == Kind::Group || n->kind == Kind::Free || n->kind == Kind::Unknown)
        n = n->parent;
    size_t len = 0;
    int depth = 0;
    const Node *chain[4200];
    for (; n && n->kind != Kind::Places && depth < 4200; n = n->parent) {
        if (n->kind == Kind::Group)
            continue;
        chain[depth++] = n;
        len += strlen(n->name) + 1;
        if (n->kind == Kind::Root)
            break;
    }
    QByteArray out;
    out.reserve(qsizetype(len));
    while (depth--) {
        if (!out.isEmpty() && !out.endsWith('/'))
            out += '/';
        out += chain[depth]->name;
    }
    return out;
}

bool Tree::isInside(const Node *n, const Node *ancestor) {
    for (; n; n = n->parent)
        if (n == ancestor)
            return true;
    return false;
}

Node *Tree::folderOf(Node *n) {
    Node *p = n->parent;
    if (p && p->kind == Kind::Group)
        p = p->parent;
    return p;
}

Node *Tree::find(const QByteArray &wanted) const {
    for (Node *place : places()) {
        const QByteArray base(place->name);
        if (wanted == base)
            return place;
        const QByteArray prefix = base.endsWith('/') ? base : base + '/';
        if (!wanted.startsWith(prefix))
            continue;
        Node *at = place;
        for (const QByteArray &part : wanted.mid(prefix.size()).split('/')) {
            if (part.isEmpty())
                continue;
            Node *next = nullptr;
            if (at->dir)
                for (Node *c : at->dir->children) {
                    if (c->kind == Kind::Group) {
                        for (Node *f : c->dir->children)
                            if (part == f->name)
                                next = f;
                    } else if (part == c->name && c->isReal()) {
                        next = c;
                    }
                    if (next)
                        break;
                }
            if (!next)
                return nullptr;
            at = next;
        }
        return at;
    }
    return nullptr;
}
