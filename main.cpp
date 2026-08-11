#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <iostream>
#include <string>

namespace {

constexpr int kMaxKeys = 48;
constexpr const char *kDatabaseName = "file_storage.db";

#pragma pack(push, 1)
struct Key {
  char index[65]{};
  std::int32_t value = 0;
  std::uint8_t active = 1;
};

struct LeafData {
  Key keys[kMaxKeys];
};

struct InternalData {
  Key keys[kMaxKeys];
  std::uint64_t children[kMaxKeys + 1];
};

struct Node {
  std::uint8_t leaf = 1;
  std::uint16_t count = 0;
  std::uint64_t parent = 0;
  std::uint64_t next = 0;
  union {
    LeafData leaf_data;
    InternalData internal_data;
  } data{};
};

struct Header {
  char magic[8];
  std::uint64_t root;
  std::uint64_t node_count;
};
#pragma pack(pop)

int compareKey(const Key &left, const Key &right) {
  const int index_comparison = std::strcmp(left.index, right.index);
  if (index_comparison != 0) return index_comparison;
  if (left.value < right.value) return -1;
  if (left.value > right.value) return 1;
  return 0;
}

Key makeKey(const std::string &index, int value) {
  Key key{};
  std::memcpy(key.index, index.c_str(), index.size() + 1);
  key.value = value;
  key.active = 1;
  return key;
}

class FileMap {
 public:
  FileMap() { open(); }
  ~FileMap() {
    writeHeader();
    if (file_ != nullptr) std::fclose(file_);
  }

  void insert(const std::string &index, int value) {
    const Key key = makeKey(index, value);
    const std::uint64_t leaf_offset = findLeaf(key);
    Node leaf = readNode(leaf_offset);

    int position = lowerBound(leaf.data.leaf_data.keys, leaf.count, key);
    if (position < leaf.count &&
        compareKey(leaf.data.leaf_data.keys[position], key) == 0) {
      if (!leaf.data.leaf_data.keys[position].active) {
        leaf.data.leaf_data.keys[position].active = 1;
        writeNode(leaf_offset, leaf);
      }
      return;
    }

    if (leaf.count < kMaxKeys) {
      for (int i = leaf.count; i > position; --i) {
        leaf.data.leaf_data.keys[i] = leaf.data.leaf_data.keys[i - 1];
      }
      leaf.data.leaf_data.keys[position] = key;
      ++leaf.count;
      writeNode(leaf_offset, leaf);
      return;
    }

    Key temporary[kMaxKeys + 1];
    for (int i = 0, source = 0; i <= kMaxKeys; ++i) {
      if (i == position) {
        temporary[i] = key;
      } else {
        temporary[i] = leaf.data.leaf_data.keys[source++];
      }
    }

    constexpr int left_count = (kMaxKeys + 1) / 2;
    Node right{};
    right.leaf = 1;
    right.parent = leaf.parent;
    right.next = leaf.next;
    right.count = kMaxKeys + 1 - left_count;
    leaf.count = left_count;
    for (int i = 0; i < leaf.count; ++i) {
      leaf.data.leaf_data.keys[i] = temporary[i];
    }
    for (int i = 0; i < right.count; ++i) {
      right.data.leaf_data.keys[i] = temporary[left_count + i];
    }

    const std::uint64_t right_offset = allocateNode(right);
    leaf.next = right_offset;
    writeNode(leaf_offset, leaf);
    insertIntoParent(leaf_offset, right.data.leaf_data.keys[0], right_offset);
  }

  void erase(const std::string &index, int value) {
    const Key key = makeKey(index, value);
    const std::uint64_t leaf_offset = findLeaf(key);
    Node leaf = readNode(leaf_offset);
    const int position = lowerBound(leaf.data.leaf_data.keys, leaf.count, key);
    if (position < leaf.count &&
        compareKey(leaf.data.leaf_data.keys[position], key) == 0 &&
        leaf.data.leaf_data.keys[position].active) {
      leaf.data.leaf_data.keys[position].active = 0;
      writeNode(leaf_offset, leaf);
    }
  }

  void find(const std::string &index) {
    const Key first = makeKey(index, 0);
    std::uint64_t offset = findLeaf(first);
    bool printed = false;

    while (offset != 0) {
      const Node leaf = readNode(offset);
      int position = lowerBound(leaf.data.leaf_data.keys, leaf.count, first);
      for (; position < leaf.count; ++position) {
        const Key &key = leaf.data.leaf_data.keys[position];
        const int comparison = std::strcmp(key.index, index.c_str());
        if (comparison > 0) {
          finishFind(printed);
          return;
        }
        if (comparison == 0 && key.active) {
          if (printed) std::cout << ' ';
          std::cout << key.value;
          printed = true;
        }
      }
      offset = leaf.next;
    }
    finishFind(printed);
  }

 private:
  std::FILE *file_ = nullptr;
  Header header_{};

  static int lowerBound(const Key *keys, int count, const Key &key) {
    int left = 0;
    int right = count;
    while (left < right) {
      const int middle = left + (right - left) / 2;
      if (compareKey(keys[middle], key) < 0) {
        left = middle + 1;
      } else {
        right = middle;
      }
    }
    return left;
  }

  static void finishFind(bool printed) {
    if (!printed) std::cout << "null";
    std::cout << '\n';
  }

  void open() {
    file_ = std::fopen(kDatabaseName, "r+b");
    if (file_ != nullptr) {
      if (std::fread(&header_, sizeof(header_), 1, file_) == 1 &&
          std::memcmp(header_.magic, "FMAPv1", 7) == 0) {
        return;
      }
      std::fclose(file_);
    }

    file_ = std::fopen(kDatabaseName, "w+b");
    if (file_ == nullptr) {
      std::perror("file_storage.db");
      std::exit(1);
    }
    std::memcpy(header_.magic, "FMAPv1", 7);
    header_.node_count = 0;
    header_.root = allocateNode(Node{});
    writeHeader();
  }

  std::uint64_t nodeOffset(std::uint64_t number) const {
    return sizeof(Header) + number * sizeof(Node);
  }

  Node readNode(std::uint64_t offset) {
    Node node{};
    std::fseek(file_, static_cast<long>(offset), SEEK_SET);
    if (std::fread(&node, sizeof(node), 1, file_) != 1) {
      std::cerr << "Failed to read database\n";
      std::exit(1);
    }
    return node;
  }

  void writeNode(std::uint64_t offset, const Node &node) {
    std::fseek(file_, static_cast<long>(offset), SEEK_SET);
    if (std::fwrite(&node, sizeof(node), 1, file_) != 1) {
      std::cerr << "Failed to write database\n";
      std::exit(1);
    }
  }

  std::uint64_t allocateNode(const Node &node) {
    const std::uint64_t offset = nodeOffset(header_.node_count++);
    writeNode(offset, node);
    return offset;
  }

  void writeHeader() {
    if (file_ == nullptr) return;
    std::fseek(file_, 0, SEEK_SET);
    std::fwrite(&header_, sizeof(header_), 1, file_);
    std::fflush(file_);
  }

  std::uint64_t findLeaf(const Key &key) {
    std::uint64_t offset = header_.root;
    while (true) {
      const Node node = readNode(offset);
      if (node.leaf) return offset;
      int child = 0;
      while (child < node.count &&
             compareKey(key, node.data.internal_data.keys[child]) >= 0) {
        ++child;
      }
      offset = node.data.internal_data.children[child];
    }
  }

  void setParent(std::uint64_t child_offset, std::uint64_t parent_offset) {
    Node child = readNode(child_offset);
    child.parent = parent_offset;
    writeNode(child_offset, child);
  }

  void insertIntoParent(std::uint64_t left_offset, const Key &separator,
                        std::uint64_t right_offset) {
    Node left = readNode(left_offset);
    if (left.parent == 0) {
      Node root{};
      root.leaf = 0;
      root.count = 1;
      root.data.internal_data.keys[0] = separator;
      root.data.internal_data.children[0] = left_offset;
      root.data.internal_data.children[1] = right_offset;
      const std::uint64_t root_offset = allocateNode(root);
      left.parent = root_offset;
      writeNode(left_offset, left);
      setParent(right_offset, root_offset);
      header_.root = root_offset;
      writeHeader();
      return;
    }

    const std::uint64_t parent_offset = left.parent;
    Node parent = readNode(parent_offset);
    int child_position = 0;
    while (child_position <= parent.count &&
           parent.data.internal_data.children[child_position] != left_offset) {
      ++child_position;
    }

    if (parent.count < kMaxKeys) {
      for (int i = parent.count; i > child_position; --i) {
        parent.data.internal_data.keys[i] =
            parent.data.internal_data.keys[i - 1];
      }
      for (int i = parent.count + 1; i > child_position + 1; --i) {
        parent.data.internal_data.children[i] =
            parent.data.internal_data.children[i - 1];
      }
      parent.data.internal_data.keys[child_position] = separator;
      parent.data.internal_data.children[child_position + 1] = right_offset;
      ++parent.count;
      writeNode(parent_offset, parent);
      setParent(right_offset, parent_offset);
      return;
    }

    Key keys[kMaxKeys + 1];
    std::uint64_t children[kMaxKeys + 2];
    for (int i = 0; i < child_position; ++i) {
      keys[i] = parent.data.internal_data.keys[i];
    }
    keys[child_position] = separator;
    for (int i = child_position; i < kMaxKeys; ++i) {
      keys[i + 1] = parent.data.internal_data.keys[i];
    }
    for (int i = 0; i <= child_position; ++i) {
      children[i] = parent.data.internal_data.children[i];
    }
    children[child_position + 1] = right_offset;
    for (int i = child_position + 1; i <= kMaxKeys; ++i) {
      children[i + 1] = parent.data.internal_data.children[i];
    }

    constexpr int promoted_position = (kMaxKeys + 1) / 2;
    const Key promoted = keys[promoted_position];
    parent.count = promoted_position;
    for (int i = 0; i < parent.count; ++i) {
      parent.data.internal_data.keys[i] = keys[i];
    }
    for (int i = 0; i <= parent.count; ++i) {
      parent.data.internal_data.children[i] = children[i];
    }

    Node new_right{};
    new_right.leaf = 0;
    new_right.parent = parent.parent;
    new_right.count = kMaxKeys - promoted_position;
    for (int i = 0; i < new_right.count; ++i) {
      new_right.data.internal_data.keys[i] = keys[promoted_position + 1 + i];
    }
    for (int i = 0; i <= new_right.count; ++i) {
      new_right.data.internal_data.children[i] =
          children[promoted_position + 1 + i];
    }

    const std::uint64_t new_right_offset = allocateNode(new_right);
    writeNode(parent_offset, parent);
    for (int i = 0; i <= parent.count; ++i) {
      setParent(parent.data.internal_data.children[i], parent_offset);
    }
    for (int i = 0; i <= new_right.count; ++i) {
      setParent(new_right.data.internal_data.children[i], new_right_offset);
    }
    insertIntoParent(parent_offset, promoted, new_right_offset);
  }
};

}  // namespace

int main() {
  std::ios::sync_with_stdio(false);
  std::cin.tie(nullptr);

  FileMap database;
  int command_count;
  if (!(std::cin >> command_count)) return 0;
  while (command_count-- > 0) {
    std::string command;
    std::string index;
    std::cin >> command >> index;
    if (command == "find") {
      database.find(index);
    } else {
      int value;
      std::cin >> value;
      if (command == "insert") {
        database.insert(index, value);
      } else {
        database.erase(index, value);
      }
    }
  }
  return 0;
}
