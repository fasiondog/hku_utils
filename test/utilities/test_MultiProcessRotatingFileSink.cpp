/*
 *  Copyright (c) 2026 hikyuu.org
 *
 *  Created on: 2026-12-28
 *      Author: fasiondog
 */

#include <doctest/doctest.h>
#include <chrono>
#include <fstream>
#include <set>
#include <string>
#include <thread>
#include <vector>
#include <hikyuu/utilities/Log.h>
#include <hikyuu/utilities/MultiProcessRotatingFileSink.h>
#include <hikyuu/utilities/os.h>

using namespace hku;

/**
 * @defgroup test_hikyuu_MultiProcessRotatingFileSink test_hikyuu_MultiProcessRotatingFileSink
 * @ingroup test_hikyuu_utilities
 * @{
 */

static std::string rotatedLogName(const std::string& filename, std::size_t index) {
    const auto dotPos = filename.find_last_of('.');
    return filename.substr(0, dotPos) + "." + std::to_string(index) + filename.substr(dotPos);
}

static void removeLogFiles(const std::string& filename, std::size_t maxFiles) {
    removeFile(filename);
    for (std::size_t i = 1; i <= maxFiles; ++i) {
        removeFile(rotatedLogName(filename, i));
    }
    removeFile(filename + ".lock");
}

static std::vector<std::string> readLines(const std::string& filename) {
    std::vector<std::string> lines;
    std::ifstream in(HKU_PATH(filename));
    std::string line;
    while (std::getline(in, line)) {
        lines.push_back(line);
    }
    return lines;
}

TEST_CASE("test_MultiProcessRotatingFileSink_rotate") {
    const std::string filename = "test_data/tmp/test_mprfs_rotate.log";
    const std::size_t maxFiles = 2;
    removeLogFiles(filename, maxFiles);

    auto sink = std::make_shared<MultiProcessRotatingFileSink>(filename, 120, maxFiles);
    auto logger = std::make_shared<spdlog::logger>("test_mprfs_rotate", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);

    /** @arg each message line is 21 bytes, 12 lines rotate twice with maxSize=120 */
    for (int i = 0; i < 12; ++i) {
        logger->warn("msg_{:016d}", i);
    }

    /** @arg the base file and two rotated files exist, the third one is dropped */
    CHECK_UNARY(existFile(filename));
    CHECK_UNARY(existFile(rotatedLogName(filename, 1)));
    CHECK_UNARY(existFile(rotatedLogName(filename, 2)));
    CHECK_UNARY_FALSE(existFile(rotatedLogName(filename, 3)));

    /** @arg each file contains complete lines in order and the rotation moved the old content */
    auto baseLines = readLines(filename);
    auto lines1 = readLines(rotatedLogName(filename, 1));
    auto lines2 = readLines(rotatedLogName(filename, 2));
    CHECK(baseLines.size() == 2);
    CHECK(lines1.size() == 5);
    CHECK(lines2.size() == 5);
    CHECK(baseLines[0] == "msg_0000000000000010");
    CHECK(baseLines[1] == "msg_0000000000000011");
    CHECK(lines1[0] == "msg_0000000000000005");
    CHECK(lines1[4] == "msg_0000000000000009");
    CHECK(lines2[0] == "msg_0000000000000000");
    CHECK(lines2[4] == "msg_0000000000000004");

    /** @arg maxSize cannot be zero */
    // Catch std::exception: the unit-test target and the library link different spdlog package
    // variants, so the spdlog_ex typeinfo does not match across the boundary
    CHECK_THROWS_AS(MultiProcessRotatingFileSink(filename, 0, maxFiles), std::exception);

    removeLogFiles(filename, maxFiles);
}

TEST_CASE("test_MultiProcessRotatingFileSink_shared") {
    const std::string filename = "test_data/tmp/test_mprfs_shared.log";
    const std::size_t maxFiles = 10;
    removeLogFiles(filename, maxFiles);

    /** @arg two sinks on the same file keep all lines intact and rotate without loss */
    auto sink1 = std::make_shared<MultiProcessRotatingFileSink>(filename, 200, maxFiles);
    auto sink2 = std::make_shared<MultiProcessRotatingFileSink>(filename, 200, maxFiles);
    auto logger1 = std::make_shared<spdlog::logger>("test_mprfs_shared_1", sink1);
    auto logger2 = std::make_shared<spdlog::logger>("test_mprfs_shared_2", sink2);
    logger1->set_pattern("%v");
    logger2->set_pattern("%v");
    logger1->set_level(spdlog::level::trace);
    logger2->set_level(spdlog::level::trace);

    std::set<std::string> expected;
    for (int i = 0; i < 20; ++i) {
        expected.insert(fmt::format("p1_{:020d}", i));
        expected.insert(fmt::format("p2_{:020d}", i));
    }

    std::thread t1([&logger1]() {
        for (int i = 0; i < 20; ++i) {
            logger1->warn("p1_{:020d}", i);
        }
    });
    std::thread t2([&logger2]() {
        for (int i = 0; i < 20; ++i) {
            logger2->warn("p2_{:020d}", i);
        }
    });
    t1.join();
    t2.join();

    std::vector<std::string> allLines = readLines(filename);
    for (std::size_t i = 1; i <= maxFiles; ++i) {
        auto lines = readLines(rotatedLogName(filename, i));
        allLines.insert(allLines.end(), lines.begin(), lines.end());
    }

    /** @arg all 40 lines are present exactly once and none is torn or interleaved */
    CHECK(allLines.size() == 40);
    std::set<std::string> actual(allLines.begin(), allLines.end());
    CHECK(actual == expected);

    removeLogFiles(filename, maxFiles);
}

TEST_CASE("test_MultiProcessRotatingFileSink_lockFailure") {
    const std::string filename = "test_data/tmp/test_mprfs_fail.log";
    const std::string lockname = filename + ".lock";
    removeLogFiles(filename, 2);
    removeDir(lockname);

    /** @arg a hard lock failure falls back to an unlocked append without a long wait */
    CHECK_UNARY(createDir(lockname));
    auto sink = std::make_shared<MultiProcessRotatingFileSink>(filename, 10, 1);
    auto logger = std::make_shared<spdlog::logger>("test_mprfs_fail", sink);
    logger->set_pattern("%v");
    logger->set_level(spdlog::level::trace);

    auto begin = std::chrono::steady_clock::now();
    logger->warn("fallback_line");
    auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                     std::chrono::steady_clock::now() - begin)
                     .count();

    CHECK(elapsed < 500);
    auto lines = readLines(filename);
    CHECK(lines.size() == 1);
    CHECK(lines[0] == "fallback_line");
    CHECK_UNARY_FALSE(existFile(rotatedLogName(filename, 1)));

    removeDir(lockname);
    removeLogFiles(filename, 2);
}

/** @} */
