#include "common/steam_vdf.h"

#include <algorithm>
#include <utility>

namespace {

constexpr int kDeepest = 32;

size_t NumberSize(uint8_t type) {
    switch (type) {
        case vdf::kInt32:
        case vdf::kFloat:
        case vdf::kPointer:
        case vdf::kColor: return 4;
        case vdf::kUint64:
        case vdf::kInt64: return 8;
        default: return 0;
    }
}

bool ReadText(const std::string& d, size_t& at, std::string& out) {
    size_t end = d.find('\0', at);
    if (end == d.npos) return false;
    out = d.substr(at, end - at);
    at = end + 1;
    return true;
}

bool ReadMap(const std::string& d, size_t& at, vdf::Node& map, int depth) {
    if (depth > kDeepest) return false;
    while (at < d.size()) {
        vdf::Node n;
        n.type = uint8_t(d[at++]);
        if (n.type == vdf::kEnd) return true;
        if (!ReadText(d, at, n.key)) return false;
        if (n.type == vdf::kMap) {
            if (!ReadMap(d, at, n, depth + 1)) return false;
        } else if (n.type == vdf::kString) {
            if (!ReadText(d, at, n.value)) return false;
        } else {
            size_t size = NumberSize(n.type);
            if (!size || size > d.size() - at) return false;
            n.value = d.substr(at, size);
            at += size;
        }
        map.nodes.push_back(std::move(n));
    }
    return false;
}

void WriteMap(const vdf::Node& map, std::string& out) {
    for (const vdf::Node& n : map.nodes) {
        out += char(n.type);
        out += n.key + '\0';
        if (n.type == vdf::kMap) WriteMap(n, out);
        else if (n.type == vdf::kString) out += n.value + '\0';
        else out += n.value;
    }
    out += char(vdf::kEnd);
}

std::string Lower(std::string s) {
    for (char& c : s)
        if (c >= 'A' && c <= 'Z') c = char(c + 32);
    return s;
}

std::string Number(uint32_t v) {
    std::string s;
    for (int i = 0; i < 4; i++) s += char(v >> (8 * i));
    return s;
}

uint32_t Crc32(const std::string& text) {
    uint32_t crc = 0xFFFFFFFFu;
    for (char c : text) {
        crc ^= uint8_t(c);
        for (int bit = 0; bit < 8; bit++) crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

// the entry's, added when it has none
vdf::Node& Field(vdf::Node& entry, uint8_t type, const char* key, const std::string& value) {
    vdf::Node* n = entry.Find(key);
    if (!n || n->type != type) {
        if (n) entry.nodes.erase(entry.nodes.begin() + (n - entry.nodes.data()));
        entry.nodes.push_back({type, key, value, {}});
        n = &entry.nodes.back();
    }
    return *n;
}

}  // namespace

vdf::Node* vdf::Node::Find(const char* name) {
    auto it = std::find_if(nodes.begin(), nodes.end(), [&](const Node& n) { return Lower(n.key) == Lower(name); });
    return it == nodes.end() ? nullptr : &*it;
}

bool vdf::Read(const std::string& bytes, Node& root) {
    size_t at = 0;
    root = {};
    return ReadMap(bytes, at, root, 0);
}

std::string vdf::Write(const Node& root) {
    std::string out;
    WriteMap(root, out);
    return out;
}

uint32_t vdf::AddShortcut(Node& root, const std::string& name, const std::string& exe, const std::string& folder) {
    Node& list = Field(root, kMap, "shortcuts", {});
    auto it = std::find_if(list.nodes.begin(), list.nodes.end(), [&](Node& n) {
        Node* e = n.type == kMap ? n.Find("Exe") : nullptr;
        return e && e->type == kString && Lower(e->value) == Lower(exe);  // Windows' paths have no case
    });
    if (it == list.nodes.end()) {
        list.nodes.push_back({kMap, std::to_string(list.nodes.size()), {}, {}});
        it = list.nodes.end() - 1;
    }
    Node& entry = *it;
    const std::string zero = Number(0), one = Number(1);
    std::string named = entry.Find("AppName") ? entry.Find("AppName")->value : name;
    std::string id = Field(entry, kInt32, "appid", Number(Crc32(exe + named) | 0x80000000u)).value;
    Field(entry, kString, "AppName", named);
    Field(entry, kString, "Exe", exe);
    Field(entry, kString, "StartDir", folder).value = folder;
    Field(entry, kString, "icon", exe.substr(1, exe.size() - 2));
    Field(entry, kString, "ShortcutPath", {});
    Field(entry, kString, "LaunchOptions", {});
    Field(entry, kInt32, "IsHidden", zero);
    Field(entry, kInt32, "AllowDesktopConfig", one);
    Field(entry, kInt32, "AllowOverlay", one);
    Field(entry, kInt32, "OpenVR", zero);
    Field(entry, kInt32, "Devkit", zero);
    Field(entry, kString, "DevkitGameID", {});
    Field(entry, kInt32, "DevkitOverrideAppID", zero);
    Field(entry, kInt32, "LastPlayTime", zero);
    Field(entry, kString, "FlatpakAppID", {});
    Field(entry, kMap, "tags", {});
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) v |= uint32_t(uint8_t(id[size_t(i)])) << (8 * i);
    return v;
}
