#include "crypto/stpenc.h"

#include <gtest/gtest.h>

#include <filesystem>
#include <fstream>
#include <string>

namespace mp::crypto {
namespace {

constexpr std::uint32_t kChunk = 4096;  // 用最小的块，几 KB 的数据就能覆盖跨块读取

// 每个用例一个临时文件夹，结束时删掉
class StpencTest : public ::testing::Test {
protected:
    void SetUp() override {
        dir_ = std::filesystem::temp_directory_path() /
               ("stpenc_test_" + std::to_string(::testing::UnitTest::GetInstance()->random_seed()) + "_" +
                ::testing::UnitTest::GetInstance()->current_test_info()->name());
        std::filesystem::remove_all(dir_);
        std::filesystem::create_directories(dir_);
    }
    void TearDown() override {
        std::error_code ec;
        std::filesystem::remove_all(dir_, ec);
    }

    std::filesystem::path write_plain(const std::string& name, const Bytes& data) const {
        const std::filesystem::path path = dir_ / name;
        std::ofstream out(path, std::ios::binary);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
        return path;
    }

    // 内容是可辨认的伪随机字节：读错位置一定对不上
    static Bytes pattern(std::size_t size) {
        Bytes data(size);
        std::uint32_t x = 2463534242u;
        for (auto& b : data) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            b = static_cast<std::uint8_t>(x);
        }
        return data;
    }

    EncryptOptions options() const {
        EncryptOptions o;
        o.file_key = key_;
        o.file_id = "Fid_0123-abcdEFGH";
        o.owner_wrapped_key = Bytes(60, 0x77);
        const std::string meta = R"({"name":"演示视频.mp4"})";
        o.meta.assign(meta.begin(), meta.end());
        o.chunk_size = kChunk;
        return o;
    }

    std::filesystem::path encrypt(const Bytes& data, const std::string& name = "out.stpenc") {
        const std::filesystem::path input = write_plain("plain.bin", data);
        const std::filesystem::path output = dir_ / name;
        EXPECT_EQ(encrypt_file(input, output, options()), TransformResult::Done);
        return output;
    }

    static Bytes read_file(const std::filesystem::path& path) {
        std::ifstream in(path, std::ios::binary);
        return Bytes(std::istreambuf_iterator<char>(in), {});
    }
    static void write_file(const std::filesystem::path& path, const Bytes& data) {
        std::ofstream out(path, std::ios::binary | std::ios::trunc);
        out.write(reinterpret_cast<const char*>(data.data()), static_cast<std::streamsize>(data.size()));
    }

    std::filesystem::path dir_;
    Key256 key_ = random_key();
};

TEST_F(StpencTest, RoundTripsAllSizes) {
    // 空文件、不满一块、正好一块、多一个字节、好几块带零头
    for (const std::size_t size : {std::size_t{0}, std::size_t{1}, std::size_t{kChunk - 1}, std::size_t{kChunk},
                                   std::size_t{kChunk + 1}, std::size_t{3 * kChunk + 5}}) {
        const Bytes data = pattern(size);
        const std::filesystem::path path = encrypt(data);
        EXPECT_EQ(std::filesystem::file_size(path), read_stpenc_header(path)->file_size()) << size;

        StpencReader reader(path);
        EXPECT_EQ(reader.header().file_id, "Fid_0123-abcdEFGH");
        EXPECT_EQ(reader.header().owner_wrapped_key, Bytes(60, 0x77));
        EXPECT_EQ(reader.size(), size);
        const auto meta = reader.unlock(key_);
        ASSERT_TRUE(meta) << size;
        EXPECT_EQ(std::string(meta->begin(), meta->end()), R"({"name":"演示视频.mp4"})");
        EXPECT_EQ(reader.read_all(), data) << size;
    }
}

TEST_F(StpencTest, RandomAccessAcrossChunks) {
    const Bytes data = pattern(5 * kChunk + 123);
    StpencReader reader(encrypt(data));
    ASSERT_TRUE(reader.unlock(key_));
    // 跨块、块尾、倒着跳、读到末尾之后
    const std::pair<std::uint64_t, std::size_t> reads[] = {
        {0, 10}, {kChunk - 3, 10}, {3 * kChunk + 100, 2 * kChunk}, {kChunk, kChunk}, {5 * kChunk + 120, 50}, {7, 1}};
    for (const auto& [offset, size] : reads) {
        Bytes buffer(size);
        const std::size_t got = reader.read_at(offset, buffer);
        const std::size_t expected = std::min<std::size_t>(size, data.size() - static_cast<std::size_t>(offset));
        ASSERT_EQ(got, expected) << offset;
        EXPECT_TRUE(std::equal(buffer.begin(), buffer.begin() + static_cast<std::ptrdiff_t>(got),
                               data.begin() + static_cast<std::ptrdiff_t>(offset)))
            << offset;
    }
    Bytes buffer(10);
    EXPECT_EQ(reader.read_at(data.size(), buffer), 0u);
    EXPECT_EQ(reader.read_at(data.size() + 100, buffer), 0u);
}

TEST_F(StpencTest, WrongKeyDoesNotUnlock) {
    StpencReader reader(encrypt(pattern(100)));
    EXPECT_FALSE(reader.unlock(random_key()));
    EXPECT_FALSE(reader.unlocked());
    Bytes buffer(10);
    EXPECT_THROW((void)reader.read_at(0, buffer), std::runtime_error);  // 没解锁不能读
}

TEST_F(StpencTest, TamperedChunkIsDetected) {
    const Bytes data = pattern(3 * kChunk);
    const std::filesystem::path path = encrypt(data);
    Bytes raw = read_file(path);
    const std::size_t header_size = read_stpenc_header(path)->header_size;
    raw[header_size + (kChunk + kTagSize) + 10] ^= 0x01;  // 第 2 块的密文改一位
    write_file(path, raw);

    StpencReader reader(path);
    ASSERT_TRUE(reader.unlock(key_));
    Bytes buffer(100);
    EXPECT_EQ(reader.read_at(0, buffer), buffer.size());  // 第 1 块不受影响
    EXPECT_THROW((void)reader.read_at(kChunk + 5, buffer), std::runtime_error);
}

TEST_F(StpencTest, SwappedChunksAreDetected) {
    const Bytes data = pattern(2 * kChunk);
    const std::filesystem::path path = encrypt(data);
    Bytes raw = read_file(path);
    const std::size_t start = read_stpenc_header(path)->header_size;
    const std::size_t block = kChunk + kTagSize;
    std::swap_ranges(raw.begin() + static_cast<std::ptrdiff_t>(start),
                     raw.begin() + static_cast<std::ptrdiff_t>(start + block),
                     raw.begin() + static_cast<std::ptrdiff_t>(start + block));
    write_file(path, raw);

    StpencReader reader(path);
    ASSERT_TRUE(reader.unlock(key_));
    Bytes buffer(10);
    EXPECT_THROW((void)reader.read_at(0, buffer), std::runtime_error);
}

TEST_F(StpencTest, TamperedHeaderFailsToUnlock) {
    const std::filesystem::path path = encrypt(pattern(100));
    Bytes raw = read_file(path);
    raw[14] ^= 0x01;  // 文件编号里的一个字符
    write_file(path, raw);
    StpencReader reader(path);
    EXPECT_FALSE(reader.unlock(key_));
}

TEST_F(StpencTest, TruncatedOrForeignFilesAreRejected) {
    const std::filesystem::path path = encrypt(pattern(3 * kChunk));
    Bytes raw = read_file(path);
    raw.resize(raw.size() - 1);
    write_file(path, raw);
    const auto truncated = read_stpenc_header(path);
    ASSERT_FALSE(truncated);
    EXPECT_NE(truncated.error().find("不完整"), std::string::npos);
    EXPECT_THROW(StpencReader reader(path), std::runtime_error);

    const auto foreign = read_stpenc_header(write_plain("photo.jpg", pattern(500)));
    ASSERT_FALSE(foreign);
    EXPECT_EQ(foreign.error(), "不是 ST-Player 加密文件");

    const auto empty = read_stpenc_header(write_plain("empty.stpenc", {}));
    ASSERT_FALSE(empty);
    EXPECT_EQ(empty.error(), "不是 ST-Player 加密文件");
}

TEST_F(StpencTest, NewerVersionAsksToUpgrade) {
    Bytes raw = read_file(encrypt(pattern(10)));
    raw[7] = kStpencVersion + 1;
    const auto header = parse_stpenc_header(raw);
    ASSERT_FALSE(header);
    EXPECT_NE(header.error().find("升级"), std::string::npos);
}

TEST_F(StpencTest, CancelLeavesNoFiles) {
    const std::filesystem::path input = write_plain("plain.bin", pattern(4 * kChunk));
    const std::filesystem::path output = dir_ / "canceled.stpenc";
    int calls = 0;
    const auto result = encrypt_file(input, output, options(), [&calls](std::uint64_t, std::uint64_t) {
        return ++calls < 2;  // 第二块之后取消
    });
    EXPECT_EQ(result, TransformResult::Canceled);
    EXPECT_FALSE(std::filesystem::exists(output));
    EXPECT_FALSE(std::filesystem::exists(dir_ / "canceled.stpenc.part"));
}

TEST_F(StpencTest, ProgressReachesTotal) {
    const std::filesystem::path input = write_plain("plain.bin", pattern(2 * kChunk + 1));
    std::uint64_t last_done = 0;
    std::uint64_t last_total = 0;
    EXPECT_EQ(encrypt_file(input, dir_ / "p.stpenc", options(),
                           [&](std::uint64_t done, std::uint64_t total) {
                               EXPECT_GT(done, last_done);
                               last_done = done;
                               last_total = total;
                               return true;
                           }),
              TransformResult::Done);
    EXPECT_EQ(last_done, 2 * kChunk + 1);
    EXPECT_EQ(last_total, 2 * kChunk + 1);
}

TEST_F(StpencTest, DecryptToFileRestoresOriginal) {
    const Bytes data = pattern(2 * kChunk + 77);
    StpencReader reader(encrypt(data));
    ASSERT_TRUE(reader.unlock(key_));
    const std::filesystem::path output = dir_ / "还原.bin";
    EXPECT_EQ(reader.decrypt_to_file(output), TransformResult::Done);
    EXPECT_EQ(read_file(output), data);
    EXPECT_FALSE(std::filesystem::exists(dir_ / "还原.bin.part"));
}

TEST_F(StpencTest, ExistingOutputIsReplaced) {
    write_plain("out.stpenc", pattern(10));
    const Bytes data = pattern(100);
    StpencReader reader(encrypt(data, "out.stpenc"));
    ASSERT_TRUE(reader.unlock(key_));
    EXPECT_EQ(reader.read_all(), data);
}

}  // namespace
}  // namespace mp::crypto
