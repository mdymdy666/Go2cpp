// KV 示例：打开/写入/读取/遍历/删除（纯本地，无网络依赖）。
#include "go2cpp/storage/kv.hpp"

#include <cstdio>
#include <filesystem>
#include <string>

int main() {
    const std::string path = "/tmp/go2cpp_kv_demo";
    std::error_code ec;
    std::filesystem::remove_all(path, ec);

    auto db = go2cpp::storage::KV::Open(path);
    if (!db) {
        std::fprintf(stderr, "KV::Open failed (check path/permissions)\n");
        return 1;
    }

    db->Put("hello", "world");
    db->Put("lang", "cpp");
    std::string value;
    if (db->Get("hello", &value)) {
        std::printf("get hello = %s\n", value.c_str());
    }

    auto it = db->NewIterator();
    for (it->SeekToFirst(); it->Valid(); it->Next()) {
        std::printf("iter %.*s -> %.*s\n",
                    static_cast<int>(it->key().size()), it->key().data(),
                    static_cast<int>(it->value().size()), it->value().data());
    }

    db->Delete("lang");
    std::printf("lang exists after delete = %d\n",
                db->Get("lang", &value) ? 1 : 0);
    return 0;
}
