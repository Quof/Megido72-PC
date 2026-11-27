#pragma once
// Read-only access to the user's APK files (zip): asset index with exact data offsets (the engine reads
// stored assets straight out of the APK, like Android), inflate for compressed entries, and the
// signing certificate (for PackageManager signature queries).
#include <cstdint>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace m72::apk {

struct Entry {
    std::string apk_path;        // host path of the containing APK
    std::uint64_t data_offset = 0;
    std::uint64_t size = 0;      // uncompressed
    std::uint64_t comp_size = 0;
    std::uint16_t method = 0;    // 0 stored, 8 deflate
    bool stored() const { return method == 0; }
};

class Zip {
public:
    bool open(const std::string& path);
    const std::unordered_map<std::string, Entry>& entries() const { return entries_; }
    std::vector<std::uint8_t> read(const std::string& name) const;
    const std::string& path() const { return path_; }

private:
    std::string path_;
    std::unordered_map<std::string, Entry> entries_;
};

std::vector<std::uint8_t> read_entry(const Entry& e);

// All assets/ of the base APK + asset packs, keyed by name relative to assets/.
class AssetIndex {
public:
    bool add_apk(const std::string& path);
    const Entry* find(const std::string& name) const;
    std::vector<std::uint8_t> read(const std::string& name) const;
    std::size_t size() const { return assets_.size(); }

private:
    std::unordered_map<std::string, Entry> assets_;
};

AssetIndex& assets();

// DER of the first signing certificate in META-INF/*.RSA|*.DSA|*.EC (PKCS#7 SignedData).
std::vector<std::uint8_t> signing_certificate(const std::string& apk_path);

}  // namespace m72::apk
