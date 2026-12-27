#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Steam's binary VDF files, and the shortcut of a non-Steam game in its list of them.
namespace vdf {
enum Type : uint8_t {
    kMap = 0,
    kString = 1,
    kInt32 = 2,
    kFloat = 3,
    kPointer = 4,
    kColor = 6,
    kUint64 = 7,
    kEnd = 8,
    kInt64 = 10,
};
struct Node {
    uint8_t type = kMap;
    std::string key;
    std::string value;        // a string's text, or a number's bytes as stored
    std::vector<Node> nodes;  // a map's
    Node* Find(const char* name);  // in any case, as Steam's versions differ
};
bool Read(const std::string& bytes, Node& root);
std::string Write(const Node& root);

// Adds the game, or brings this program's entry up to date and keeps what the player changed in Steam (its name, launch
// options, play time). exe and folder are in quotes, as Steam has them. The app ID comes back.
uint32_t AddShortcut(Node& root, const std::string& name, const std::string& exe, const std::string& folder);
}
