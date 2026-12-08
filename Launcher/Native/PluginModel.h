#pragma once
#include "Runtime.h"
#include <map>
#include <set>
#include <vector>

namespace qb {
struct NameLess {
    bool operator()(const std::wstring& a, const std::wstring& b) const {
        return CompareStringOrdinal(a.data(), int(a.size()), b.data(), int(b.size()), TRUE) == CSTR_LESS_THAN;
    }
};
using Names = std::set<std::wstring, NameLess>;
std::wstring Field(const Json& item, const char* key);
Names ReadNames(const Json& item, const char* key);
std::vector<std::string> SaveNames(const Names& names);

struct Module {
    std::wstring name, type, phase, lock;
};
struct Link {
    int id;
    std::wstring name, kind;
    bool active;
};
struct Plugin {
    std::wstring name, friendly, description, category, lock;
    bool engine, enabled;
    std::vector<Module> modules;
    std::vector<Link> uses, users;
};
struct Change {
    int id;
    std::wstring path;
};
struct ChangeSet {
    std::vector<Change> changes;
    std::wstring blocked;
};
struct Catalog {
    std::vector<Plugin> items;
    std::map<std::wstring, int, NameLess> ids;
    Names moduleNames;
    void Load(const Json& list);
    ChangeSet Plan(int root, bool enable, const Names& disabled) const;
};
}
