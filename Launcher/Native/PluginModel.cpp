#include "PluginModel.h"
#include <algorithm>

namespace qb {
std::wstring Field(const Json& item, const char* key) {
    auto it = item.find(key);
    return it != item.end() && it->is_string() ? Wide(it->get_ref<const std::string&>()) : std::wstring();
}
Names ReadNames(const Json& item, const char* key) {
    Names names;
    if (item.contains(key)) for (const auto& value : item.at(key)) if (value.is_string()) names.insert(Wide(value.get_ref<const std::string&>()));
    return names;
}
std::vector<std::string> SaveNames(const Names& names) {
    std::vector<std::string> values;
    values.reserve(names.size());
    for (const auto& name : names) values.push_back(Utf8(name));
    return values;
}
void Catalog::Load(const Json& list) {
    items.clear();
    ids.clear();
    moduleNames.clear();
    items.reserve(list.size());
    for (const auto& entry : list) {
        Plugin plugin{Field(entry,"Name"), Field(entry,"FriendlyName"), Field(entry,"Description"), Field(entry,"Category"),
            Field(entry,"LockReason"), Field(entry,"Source") == L"Engine", entry.value("Enabled",false), {}, {}, {}};
        for (const auto& mod : entry.at("Modules")) {
            Module module{Field(mod,"Name"), Field(mod,"Type"), Field(mod,"LoadingPhase"), Field(mod,"LockReason")};
            if (module.lock.empty() && !Field(mod,"ConfigReference").empty()) module.lock = L"工程配置引用：" + Field(mod,"ConfigReference");
            moduleNames.insert(module.name);
            plugin.modules.push_back(std::move(module));
        }
        ids.emplace(plugin.name, int(items.size()));
        items.push_back(std::move(plugin));
    }
    for (size_t i = 0; i < items.size(); ++i) {
        auto& plugin = items[i];
        for (const auto& edge : list[i].at("Links")) {
            std::wstring target = Field(edge,"Name");
            auto it = ids.find(target);
            Link link{it == ids.end() ? -1 : it->second, target, Field(edge,"Kind"), edge.value("Active",false)};
            if (link.id >= 0) items[link.id].users.push_back({int(i), plugin.name, link.kind, link.active});
            plugin.uses.push_back(std::move(link));
        }
    }
}
ChangeSet Catalog::Plan(int root, bool enable, const Names& disabled) const {
    ChangeSet result;
    std::vector<int> previous(items.size(), -1), queue{root};
    previous[root] = root;
    // 只沿生效方向遍历；共享前置插件和循环引用不会把无关的兄弟节点卷进变更。
    for (size_t cursor = 0; cursor < queue.size(); ++cursor) {
        const int id = queue[cursor];
        for (const auto& edge : enable ? items[id].uses : items[id].users) {
            if (!edge.active || edge.id < 0 || previous[edge.id] >= 0 || !items[edge.id].enabled) continue;
            previous[edge.id] = id;
            queue.push_back(edge.id);
        }
    }
    for (int id : queue) {
        const auto& plugin = items[id];
        if (bool(disabled.count(plugin.name)) != enable) continue;
        std::vector<int> route;
        for (int vertex = id; ; vertex = previous[vertex]) {
            route.push_back(vertex);
            if (vertex == root) break;
        }
        if (enable) std::reverse(route.begin(), route.end());
        std::wstring path;
        for (int vertex : route) {
            if (!path.empty()) path += L" → ";
            path += items[vertex].name;
        }
        if (!enable && !plugin.lock.empty() && result.blocked.empty()) result.blocked = path + L"\r\n\r\n" + plugin.lock;
        result.changes.push_back({id, std::move(path)});
    }
    return result;
}
}
